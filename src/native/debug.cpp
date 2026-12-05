// Live debug console (OUTLASTRE_DBG=<prefix>): a thread reads commands from the FIFO <prefix>.cmd and appends the answers to
// <prefix>.out, each answer closed by a line "<<done>>". tools/dbg.sh wraps this. It lets a running game be inspected
// and driven (guest memory, keys, clicks, screenshots) without restarting it or gdb.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <vector>
#include <cmath>
#include <cstring>
#include <sstream>
#include <thread>

#include <SDL2/SDL.h>

#include "guest.h"

namespace native {
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
extern std::atomic<float> g_fps;       // main.cpp
int GameStateBits();                    // game_imports.cpp

void InjectKey(SDL_Scancode sc, bool down);
void DebugClick(int x, int y);
std::string DebugTexture(uint32_t guest);
void DebugDrawShot(int n);
std::string ArenaUsage();

namespace {

FILE* g_out = nullptr;

bool Safe(uint32_t a, void* buf, size_t n) {
    iovec local{buf, n}, remote{reinterpret_cast<void*>(uintptr_t(kGuestBase) + a), n};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(n);
}
uint32_t U32(uint32_t a) {
    uint32_t v = 0;
    Safe(a, &v, 4);
    return v;
}
std::string CStr(uint32_t a, size_t max = 60) {
    std::string s;
    for (size_t i = 0; i < max; ++i) {
        char ch = 0;
        if (!Safe(a + uint32_t(i), &ch, 1) || !ch) break;
        s += (ch >= 32 && ch < 127) ? ch : '?';
    }
    return s;
}

void Run(const std::string& line) {
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    if (cmd == "u32") {
        uint32_t a = 0, n = 1;
        in >> std::hex >> a;
        in >> std::dec >> n;
        for (uint32_t i = 0; i < n; ++i) fprintf(g_out, "%08x: %08x\n", a + 4 * i, U32(a + 4 * i));
    } else if (cmd == "mem") {
        uint32_t a = 0, n = 64;
        in >> std::hex >> a >> std::dec >> n;
        for (uint32_t o = 0; o < n; o += 16) {
            fprintf(g_out, "%08x:", a + o);
            for (uint32_t i = 0; i < 16 && o + i < n; ++i) {
                uint8_t b = 0;
                Safe(a + o + i, &b, 1);
                fprintf(g_out, " %02x", b);
            }
            fprintf(g_out, "\n");
        }
    } else if (cmd == "str") {
        uint32_t a = 0;
        in >> std::hex >> a;
        fprintf(g_out, "%s\n", CStr(a, 200).c_str());
    } else if (cmd == "key") {
        std::string name;
        in >> name;
        SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
        if (sc == SDL_SCANCODE_UNKNOWN) {
            fprintf(g_out, "unknown key '%s'\n", name.c_str());
        } else {
            InjectKey(sc, true);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            InjectKey(sc, false);
            fprintf(g_out, "pressed %s\n", name.c_str());
        }
    } else if (cmd == "click") {
        int x = 0, y = 0;
        in >> x >> y;
        DebugClick(x, y);
        fprintf(g_out, "clicked %d %d\n", x, y);
    } else if (cmd == "shot") {
        unlink("shot_now.ppm");
        FILE* f = fopen("shot_now", "w");
        if (f) fclose(f);
        for (int i = 0; i < 100 && access("shot_now.ppm", F_OK) != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        fprintf(g_out, "%s\n", access("shot_now.ppm", F_OK) == 0 ? "shot_now.ppm written" : "no screenshot");
    } else if (cmd == "trace") {  // trace MS: every import/D3D call for MS milliseconds goes to outlast-native.log
        int ms = 100;
        in >> ms;
        g_trace_until_ns = uint64_t(std::chrono::steady_clock::now().time_since_epoch().count()) + uint64_t(ms) * 1000000ull;
        std::this_thread::sleep_for(std::chrono::milliseconds(ms + 50));
        fprintf(g_out, "traced %d ms\n", ms);
    } else if (cmd == "fn") {  // fn add A... | fn dump | fn reset | fn clear
        std::string sub;
        in >> sub;
        if (sub == "add") {
            uint32_t a;
            while (in >> std::hex >> a) TraceAdd(a);
            fprintf(g_out, "ok\n");
        } else if (sub == "watch") {  // fn watch FUNC ADDR: record the dword at ADDR whenever FUNC is called
            uint32_t f = 0, a = 0;
            in >> std::hex >> f >> a;
            TraceWatch(f, a);
            fprintf(g_out, "ok\n");
        } else if (sub == "log") {  // fn log FUNC...: every call of FUNC is appended to fnlog.txt
            uint32_t a;
            while (in >> std::hex >> a) TraceLog(a);
            fprintf(g_out, "ok\n");
        } else if (sub == "clear") {
            TraceClear();
            fprintf(g_out, "cleared\n");
        } else {
            fprintf(g_out, "%s", TraceDump(sub == "reset").c_str());
        }
    } else if (cmd == "tex") {  // tex ADDR: texture level 0 statistics
        uint32_t a = 0;
        in >> std::hex >> a;
        fprintf(g_out, "%s", DebugTexture(a).c_str());
    } else if (cmd == "drawshot") {  // drawshot N: picture right after the N-th draw call of a frame -> shot_draw.ppm
        int n = 0;
        in >> n;
        DebugDrawShot(n);
        for (int i = 0; i < 100 && access("shot_draw.ppm", F_OK) != 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        fprintf(g_out, "%s\n", access("shot_draw.ppm", F_OK) == 0 ? "shot_draw.ppm written" : "no screenshot");
    } else if (cmd == "heap") {
        fprintf(g_out, "arena %s\n", ArenaUsage().c_str());
        if (FILE* f = fopen("/proc/self/status", "r")) {
            char l[128];
            while (fgets(l, sizeof l, f)) if (!strncmp(l, "VmRSS", 5) || !strncmp(l, "VmSize", 6)) fputs(l, g_out);
            fclose(f);
        }
    } else if (cmd == "mouse") {  // mouse X Y [click]: the engine's cursor to client coordinates (needs OUTLASTRE_MOUSE_STEP)
        int x = 0, y = 0;
        std::string how;
        in >> std::dec >> x >> y >> how;
        DebugMouse(x, y, how == "click");
        fprintf(g_out, "ok\n");
    } else if (cmd == "blocks") {
        fprintf(g_out, "%s", ArenaBlocks().c_str());
    } else if (cmd == "status") {  // frame, fps, movie state bits (autoplay's), resident memory
        long pages = 0, resident = 0;
        if (FILE* f = fopen("/proc/self/statm", "r")) {
            if (fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
            fclose(f);
        }
        const int s = GameStateBits();
        fprintf(g_out, "frame %llu, %.1f fps, state %d (movie %d), %ld MiB resident\n",
                (unsigned long long)g_frames.load(), double(g_fps.load()), s, (s >> 2) & 1,
                resident * (sysconf(_SC_PAGESIZE) / 1024) / 1024);
    } else if (cmd == "logtail") {  // logtail [N]: the last N lines of outlast-native.log
        int n = 40;
        in >> n;
        std::vector<std::string> lines;
        if (FILE* f = fopen("outlast-native.log", "r")) {
            char b[2048];
            while (fgets(b, sizeof b, f)) {
                lines.emplace_back(b);
                if (lines.size() > size_t(n)) lines.erase(lines.begin());
            }
            fclose(f);
        }
        for (const std::string& l : lines) fputs(l.c_str(), g_out);
    } else if (cmd == "ping") {
        fprintf(g_out, "pong\n");
    } else {
        fprintf(g_out, "commands: u32 A [N] | mem A N | str A | key NAME | click X Y | shot | drawshot N | trace MS | tex A | heap | mouse X Y [click] | blocks | status | logtail [N] | fn add A.. / watch / log / dump / reset / clear | ping\n");
    }
}

void Loop(std::string prefix) {
    std::string cmd_path = prefix + ".cmd", out_path = prefix + ".out";
    unlink(cmd_path.c_str());
    mkfifo(cmd_path.c_str(), 0666);
    for (;;) {
        FILE* in = fopen(cmd_path.c_str(), "r");  // blocks until a client writes
        if (!in) return;
        char line[512];
        while (fgets(line, sizeof line, in)) {
            g_out = fopen(out_path.c_str(), "a");
            if (!g_out) continue;
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            Run(l);
            fprintf(g_out, "<<done>>\n");
            fclose(g_out);
        }
        fclose(in);
    }
}

// The same console over TCP on 127.0.0.1 (setting dbg_port): on a phone `adb forward tcp:P tcp:P` reaches it, and
// One client at a time; each command line is answered, then "<<done>>".
void TcpLoop(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 1) != 0) {
        Log("debug console: cannot listen on port %d", port);
        close(s);
        return;
    }
    Log("debug console on 127.0.0.1:%d", port);
    for (;;) {
        int c = accept(s, nullptr, nullptr);
        if (c < 0) continue;
        FILE* in = fdopen(c, "r");
        FILE* out = fdopen(dup(c), "w");
        if (!in || !out) {
            if (in) fclose(in); else close(c);
            if (out) fclose(out);
            continue;
        }
        char line[4096];
        while (fgets(line, sizeof line, in)) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            g_out = out;
            Run(l);
            fprintf(out, "<<done>>\n");
            fflush(out);
        }
        fclose(in);
        fclose(out);
    }
}

}  // namespace


void StartDebugConsole() {
    if (const char* fl = getenv("OUTLASTRE_FNLOG")) {  // hex guest function addresses: every call goes to fnlog.txt
        std::istringstream in(fl);
        uint32_t a;
        while (in >> std::hex >> a) TraceLog(a);
    }
    if (int port = SettingInt("dbg_port", 0)) std::thread(TcpLoop, port).detach();
    const char* p = getenv("OUTLASTRE_DBG");
    if (!p || !*p) return;
    std::thread(Loop, std::string(p)).detach();
    Log("debug console on %s.cmd / %s.out", p, p);
}

}  // namespace native
