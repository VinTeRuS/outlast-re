// UE3 reads its quality and memory budgets from the user's ini files (Documents\My Games\Outlast\OLGame\Config,
// i.e. native_c/... on the host) and rewrites them on exit. Before the guest starts we patch the keys the phone must
// not leave at PC values: render size, shadows, post effects, anisotropy and the texture streaming pool.
// ue3_quality (outlastre.ini): 0 = by RAM (Android default), 1 low, 2 medium, 3 high, -1 = leave the game's own.
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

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

// Value of key in [section] as the engine merges the file: the last copy wins. Empty if absent.
std::string Get(const Lines& f, const std::string& section, const std::string& key) {
    std::string v;
    bool in = false;
    for (const auto& l : f) {
        if (!l.empty() && l[0] == '[') in = l == "[" + section + "]";
        else if (in && SameKey(l, key)) v = l.substr(key.size() + 1);
    }
    return v;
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

// Device class from the SoC (setting device_tier overrides): 2 flagship (1080p at 60 is the goal), 1 upper mid
// (720p), 0 the rest (540p). Codenames as in ro.board.platform / ro.soc.model.
int DeviceTier() {
    static const int tier = [] {
        int t = SettingInt("device_tier", -1);
        if (t >= 0) return std::min(t, 2);
#ifdef __ANDROID__
        char soc[PROP_VALUE_MAX] = {}, board[PROP_VALUE_MAX] = {};
        __system_property_get("ro.soc.model", soc);
        __system_property_get("ro.board.platform", board);
        std::string s = std::string(soc) + " " + board;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(tolower(ch)); });
        auto any = [&](std::initializer_list<const char*> l) {
            for (const char* k : l) if (s.find(k) != std::string::npos) return true;
            return false;
        };
        // Snapdragon 8 Gen 1+ / 8s Gen 4 / 8 Elite, Dimensity 9000+ (9500 = mt6993), Tensor G3+, Exynos 2200+
        if (any({"sm8450", "sm8475", "sm8550", "sm8650", "sm8750", "sm8850", "taro", "cape", "kalama", "pineapple", "sun",
                 "sm8735", "mt6983", "mt6985", "mt6989", "mt6991", "mt6993", "zuma", "laguna", "s5e9925", "s5e9945", "s5e9955",
                 "gs101", "gs201"}))  // Tensor G1/G2 too: the owner's Pixel 6 is the 1080p/60 target
            t = 2;
        // Snapdragon 865/870/888, 7+ Gen 2+, 8s Gen 3, Dimensity 8000/1200/8300/8400, Exynos 2100/1580
        else if (any({"sm8250", "kona", "sm8350", "lahaina", "sm7475", "sm7550", "sm7675", "mt6893", "mt6895", "mt6896",
                      "mt6897", "mt6899", "sm8635", "s5e9840", "s5e8855"}))
            t = 1;
        else
            t = 0;
        Log("device tier %d (soc '%s', board '%s')", t, soc, board);
#else
        t = 2;
#endif
        return t;
    }();
    return tier;
}

void ApplyUe3Config(int width, int height) {
    {   // The game profile keeps the resolution of its first run (it ignores our ini): a reset_profile file next to the
        // settings (put there by hand or by the launcher) moves Player1.olprofile aside once, the saves stay.
        const std::string base = g_data_dir ? std::string(g_data_dir) : ".";
        if (access((base + "/reset_profile").c_str(), F_OK) == 0) {
            const std::string p = base + "/native_c/Users/Player/Documents/My Games/Outlast/OLGame/SaveData/Player1.olprofile";
            Log("reset_profile: %s", rename(p.c_str(), (p + ".bak").c_str()) == 0 ? "profile moved to .bak" : "no profile");
            unlink((base + "/reset_profile").c_str());
        }
    }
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
        // 60 fps comes first: no phone gets the PC "high" effects by default, weak SoCs get low
        level = std::min(level, DeviceTier() == 0 ? 0 : 1);
        Log("ue3 ini: %llu MB RAM -> quality %d", (unsigned long long)(ram >> 20), level + 1);
    }
    const Preset& p = kPresets[level];

    Lines f;
    const std::string sys = cfg + "/OLSystemSettings.ini";
    // Builds of 2026-12-06 and 2026-12-08 wrote effects off into this file (DOF, FXAA, distortion, lens flares, ...)
    // and the game kept them: once, start again from the game's Base + Default values.
    if (access((cfg + "/.ini_rev3").c_str(), F_OK) != 0) {
        rename(sys.c_str(), (sys + ".bak").c_str());
        if (FILE* m = fopen((cfg + "/.ini_rev3").c_str(), "w")) fclose(m);
        Log("ue3 ini: settings file reset to the game's defaults (once)");
    }
    // The game's own values (Base + Default, Default's [Configuration] header dropped): the first start's file, and
    // what every effect a lower preset turns off goes back to above it.
    Lines defaults, def;
    const std::string game = g_game_dir ? g_game_dir : ".";
    if (!Read(game + "/Engine/Config/BaseSystemSettings.ini", &defaults) ||
        !Read(game + "/OLGame/Config/DefaultSystemSettings.ini", &def)) {
        Log("ue3 ini: no base ini under %s, skipped", game.c_str());
        return;
    }
    defaults.insert(defaults.end(), std::find(def.begin(), def.end(), "[SystemSettings]"), def.end());
    if (!Read(sys, &f)) f = defaults;  // first start: the engine would write this file from Base + Default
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
        // Below "high": each of these is one or more full-screen passes or a whole-scene shadow map, and on a phone
        // GPU a pass costs ~0.5-1 ms whatever the resolution (the GPU frame was ~60 passes, 30 ms at 960x540).
        // Every other effect key a build ever changed gets the game's value first: the game keeps this file across
        // starts, so a value a lower preset or an older build wrote would otherwise stay.
        for (const char* k : {"Distortion", "FilteredDistortion", "LensFlares", "AllowRadialBlur",
                              "bAllowWholeSceneDominantShadows", "SHSecondaryLighting", "DropParticleDistortion",
                              "bAllowDownsampledTranslucency", "CompositeDynamicLights", "DepthOfField", "Bloom",
                              "DynamicShadows", "LightEnvironmentShadows", "bEnableForegroundShadowsOnWorld",
                              "MaxFilterBlurSampleCount"}) {
            const std::string v = Get(defaults, "SystemSettings", k);  // not the bucket's: those are the low tiers
            if (!v.empty()) Put(f, s, k, v);
        }
        if (level < 2) {
            for (const char* k : {"Distortion", "FilteredDistortion", "LensFlares", "AllowRadialBlur",
                                  "bAllowWholeSceneDominantShadows", "SHSecondaryLighting"})
                Put(f, s, k, "False");
            for (const char* k : {"DropParticleDistortion", "bAllowDownsampledTranslucency", "CompositeDynamicLights"})
                Put(f, s, k, "True");
        }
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
