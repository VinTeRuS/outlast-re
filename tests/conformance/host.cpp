// Minimal native host for the conformance exes: guest memory, the PE loader and the kernel32 layer of src/native,
// without SDL/D3D. Runs the exe's entry point; the test leaves through ExitProcess.
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "win.h"

namespace native {
void ProbeLog(const char*, int) {}  // game_imports.cpp is not part of the test host
const char* g_game_dir = ".";
const char* g_data_dir = nullptr;

void Log(const char* fmt, ...) {
    if (!getenv("CONF_LOG")) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
void Fatal(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("FATAL: ", stderr);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    _exit(70);
}
// Link stubs for kernel32.cpp / thread.cpp / runtime.cpp parts the game needs but the tests do not.
std::string DebugLuaArgs() { return ""; }
uint32_t HostWindow() { return 0; }
uint32_t MapVirtualKeyHost(uint32_t, uint32_t) { return 0; }
void PerfHintAddThread(int) {}
void RegisterGuestThread() {}
}  // namespace native

using namespace native;

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    InitGuestMemory();
    GuestThread* t = AttachThread(1u << 20);
    LoadedImage img;
    if (!LoadImage(argv[1], &img, kEngineBase)) Fatal("cannot load %s", argv[1]);
    g_engine = img;
    g_engine_lo = img.base;
    g_engine_hi = img.base + img.size;
    SetupStaticTls(t);
    RecompLookup(0);
    GuestCall(img.entry, {});
    return 0;
}
