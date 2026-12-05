// Imports of OLGame.exe with a small, self-contained implementation: winmm timer periods, the Steam API (the GOG build
// still links steam_api.dll but runs without Steam), the D3DX math the game imports from d3dx9_27, and an offline
// Winsock. Everything
// else missing logs and stops when called (imports.cpp), so real gaps show up in the log.
#include <sys/stat.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "win.h"

namespace native {

uint32_t NewDirectInput8();  // dinput.cpp
void ClientSize(int* w, int* h);  // user32.cpp

namespace {

// ---- winmm (timeGetTime: misc.cpp) ----
void w_timeBeginPeriod(Ctx* c) { Return(c, 0, 1); }  // TIMERR_NOERROR
void w_timeEndPeriod(Ctx* c) { Return(c, 0, 1); }

// ---- steam_api: what GOG's replacement steam_api.dll does: SteamAPI_Init succeeds and SteamApps() is a static
// ISteamApps whose answers come from no Steam client at all (owned, DLC installed, not low violence). The game quits
// right after a failed SteamAPI_Init. Methods are thiscall; their slots are import thunks of made-up names. ----
void s_SteamAPI_Init(Ctx* c) { Return(c, 0); }  // no Steam client: UE3 falls back to its offline subsystem
void s_SteamAPI_Shutdown(Ctx* c) { Return(c, 0); }
void a_True0(Ctx* c) { Return(c, 1); }
void a_False0(Ctx* c) { Return(c, 0); }
void a_True1(Ctx* c) { Return(c, 1, 1); }
void a_Language(Ctx* c) {
    static uint32_t english = GuestStrdup("english"), russian = GuestStrdup("russian");
    static const bool ru = Setting("locale", "ru-ru").rfind("ru", 0) == 0;
    Return(c, ru ? russian : english);
}
void s_SteamApps(Ctx* c) {
    static uint32_t object = 0;
    if (!object) {
        // ISteamApps (v002): BIsSubscribed, BIsLowViolence, BIsCybercafe, BIsVACBanned, GetCurrentGameLanguage,
        // GetAvailableGameLanguages, BIsSubscribedApp(appid), BIsDlcInstalled(appid)
        static const char* methods[] = {"ISteamApps::BIsSubscribed", "ISteamApps::BIsLowViolence",
                                        "ISteamApps::BIsCybercafe", "ISteamApps::BIsVACBanned",
                                        "ISteamApps::GetCurrentGameLanguage", "ISteamApps::GetAvailableGameLanguages",
                                        "ISteamApps::BIsSubscribedApp", "ISteamApps::BIsDlcInstalled"};
        uint32_t vtable = HeapAlloc(4 * 8);
        for (int i = 0; i < 8; ++i) W32(vtable + 4 * uint32_t(i), ImportThunk("steam_api.dll", methods[i]));
        object = HeapAlloc(4);
        W32(object, vtable);
    }
    Return(c, object);
}

// ---- Winsock (wsock32 by ordinal): started, but no network; every socket call fails as on a machine
// without a connection, which the game's online features handle on their own ----
constexpr uint32_t kWsaENetDown = 10050, kSocketError = 0xffffffffu;
uint32_t g_wsa_error = 0;
void ws_WSAStartup(Ctx* c) {
    uint32_t data = Arg(c, 1);  // WSADATA: wVersion, wHighVersion, szDescription[257], szSystemStatus[129], ...
    memset(Ptr<void>(data), 0, 400);
    W16(data, uint16_t(Arg(c, 0)));
    W16(data + 2, 0x0202);
    strcpy(Str(data + 4), "native host: offline");
    Return(c, 0, 2);
}
void ws_WSACleanup(Ctx* c) { Return(c, 0); }
void ws_WSAGetLastError(Ctx* c) { Return(c, g_wsa_error); }
template <int Args>
void ws_Fail(Ctx* c) {
    g_wsa_error = kWsaENetDown;
    Return(c, kSocketError, Args);
}
template <int Args>
void ws_Null(Ctx* c) {
    g_wsa_error = kWsaENetDown;
    Return(c, 0, Args);
}
void ws_inet_addr(Ctx* c) {
    unsigned a, b, d, e;
    const char* s = Str(Arg(c, 0));
    uint32_t r = 0xffffffffu;  // INADDR_NONE
    if (s && sscanf(s, "%u.%u.%u.%u", &a, &b, &d, &e) == 4) r = a | b << 8 | d << 16 | e << 24;
    Return(c, r, 1);
}
void ws_WSAFDIsSet(Ctx* c) { Return(c, 0, 2); }

// ---- shell32: known folders under C:\Users\Player (native_c next to the game, kernel32.cpp HostRootFor), apart
// from the Windows install's own saves ----
void sh_SHGetFolderPathW(Ctx* c) {
    uint32_t csidl = Arg(c, 1) & 0xff, out = Arg(c, 4);
    const char* path = nullptr;
    switch (csidl) {
        case 0x05: path = "C:\\Users\\Player\\Documents"; break;              // CSIDL_PERSONAL
        case 0x1a: path = "C:\\Users\\Player\\AppData\\Roaming"; break;       // CSIDL_APPDATA
        case 0x1c: path = "C:\\Users\\Player\\AppData\\Local"; break;         // CSIDL_LOCAL_APPDATA
        case 0x23: path = "C:\\ProgramData"; break;                           // CSIDL_COMMON_APPDATA
        case 0x2e: path = "C:\\Users\\Public\\Documents"; break;              // CSIDL_COMMON_DOCUMENTS
        case 0x10: path = "C:\\Users\\Player\\Desktop"; break;                // CSIDL_DESKTOPDIRECTORY
        case 0x27: path = "C:\\Users\\Player\\Pictures"; break;               // CSIDL_MYPICTURES
        case 0x0d: path = "C:\\Users\\Player\\Music"; break;                  // CSIDL_MYMUSIC
        case 0x0e: path = "C:\\Users\\Player\\Videos"; break;                 // CSIDL_MYVIDEO
    }
    if (!path) {
        Log("SHGetFolderPathW(csidl %02x): unknown folder", csidl);
        Return(c, 0x80004005u, 5);
        return;
    }
    // Create it (and its parents) on the host so the game finds it as on a fresh Windows profile.
    std::string host = HostPath(path);
    for (size_t i = 1; i <= host.size(); ++i) {
        if (i == host.size() || host[i] == '/') mkdir(host.substr(0, i).c_str(), 0755);
    }
    PutWideString(out, 260, path);
    Return(c, 0, 5);
}
void sh_ShellExecuteW(Ctx* c) {
    Log("ShellExecuteW(%s): not supported", WideToUtf8(Arg(c, 2)).c_str());
    Return(c, 2, 6);  // <= 32: failed (ERROR_FILE_NOT_FOUND)
}

// ---- dinput8 (dinput.cpp) ----
uint32_t NewDirectInputObject() { return NewDirectInput8(); }
void di_DirectInput8Create(Ctx* c) {
    if (!Arg(c, 3)) {
        Return(c, 0x80004003u, 5);  // E_POINTER
        return;
    }
    W32(Arg(c, 3), NewDirectInputObject());
    Return(c, 0, 5);
}

void g_DeleteObject(Ctx* c) { Return(c, 1, 1); }
void g_DeleteDC(Ctx* c) { Return(c, 1, 1); }
void g_CreateDCA(Ctx* c) { Return(c, 0x00050001u, 4); }

// ---- imm32: no input method editor (text comes in as WM_CHAR) ----
void i_Zero1(Ctx* c) { Return(c, 0, 1); }
void i_Zero2(Ctx* c) { Return(c, 0, 2); }
void i_Zero3(Ctx* c) { Return(c, 0, 3); }
void i_Zero4(Ctx* c) { Return(c, 0, 4); }
void i_Zero6(Ctx* c) { Return(c, 0, 6); }
void i_One2(Ctx* c) { Return(c, 1, 2); }

// ---- dbghelp: no symbols (the crash reporter writes addresses only) ----
void dh_SymInitialize(Ctx* c) { Return(c, 0, 3); }
void dh_SymSetOptions(Ctx* c) { Return(c, Arg(c, 0), 1); }
void dh_SymLoadModule64(Ctx* c) { Return(c, 0, 7); }  // hProcess, hFile, name, module, base (64), size
void dh_SymGetSymFromAddr64(Ctx* c) { Return(c, 0, 5); }  // hProcess, address (64), displacement*, symbol*
void dh_SymGetLineFromAddr64(Ctx* c) { Return(c, 0, 5); }

const ImportDef kStubs[] = {
     {"gdi32.dll", "DeleteObject", g_DeleteObject},
    {"gdi32.dll", "DeleteDC", g_DeleteDC}, {"gdi32.dll", "CreateDCA", g_CreateDCA},
    {"imm32.dll", "ImmGetContext", i_Zero1}, {"imm32.dll", "ImmReleaseContext", i_One2},
     {"imm32.dll", "ImmGetCompositionStringW", i_Zero4},
    {"imm32.dll", "ImmSetCompositionStringW", i_Zero6}, {"imm32.dll", "ImmNotifyIME", i_Zero4},
    {"imm32.dll", "ImmSetOpenStatus", i_Zero2}, {"imm32.dll", "ImmGetOpenStatus", i_Zero1},
     {"imm32.dll", "ImmGetConversionStatus", i_Zero3},
    {"imm32.dll", "ImmSetConversionStatus", i_Zero3}, {"imm32.dll", "ImmGetCandidateListW", i_Zero4},
    {"dbghelp.dll", "SymInitialize", dh_SymInitialize}, {"dbghelp.dll", "SymSetOptions", dh_SymSetOptions},
     {"dbghelp.dll", "SymLoadModule64", dh_SymLoadModule64},
    {"dbghelp.dll", "SymGetSymFromAddr64", dh_SymGetSymFromAddr64},
    {"dbghelp.dll", "SymGetLineFromAddr64", dh_SymGetLineFromAddr64},
    {"dinput8.dll", "DirectInput8Create", di_DirectInput8Create},
    {"shell32.dll", "SHGetFolderPathW", sh_SHGetFolderPathW},
    {"shell32.dll", "ShellExecuteW", sh_ShellExecuteW},
       // socket
        // closesocket
        // bind
        // connect
       // listen
        // accept
       // send
       // sendto
       // recv
       // recvfrom
       // select
       // ioctlsocket
       // shutdown
       // setsockopt
        // getsockopt
        // getsockname
        // getpeername
       // gethostbyname
    {"wsock32.dll", "#115", ws_WSAStartup}, {"wsock32.dll", "#116", ws_WSACleanup},
    {"wsock32.dll", "#111", ws_WSAGetLastError},
    {"wsock32.dll", "#23", ws_Fail<3>},  // socket
    {"wsock32.dll", "#3", ws_Fail<1>},  // closesocket
    {"wsock32.dll", "#2", ws_Fail<3>},  // bind
    {"wsock32.dll", "#4", ws_Fail<3>},  // connect
    {"wsock32.dll", "#13", ws_Fail<2>},  // listen
    {"wsock32.dll", "#1", ws_Fail<3>},  // accept
    {"wsock32.dll", "#19", ws_Fail<4>},  // send
    {"wsock32.dll", "#20", ws_Fail<6>},  // sendto
    {"wsock32.dll", "#16", ws_Fail<4>},  // recv
    {"wsock32.dll", "#17", ws_Fail<6>},  // recvfrom
    {"wsock32.dll", "#18", ws_Fail<5>},  // select
    {"wsock32.dll", "#12", ws_Fail<3>},  // ioctlsocket
    {"wsock32.dll", "#21", ws_Fail<5>},  // setsockopt
    {"wsock32.dll", "#7", ws_Fail<5>},  // getsockopt
    {"wsock32.dll", "#6", ws_Fail<3>},  // getsockname
    {"wsock32.dll", "#52", ws_Null<1>},  // gethostbyname
    {"wsock32.dll", "#10", ws_inet_addr},
    {"wsock32.dll", "#151", ws_WSAFDIsSet},
    {"winmm.dll", "timeBeginPeriod", w_timeBeginPeriod},
    {"winmm.dll", "timeEndPeriod", w_timeEndPeriod},
    {"steam_api.dll", "SteamAPI_Init", s_SteamAPI_Init},
    {"steam_api.dll", "SteamAPI_Shutdown", s_SteamAPI_Shutdown},
    {"steam_api.dll", "SteamApps", s_SteamApps},
    {"steam_api.dll", "ISteamApps::BIsSubscribed", a_True0},
    {"steam_api.dll", "ISteamApps::BIsLowViolence", a_False0},
    {"steam_api.dll", "ISteamApps::BIsCybercafe", a_False0},
    {"steam_api.dll", "ISteamApps::BIsVACBanned", a_False0},
    {"steam_api.dll", "ISteamApps::GetCurrentGameLanguage", a_Language},
    {"steam_api.dll", "ISteamApps::GetAvailableGameLanguages", a_Language},
    {"steam_api.dll", "ISteamApps::BIsSubscribedApp", a_True1},
    {"steam_api.dll", "ISteamApps::BIsDlcInstalled", a_True1},
};
ImportRegistrar g_stubs(kStubs);

}  // namespace

}  // namespace native
