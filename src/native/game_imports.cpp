// Imports of OLGame.exe that nothing else in the host implements: the Steam wrapper (common.dll: GOG builds run without
// Steam), the PhysX/APEX loader glue (the real PhysXCore/APEX run as recompiled images), the waveOut/ACM audio imports,
// small Win32 leftovers, and native replacements of hot game functions (Native_<va>, NATIVE_OVERRIDES in
// tools/recomp/*.py). Anything not listed here still logs and stops when called (imports.cpp).
#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "win.h"

namespace native {

void ClientSize(int* w, int* h);  // user32.cpp

namespace {

// ---- helpers: a stdcall import with N argument dwords that just returns V ----
template <int N, uint32_t V>
void Ret(Ctx* c) { Return(c, V, N); }

// ---- PhysXLoader.dll: what the loader does. The real PhysXCore.dll / NxCooking.dll run as recompiled images; each Nx*
// export forwards its stack arguments to the core's Np* export (cdecl). APEX_release.dll is not available yet. ----
template <int N>
void PxForward(Ctx* c, const char* dll, const char* name) {
    uint32_t fn = ExtraDllExport(dll, name);
    if (!fn) {
        Log("PhysX: %s!%s not found", dll, name);
        Return(c, 0, 0);
        return;
    }
    uint32_t args[N ? N : 1] = {};
    for (int i = 0; i < N; ++i) args[i] = Arg(c, i);
    uint32_t r;
    if constexpr (N == 0) r = GuestCall(fn, {});
    else if constexpr (N == 1) r = GuestCall(fn, {args[0]});
    else if constexpr (N == 2) r = GuestCall(fn, {args[0], args[1]});
    else if constexpr (N == 3) r = GuestCall(fn, {args[0], args[1], args[2]});
    else if constexpr (N == 4) r = GuestCall(fn, {args[0], args[1], args[2], args[3]});
    else r = GuestCall(fn, {args[0], args[1], args[2], args[3], args[4]});
    Return(c, r, 0);
}
// An NxUserOutputStream of our own for the SDK when the game passes none: PhysX reports errors/asserts/prints into the log.
void ps_reportError(Ctx* c) {  // thiscall (this ecx, code, message, file, line): ret 0x10
    // The same error can come thousands of times a session (an invalid ray direction from the game, 4500 in one
    // log): each was a log line with a file flush on the main thread. First 5 of each, then every 1000th with a count.
    static std::mutex m;
    static std::unordered_map<uint64_t, uint32_t> seen;  // (code, file line) -> times
    uint32_t n;
    {
        std::lock_guard<std::mutex> lock(m);
        n = ++seen[uint64_t(Arg(c, 0)) << 32 | Arg(c, 3)];
    }
    if (n <= 5 || n % 1000 == 0)
        Log("PhysX error %u (%u times): %s (%s:%d)", Arg(c, 0), n, Str(Arg(c, 1)), Arg(c, 2) ? Str(Arg(c, 2)) : "?", int(Arg(c, 3)));
    Return(c, 0, 4);
}
void ps_assert(Ctx* c) {  // reportAssertViolation(message, file, line) -> NX_AR_CONTINUE (0)
    Log("PhysX assert: %s (%s:%d)", Str(Arg(c, 0)), Arg(c, 1) ? Str(Arg(c, 1)) : "?", int(Arg(c, 2)));
    Return(c, 0, 3);
}
void ps_print(Ctx* c) {
    Log("PhysX: %s", Str(Arg(c, 0)));
    Return(c, 0, 1);
}
void ps_dtor(Ctx* c) { Return(c, 0, 1); }
uint32_t PhysxOutputStream() {
    static uint32_t obj = 0;
    if (!obj) {
        uint32_t vt = HeapAlloc(16);
        W32(vt + 0, ImportThunk("physxloader.dll", "NxUserOutputStream::reportError"));
        W32(vt + 4, ImportThunk("physxloader.dll", "NxUserOutputStream::reportAssertViolation"));
        W32(vt + 8, ImportThunk("physxloader.dll", "NxUserOutputStream::print"));
        W32(vt + 12, ImportThunk("physxloader.dll", "NxUserOutputStream::dtor"));
        obj = HeapAlloc(8);
        W32(obj, vt);
    }
    return obj;
}

// physx_threads = N > 0: NxPhysicsSDK::createScene (vtable slot 4, thiscall, ret 4) gets NX_SF_ENABLE_MULTITHREAD and
// internalThreadCount = N on the desc (PhysX 2.8.3 NxSceneDesc: flags +0x4c, customScheduler +0x50, internalThreadCount
// +0x60); nothing else changes. Patched in the SDK's vtable, so no regeneration of the recompiled code is needed.
static uint32_t g_create_scene_orig;
void ps_createScene(Ctx* c) {
    const uint32_t desc = Arg(c, 0), sdk = c->ecx;
    static const int threads = SettingInt("physx_threads", 0);
    if (desc && threads > 0 && !R32(desc + 0x50)) {  // not with a custom scheduler: isValid() rejects both
        Log("PhysX scene: flags 0x%x internalThreadCount %u -> flags 0x%x threads %d (physx_threads)", R32(desc + 0x4c),
            R32(desc + 0x60), R32(desc + 0x4c) | 8u, threads);
        W32(desc + 0x4c, R32(desc + 0x4c) | 8u);
        W32(desc + 0x60, uint32_t(threads));
    }
    Return(c, GuestCallFrom(c, g_create_scene_orig, {desc}, sdk), 1);
}
void PatchCreateScene(uint32_t sdk) {
    if (!sdk || SettingInt("physx_threads", 0) <= 0 || g_create_scene_orig) return;
    const uint32_t slot = R32(sdk) + 4 * 4;
    g_create_scene_orig = R32(slot);
    W32(slot, ImportThunk("physxloader.dll", "NxPhysicsSDK::createScene"));
}

void px_NxCreatePhysicsSDK(Ctx* c) {
    // The core writes *errorCode unconditionally; the loader hands it a local when the game passes NULL.
    static uint32_t scratch = HeapAlloc(16);
    if (!Arg(c, 4)) W32(c->esp + 4 + 4 * 4, scratch);
    if (!Arg(c, 2)) W32(c->esp + 4 + 4 * 2, PhysxOutputStream());
    PxForward<5>(c, "physxcore.dll", "NpCreatePhysicsSDK");
    PatchCreateScene(c->eax);
}
void px_NxGetPhysicsSDK(Ctx* c) { PxForward<0>(c, "physxcore.dll", "NpGetPhysicsSDK"); }
void px_NxGetFoundationSDK(Ctx* c) { PxForward<0>(c, "physxcore.dll", "NpGetFoundationSDK"); }
void px_NxGetUtilLib(Ctx* c) { PxForward<0>(c, "physxcore.dll", "NpGetUtilLib"); }
void px_NxGetCookingLib(Ctx* c) { PxForward<1>(c, "nxcooking.dll", "NxGetCookingInterface"); }

// ---- GetCommandLineW ----
void k_GetCommandLineW(Ctx* c) {
    static uint32_t line = 0;
    if (!line) {
        const char16_t text[] = u"\"C:\\Game\\OLGame.exe\"";
        line = HeapAlloc(sizeof(text));
        for (size_t i = 0; i < sizeof(text) / 2; ++i) W16(line + 2 * uint32_t(i), text[i]);
    }
    Return(c, line, 0);
}

// ---- kernel32 / user32 / shell32 / oleaut32 leftovers ----
template <int N, uint32_t ERR>
void RetNull(Ctx* c) { SetLastError(ERR); Return(c, 0, N); }

void o_SysAllocString(Ctx* c) {  // BSTR: 4-byte byte length, UTF-16 data, NUL
    uint32_t src = Arg(c, 0);
    if (!src) { Return(c, 0, 1); return; }
    uint32_t n = 0;
    while (R16(src + 2 * n)) ++n;
    uint32_t block = HeapAlloc(4 + 2 * (n + 1));
    W32(block, 2 * n);
    for (uint32_t i = 0; i <= n; ++i) W16(block + 4 + 2 * i, R16(src + 2 * i));
    Return(c, block + 4, 1);
}
void o_SysFreeString(Ctx* c) { Return(c, 0, 1); }

// EnumDisplaySettingsA(device, mode, DEVMODEA*): ENUM_CURRENT_SETTINGS (-1) is the window; the list is a few 32-bit modes.
void u_EnumDisplaySettingsA(Ctx* c) {
    static const int kModes[][2] = {{800, 600}, {1024, 768}, {1280, 720}, {1366, 768}, {1600, 900}, {1920, 1080}, {2400, 1080}};
    constexpr int kCount = sizeof(kModes) / sizeof(kModes[0]);
    int32_t mode = int32_t(Arg(c, 1));
    uint32_t dm = Arg(c, 2);
    int w, h;
    ClientSize(&w, &h);
    // With override_modes (Android) the only mode is the render size, as in the D3D9 mode list: UE3's profile picks
    // its default resolution from these lists and otherwise lands on 1280x720
#ifdef __ANDROID__
    static const bool override_modes = SettingInt("override_modes", 1) != 0;  // same switch as d3d9.cpp OverrideModes
#else
    static const bool override_modes = SettingInt("override_modes", 0) != 0;
#endif
    if (mode >= (override_modes ? 1 : kCount) || mode < -2) { Return(c, 0, 3); return; }
    if (mode >= 0) { w = kModes[mode][0]; h = kModes[mode][1]; }
    for (uint32_t i = 0; i < 156; ++i) W8(dm + i, 0);
    W16(dm + 36, 156);                 // dmSize
    W32(dm + 40, 0x5c0000u | 0x20000u); // dmFields: BITSPERPEL | PELSWIDTH | PELSHEIGHT | DISPLAYFREQUENCY
    W32(dm + 104, 32);                 // dmBitsPerPel
    W32(dm + 108, uint32_t(w));        // dmPelsWidth
    W32(dm + 112, uint32_t(h));        // dmPelsHeight
    W32(dm + 120, 60);                 // dmDisplayFrequency
    Return(c, 1, 3);
}

// ---- wsock32 by name (PhysXCore's remote debugger connection: offline) ----
void ws_htons(Ctx* c) { uint32_t v = Arg(c, 0) & 0xffff; Return(c, ((v & 0xff) << 8) | (v >> 8), 1); }

const ImportDef kM2[] = {
    // PhysX / APEX
    {"physxloader.dll", "NxGetFoundationSDK", px_NxGetFoundationSDK}, {"physxloader.dll", "NxGetUtilLib", px_NxGetUtilLib},
    {"physxloader.dll", "NxGetPhysicsSDK", px_NxGetPhysicsSDK}, {"physxloader.dll", "NxGetCookingLib", px_NxGetCookingLib},
    {"physxloader.dll", "NxCreatePhysicsSDK", px_NxCreatePhysicsSDK},
    {"physxloader.dll", "NxUserOutputStream::reportError", ps_reportError}, {"physxloader.dll", "NxUserOutputStream::reportAssertViolation", ps_assert},
    {"physxloader.dll", "NxPhysicsSDK::createScene", ps_createScene}, {"physxloader.dll", "NxUserOutputStream::print", ps_print}, {"physxloader.dll", "NxUserOutputStream::dtor", ps_dtor},
    // small Win32 leftovers
    {"user32.dll", "EnumDisplaySettingsA", u_EnumDisplaySettingsA},
    {"kernel32.dll", "SetConsoleCtrlHandler", Ret<2, 1>}, {"kernel32.dll", "SwitchToThread", Ret<0, 1>},
    {"kernel32.dll", "GetCommandLineW", k_GetCommandLineW},
    {"kernel32.dll", "GetConsoleWindow", Ret<0, 0>}, {"kernel32.dll", "GetConsoleOutputCP", Ret<0, 437>},
     {"user32.dll", "MessageBoxW", Ret<4, 1>},
    {"wsock32.dll", "WSAStartup", Ret<2, 10091>}, {"wsock32.dll", "WSAGetLastError", Ret<0, 10061>},
    {"wsock32.dll", "socket", Ret<3, 0xffffffffu>}, {"wsock32.dll", "closesocket", Ret<1, 0xffffffffu>},
    {"wsock32.dll", "connect", Ret<3, 0xffffffffu>}, {"wsock32.dll", "recv", Ret<4, 0xffffffffu>},
    {"wsock32.dll", "send", Ret<4, 0xffffffffu>}, {"wsock32.dll", "ioctlsocket", Ret<3, 0xffffffffu>},
    {"wsock32.dll", "gethostbyname", Ret<1, 0>}, {"wsock32.dll", "gethostbyaddr", Ret<3, 0>},
    {"wsock32.dll", "inet_addr", Ret<1, 0xffffffffu>}, {"wsock32.dll", "htons", ws_htons},
    {"kernel32.dll", "HeapValidate", Ret<3, 1>}, {"kernel32.dll", "HeapWalk", Ret<2, 0>},
    {"kernel32.dll", "FatalAppExitA", Ret<2, 0>}, {"kernel32.dll", "WriteConsoleA", Ret<5, 1>},
    {"kernel32.dll", "CreatePipe", RetNull<4, 5>}, {"kernel32.dll", "CreateProcessA", RetNull<10, 5>},
    {"kernel32.dll", "CreateProcessW", RetNull<10, 5>}, {"kernel32.dll", "SetFileTime", Ret<4, 1>},
    {"kernel32.dll", "GetExitCodeProcess", Ret<2, 0>}, {"kernel32.dll", "SetEnvironmentVariableW", Ret<2, 1>},
    {"kernel32.dll", "LoadResource", RetNull<2, 1813>}, {"kernel32.dll", "LockResource", Ret<1, 0>},
    {"kernel32.dll", "SizeofResource", RetNull<2, 1813>}, {"kernel32.dll", "FindResourceW", RetNull<3, 1813>},
    {"user32.dll", "SendInput", Ret<3, 0>},
    {"ole32.dll", "CoInitializeEx", Ret<2, 0>}, {"ole32.dll", "CoTaskMemFree", Ret<1, 0>},
    {"ole32.dll", "CoSetProxyBlanket", Ret<8, 0>}, {"ole32.dll", "StringFromGUID2", Ret<3, 0>},
    {"oleaut32.dll", "SysAllocString", o_SysAllocString}, {"oleaut32.dll", "SysFreeString", o_SysFreeString},
    {"oleaut32.dll", "#2", o_SysAllocString}, {"oleaut32.dll", "#6", o_SysFreeString},  // by ordinal
};
ImportRegistrar g_m2(kM2);

}  // namespace

}  // namespace native

// ---- CRT memcpy/memmove of every recompiled image (their computed jump tables are not recompilable): host memmove ----
static bool g_memmove_stats = false;
static std::mutex g_memmove_mutex;
static std::map<uint32_t, std::pair<uint64_t, uint64_t>> g_memmove;  // return address -> calls, bytes
static void NativeMemmove(Ctx* c) {  // cdecl void* f(void* dst, const void* src, size_t n)
    uint32_t dst = native::Arg(c, 0), src = native::Arg(c, 1), n = native::Arg(c, 2);
    if (n) memmove(native::Ptr<void>(dst), native::Ptr<void>(src), n);
    if (g_memmove_stats) {
        std::lock_guard<std::mutex> lock(g_memmove_mutex);
        auto& st = g_memmove[R32(c->esp)];
        ++st.first;
        st.second += n;
    }
    native::Return(c, dst, 0);
}
namespace native {
// rt_stats: who copies how much through the CRT memcpy/memmove (bytes by return address, logged with the render stats).
void MemmoveStatsLog() {
    g_memmove_stats = true;
    std::lock_guard<std::mutex> lock(g_memmove_mutex);
    std::vector<std::pair<uint64_t, uint32_t>> top;
    uint64_t total = 0, calls = 0;
    for (auto& [ret, st] : g_memmove) { top.push_back({st.second, ret}); total += st.second; calls += st.first; }
    std::sort(top.rbegin(), top.rend());
    Log("memmove: %llu MB in %llu calls", (unsigned long long)(total >> 20), (unsigned long long)calls);
    for (size_t i = 0; i < top.size() && i < 8; ++i)
        Log("memmove from %08x: %llu MB, %llu calls", top[i].second, (unsigned long long)(top[i].first >> 20), (unsigned long long)g_memmove[top[i].second].first);
    g_memmove.clear();
}
}  // namespace native
// Game state for the touch controls and autoplay (1 player on foot, 4 movie, 8 state known).
// shortcut: always "unknown" until the UE3 state is read from the engine; touch layout stays on the default.
namespace native {
extern std::atomic<uint64_t> g_frames;  // d3d9.cpp
// Logs a named input signal when its value changes (frame number first), to find which one tells menu from gameplay.
void ProbeLog(const char* what, int v) {
    static std::mutex m;
    static std::map<std::string, int> last;
    std::lock_guard<std::mutex> l(m);
    auto it = last.find(what);
    if (it != last.end() && it->second == v) return;
    last[what] = v;
    Log("probe: frame %llu %s = %d", (unsigned long long)g_frames.load(), what, v);
}
// For the touch layout.
std::atomic<uint64_t> g_mouse_poll_frame{0};
extern std::atomic<uint64_t> g_bink_frame;  // bink.cpp
int GameStateBits() {
    const uint64_t frame = g_frames.load(std::memory_order_relaxed);
    // Only movies are known for sure: UE3 polls the DirectInput mouse from frame 8 on and only now and then, in menus
    // as in gameplay, so menu vs on foot stays the player's choice (the ИГРА/МЕНЮ pill)
    // a movie decoding frames right now: UE3 keeps some Bink movies open (from memory, no name) after they stop
    const uint64_t movie = g_bink_frame.load(std::memory_order_relaxed);
    return movie && frame - movie < 15 ? 4 | 8 : 0;
}
}
// FSystemSettings::ApplyNewSettings(const FSystemSettingsData& New, ...), thiscall: the game profile applies a
// resolution of its own (1280x720 on a new profile, whatever the mode lists say); the render size we chose
// (render_height, by the phone's class) wins. FSystemSettingsData: ResX +0x3fc, ResY +0x400.
extern "C" void Hook_ApplySystemSettings(Ctx* c) {
    int w = 0, h = 0;
    native::ClientSize(&w, &h);
    const uint32_t data = native::Arg(c, 0);
    if (!data || w <= 0 || h <= 0) return;
    const uint32_t rx = R32(data + 0x3fc), ry = R32(data + 0x400);
    if (rx != uint32_t(w) || ry != uint32_t(h)) {
        native::Log("resolution: the game asked %ux%u, using the render size %dx%d", rx, ry, w, h);
        W32(data + 0x3fc, uint32_t(w));
        W32(data + 0x400, uint32_t(h));
    }
}
#ifdef __ANDROID__
#include <jni.h>
extern "C" JNIEXPORT jint JNICALL Java_com_outlastre_game_TouchControls_nativeGameState(JNIEnv*, jclass) {
    return native::GameStateBits();
}
#endif
#include "extra_natives.inc"

// msvcr100 _JumpToContinuation(target, pRN), stdcall: the CRT's own sequence, with the final `jmp eax` replaced by a
// landing in the host frame of the function that installed pRN (docs/exceptions.md).
extern "C" void Native_78b238cc(Ctx* c) {
    using namespace native;
    const uint32_t target = Arg(c, 0), node = Arg(c, 1), head = R32(c->fs_base);
    W32(c->fs_base, R32(head));
    c->ebp = node + 12;
    c->esp = R32(node - 4);
    c->eax = target;
    c->ebx = node;
    RecompEhResume(c, node, target);
}

// _EH4_TransferToHandler (ecx = __except block, edx = frame ebp), every CRT copy: the CRT sets ebp, clears the other
// registers and jumps into the middle of the function; here the jump lands in that function's host frame instead.
// The registration __SEH_prolog4 installed sits at ebp - 0x10; the block itself restores esp from [ebp - 0x18].
extern "C" void EhTransferToHandler(Ctx* c) {
    using namespace native;
    const uint32_t target = c->ecx;
    c->ebp = c->edx;
    c->esi = target;
    c->eax = c->ebx = c->ecx = c->edx = c->edi = 0;
    RecompEhResume(c, c->ebp - 0x10, target);
}
#define EH4_TRANSFER(va) extern "C" void Native_##va(Ctx* c) { EhTransferToHandler(c); }
#include "eh4_natives.inc"
