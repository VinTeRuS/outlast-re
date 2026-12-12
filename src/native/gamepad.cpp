// XInput 1.3 for the native host on SDL game controllers (any pad SDL knows: Xbox, PlayStation, Android
// Bluetooth pads). Outlast reads only slot 0, so every pad is merged into it.
#include <set>
#include <SDL2/SDL.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "guest.h"

namespace native {

namespace {

constexpr uint32_t kNotConnected = 1167;  // ERROR_DEVICE_NOT_CONNECTED

std::mutex g_mutex;
SDL_GameController* g_pads[8] = {};  // all merged into XInput slot 0
uint32_t g_packet = 0;

// autoplay's virtual pad in slot 0 (`pad lt 255`, `pad ry -8000`...): pad input on the PC test rig (#34 #52)
bool g_fake_on = false;
uint16_t g_fake_buttons = 0;
uint8_t g_fake_lt = 0, g_fake_rt = 0;
int16_t g_fake_axes[4] = {};  // lx ly rx ry, XInput signs (up is positive)
bool Fake(uint32_t index) { return g_fake_on && index == 0; }

// True if SDL device j is a pad to use: not a virtual device, a game controller (or given the fallback mapping).
bool Acceptable(int j) {
    // "uinput-*" is a virtual device injected by the phone's software (Xiaomi game tools); it would take
    // slot 0 and leave the real pad dead in gameplay (outlast-re #3). Skipped before any mapping too.
    const char* jname = SDL_JoystickNameForIndex(j);
    if (jname && SDL_strncasecmp(jname, "uinput-", 7) == 0) {
        static std::set<SDL_JoystickID> skipped;
        if (skipped.insert(SDL_JoystickGetDeviceInstanceID(j)).second)
            Log("xinput: skipped virtual input device \"%s\"", jname);
        return false;
    }
    if (!SDL_IsGameController(j)) {  // seen once per device: why a pad does not work (issue #21)
        static std::set<SDL_JoystickID> told;
        if (told.insert(SDL_JoystickGetDeviceInstanceID(j)).second) {
            char guid[64];
            SDL_JoystickGetGUIDString(SDL_JoystickGetDeviceGUID(j), guid, sizeof guid);
            // A pad SDL has no mapping for worked in menus (its keys arrive as keyboard keys) but not in
            // gameplay, which reads XInput only (GameSir G8+, outlast-re #3). One with sticks and enough
            // buttons gets SDL's own Android layout; other devices (sensors, remotes) stay out.
            int axes = 0, buttons = 0;
            if (SDL_Joystick* js = SDL_JoystickOpen(j)) {
                axes = SDL_JoystickNumAxes(js);
                buttons = SDL_JoystickNumButtons(js);
                SDL_JoystickClose(js);
            }
            const bool fallback = axes >= 4 && buttons >= 10;
            Log("xinput: joystick \"%s\" (%s, %d axes, %d buttons) is not a game controller for SDL%s",
                SDL_JoystickNameForIndex(j), guid, axes, buttons, fallback ? ": default Android mapping" : "");
            if (fallback) {
                const std::string m = std::string(guid) + ",fallback," +
                    "a:b0,b:b1,x:b2,y:b3,back:b4,guide:b5,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,"
                    "rightshoulder:b10,dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,leftx:a0,lefty:a1,rightx:a2,"
                    "righty:a3,lefttrigger:a4,righttrigger:a5,";
                SDL_GameControllerAddMapping(m.c_str());
            }
        }
        if (!SDL_IsGameController(j)) return false;
    }
    return true;
}

// Opens every acceptable controller and drops detached ones. Rescans on a device count change or once a second.
void SyncPads() {
    for (auto*& p : g_pads) {
        if (p && !SDL_GameControllerGetAttached(p)) {
            Log("xinput: pad 0 -= %s", SDL_GameControllerName(p));
            SDL_GameControllerClose(p);
            p = nullptr;
        }
    }
    static int last_n = -1;
    static uint32_t last_t = 0;
    const int n = SDL_NumJoysticks();
    const uint32_t now = SDL_GetTicks();
    if (n == last_n && now - last_t < 1000) return;
    last_n = n, last_t = now;
    for (int j = 0; j < n; ++j) {
        if (!Acceptable(j)) continue;
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(j);
        SDL_GameController** slot = nullptr;
        bool used = false;
        for (auto*& p : g_pads) {
            if (p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) == id) used = true;
            if (!p && !slot) slot = &p;
        }
        if (used || !slot) continue;
        if ((*slot = SDL_GameControllerOpen(j))) {  // the mapping shows which Android axes SDL reads as each stick and trigger (#34)
            char* m = SDL_GameControllerMapping(*slot);
            Log("xinput: pad 0 += %s (%s)", SDL_GameControllerName(*slot), m ? m : "no mapping");
            SDL_free(m);
        }
    }
}

int16_t Axis(SDL_GameController* p, SDL_GameControllerAxis a, bool invert) {
    int v = SDL_GameControllerGetAxis(p, a);
    if (invert) v = -v - 1;  // SDL: down is positive; XInput: up is positive
    return int16_t(v);
}

void x_XInputGetState(Ctx* c) {
    // XINPUT_STATE: dwPacketNumber, XINPUT_GAMEPAD {wButtons, bLeftTrigger, bRightTrigger, sThumbLX, sThumbLY,
    // sThumbRX, sThumbRY}
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Fake(Arg(c, 0))) {
        uint32_t s = Arg(c, 1);
        W32(s, ++g_packet);
        W16(s + 4, g_fake_buttons);
        W8(s + 6, g_fake_lt);
        W8(s + 7, g_fake_rt);
        for (int i = 0; i < 4; ++i) W16(s + 8 + 2 * i, uint16_t(g_fake_axes[i]));
        Return(c, 0, 2);
        return;
    }
    SyncPads();
    bool any = false;
    for (auto* p : g_pads) any |= p != nullptr;
    if (Arg(c, 0) != 0 || !any) {
        Return(c, kNotConnected, 2);
        return;
    }
    static const struct {
        SDL_GameControllerButton b;
        uint16_t x;
    } kButtons[] = {
        {SDL_CONTROLLER_BUTTON_DPAD_UP, 0x0001}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0x0002},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0x0004}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0x0008},
        {SDL_CONTROLLER_BUTTON_START, 0x0010}, {SDL_CONTROLLER_BUTTON_BACK, 0x0020},
        {SDL_CONTROLLER_BUTTON_LEFTSTICK, 0x0040}, {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 0x0080},
        {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x0100}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x0200},
        {SDL_CONTROLLER_BUTTON_A, 0x1000}, {SDL_CONTROLLER_BUTTON_B, 0x2000},
        {SDL_CONTROLLER_BUTTON_X, 0x4000}, {SDL_CONTROLLER_BUTTON_Y, 0x8000},
    };
    // Merge: buttons OR-ed, triggers max, each stick (x and y together) from the pad that has it furthest out.
    uint16_t buttons = 0;
    uint8_t lt = 0, rt = 0;
    int16_t st[4] = {};  // lx ly rx ry
    int64_t best[2] = {-1, -1};
    for (auto* p : g_pads) {
        if (!p) continue;
        for (const auto& b : kButtons) {
            if (SDL_GameControllerGetButton(p, b.b)) buttons |= b.x;
        }
        lt = std::max(lt, uint8_t(SDL_GameControllerGetAxis(p, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7));
        rt = std::max(rt, uint8_t(SDL_GameControllerGetAxis(p, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7));
        for (int k = 0; k < 2; ++k) {
            int16_t x = Axis(p, k ? SDL_CONTROLLER_AXIS_RIGHTX : SDL_CONTROLLER_AXIS_LEFTX, false);
            int16_t y = Axis(p, k ? SDL_CONTROLLER_AXIS_RIGHTY : SDL_CONTROLLER_AXIS_LEFTY, true);
            int64_t m = int64_t(x) * x + int64_t(y) * y;
            if (m > best[k]) best[k] = m, st[2 * k] = x, st[2 * k + 1] = y;
        }
    }
    uint32_t s = Arg(c, 1);
    W32(s, ++g_packet);
    W16(s + 4, buttons);
    W8(s + 6, lt);
    W8(s + 7, rt);
    for (int i = 0; i < 4; ++i) W16(s + 8 + 2 * i, uint16_t(st[i]));
    // input_log = 1: the range of the triggers and the right stick each second (camera jumps while aiming, #34 #52)
    static const bool log = SettingInt("input_log", 0) != 0;
    if (log && Arg(c, 0) == 0) {  // slot 0 only: a second pad's values in between would look like jumps
        static int lo[4] = {255, 255, 32767, 32767}, hi[4] = {0, 0, -32768, -32768};
        static uint32_t since = 0;
        int v[4] = {R8(s + 6), R8(s + 7), int16_t(R16(s + 12)), int16_t(R16(s + 14))};
        for (int i = 0; i < 4; ++i) lo[i] = std::min(lo[i], v[i]), hi[i] = std::max(hi[i], v[i]);
        // jumps between two reads (~33 ms): a thumb cannot cross the whole range that fast, a flaky axis can
        static int prev_rx = 0, prev_ry = 0, max_step = 0, jumps = 0;
        int step = std::max(std::abs(v[2] - prev_rx), std::abs(v[3] - prev_ry));
        max_step = std::max(max_step, step);
        if (step > 40000) ++jumps;
        prev_rx = v[2], prev_ry = v[3];
        uint32_t now = SDL_GetTicks();
        if (now - since >= 1000) {
            if (hi[0] || hi[1] || lo[2] < -3000 || hi[2] > 3000 || lo[3] < -3000 || hi[3] > 3000)
                Log("input: pad in 1 s: LT %d..%d RT %d..%d RX %d..%d RY %d..%d, right stick max step %d, %d jumps over 40000",
                    lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], lo[3], hi[3], max_step, jumps);
            max_step = jumps = 0;
            for (int i = 0; i < 4; ++i) lo[i] = i < 2 ? 255 : 32767, hi[i] = i < 2 ? 0 : -32768;
            since = now;
        }
    }
    Return(c, 0, 2);
}

void x_XInputSetState(Ctx* c) {
    // XINPUT_VIBRATION: wLeftMotorSpeed, wRightMotorSpeed
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Fake(Arg(c, 0))) {
        Return(c, 0, 2);
        return;
    }
    SyncPads();
    bool any = false;
    for (auto* p : g_pads) {
        if (!p || Arg(c, 0) != 0) continue;
        SDL_GameControllerRumble(p, R16(Arg(c, 1)), R16(Arg(c, 1) + 2), 1000);
        any = true;
    }
    Return(c, any ? 0 : kNotConnected, 2);
}

// XInput 1.3 is imported by ordinal: #2 XInputGetState, #3 XInputSetState, #4 XInputGetCapabilities.
const ImportDef kXInput[] = {
    {"xinput1_3.dll", "#2", x_XInputGetState},         {"xinput1_3.dll", "#3", x_XInputSetState},
};
ImportRegistrar g_xinput(kXInput);

}  // namespace

// autoplay: `pad <field> <value>`; field = on, lt, rt, lx, ly, rx, ry, buttons (XINPUT bits).
void FakePad(const std::string& field, int v) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fake_on = true;
    if (field == "off") g_fake_on = false;
    else if (field == "lt") g_fake_lt = uint8_t(v);
    else if (field == "rt") g_fake_rt = uint8_t(v);
    else if (field == "buttons") g_fake_buttons = uint16_t(v);
    else if (field == "lx") g_fake_axes[0] = int16_t(v);
    else if (field == "ly") g_fake_axes[1] = int16_t(v);
    else if (field == "rx") g_fake_axes[2] = int16_t(v);
    else if (field == "ry") g_fake_axes[3] = int16_t(v);
    Log("autoplay: pad %s %d", field.c_str(), v);
}

}  // namespace native
