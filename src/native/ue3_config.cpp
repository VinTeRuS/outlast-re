// UE3 reads its quality and memory budgets from the user's ini files (Documents\My Games\Outlast\OLGame\Config,
// i.e. native_c/... on the host) and rewrites them on exit. Before the guest starts we patch the keys the phone must
// not leave at PC values: render size, shadows, post effects, anisotropy and the texture streaming pool.
// ue3_quality (outlastre.ini): 0 = by RAM (Android default), 1 low, 2 medium, 3 high, -1 = leave the game's own.
#include <sys/stat.h>
#include <sys/sysinfo.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "guest.h"

namespace native {

extern const char* g_game_dir;
extern const char* g_data_dir;

namespace {

using Lines = std::vector<std::string>;

bool SameKey(const std::string& line, const std::string& key) {
    if (line.size() <= key.size() || line[key.size()] != '=') return false;
    for (size_t i = 0; i < key.size(); ++i)
        if (tolower((unsigned char)line[i]) != tolower((unsigned char)key[i])) return false;
    return true;
}

// Sets key=value inside [section], in every copy of the section (Base and Default both have one, and the engine
// merges them): replaces the line, or adds one right under the header.
void Put(Lines& f, const std::string& section, const std::string& key, const std::string& value) {
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] != "[" + section + "]") continue;
        bool done = false;
        for (size_t j = i + 1; j < f.size() && (f[j].empty() || f[j][0] != '['); ++j) {
            if (SameKey(f[j], key)) {
                f[j] = key + "=" + value;
                done = true;
            }
        }
        if (!done) f.insert(f.begin() + i + 1, key + "=" + value);
    }
}

bool Read(const std::string& path, Lines* out) {
    std::ifstream in(path);
    if (!in) return false;
    std::string s;
    while (std::getline(in, s)) {
        if (!s.empty() && s.back() == '\r') s.pop_back();
        out->push_back(s);
    }
    return true;
}

void Write(const std::string& path, const Lines& f) {
    std::ofstream out(path, std::ios::trunc);
    for (const auto& s : f) out << s << "\r\n";
}

struct Preset {
    int pool_mb, aniso, shadow, dominant_shadow, detail;
    const char* post;  // MotionBlur, AmbientOcclusion, LightShafts, FXAA, high quality materials
};
// The base ini is the PC "high" (aniso 4, shadows 1120/1344, pool 160). The streaming pool is texture memory the
// engine may fill before it drops mips: it follows the RAM tier because DXT-decoded textures live in it.
const Preset kPresets[] = {
    {160, 2, 512, 512, 0, "00001"},    // low: <= 6.5 GB RAM
    {256, 4, 768, 1024, 1, "00011"},   // medium: <= 9.5 GB
    {384, 8, 1120, 1344, 2, "10111"},  // high
};

}  // namespace

void ApplyUe3Config(int width, int height) {
#ifdef __ANDROID__
    const int q = SettingInt("ue3_quality", 0);
#else
    const int q = SettingInt("ue3_quality", -1);
#endif
    if (q < 0) return;
    std::string cfg = g_data_dir ? std::string(g_data_dir) + "/native_c" : "native_c";
    mkdir(cfg.c_str(), 0775);
    for (const char* part : {"/Users", "/Player", "/Documents", "/My Games", "/Outlast", "/OLGame", "/Config"}) {
        cfg += part;
        mkdir(cfg.c_str(), 0775);
    }
    int level = q ? std::min(q, 3) - 1 : 0;
    if (!q) {
        struct sysinfo si{};
        const uint64_t ram = sysinfo(&si) == 0 ? uint64_t(si.totalram) * si.mem_unit : 0;
        level = ram <= 6500ull << 20 ? 0 : ram <= 9500ull << 20 ? 1 : 2;
        Log("ue3 ini: %llu MB RAM -> quality %d", (unsigned long long)(ram >> 20), level + 1);
    }
    const Preset& p = kPresets[level];

    Lines f;
    const std::string sys = cfg + "/OLSystemSettings.ini";
    if (!Read(sys, &f)) {
        // First start: the engine would write this file from Base + Default; do the same so the first run is already
        // on our values. Default's [Configuration] header is dropped.
        Lines def;
        const std::string game = g_game_dir ? g_game_dir : ".";
        if (!Read(game + "/Engine/Config/BaseSystemSettings.ini", &f) ||
            !Read(game + "/OLGame/Config/DefaultSystemSettings.ini", &def)) {
            Log("ue3 ini: no base ini under %s, skipped", game.c_str());
            return;
        }
        auto first = std::find(def.begin(), def.end(), "[SystemSettings]");
        f.insert(f.end(), first, def.end());
    }
    Put(f, "SystemSettings", "ResX", std::to_string(width));
    Put(f, "SystemSettings", "ResY", std::to_string(height));
    Put(f, "SystemSettings", "Fullscreen", "False");
    // The buckets are the engine's per-GPU-class tiers; whichever it picks gets the same values.
    static const char* const kSections[] = {"SystemSettings",        "SystemSettingsBucket1", "SystemSettingsBucket2",
                                            "SystemSettingsBucket3", "SystemSettingsBucket4", "SystemSettingsBucket5"};
    static const char* const kPost[] = {"MotionBlur", "AmbientOcclusion", "bAllowLightShafts", "bAllowPostprocessFXAA",
                                        "bAllowHighQualityMaterials"};
    for (const char* s : kSections) {
        Put(f, s, "MaxAnisotropy", std::to_string(p.aniso));
        Put(f, s, "MaxShadowResolution", std::to_string(p.shadow));
        Put(f, s, "MaxWholeSceneDominantShadowResolution", std::to_string(p.dominant_shadow));
        Put(f, s, "DetailMode", std::to_string(p.detail));
        Put(f, s, "MaxMultiSamples", "1");
        for (int i = 0; i < 5; ++i) Put(f, s, kPost[i], p.post[i] == '1' ? "True" : "False");
    }
    Write(sys, f);

    // The pool lives in the engine ini, which exists only after the first run (the engine builds it from more files).
    Lines e;
    const std::string eng = cfg + "/OLEngine.ini";
    const bool have_engine_ini = Read(eng, &e);
    if (have_engine_ini) {
        Put(e, "TextureStreaming", "PoolSize", std::to_string(p.pool_mb));
        Write(eng, e);
    }
    Log("ue3 ini: %dx%d, aniso %d, shadows %d/%d, detail %d, post %s, texture pool %d MB%s", width, height, p.aniso, p.shadow,
        p.dominant_shadow, p.detail, p.post, p.pool_mb, have_engine_ini ? "" : " (OLEngine.ini not written yet, 160)");
}

}  // namespace native
