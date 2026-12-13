// XAM: users/profiles, input, notifications, content (saves), system UI.
#include "kernel.h"
#include "loader.h"
#include "vfs.h"
#include "dlc.h"
#include "achievements.h"
#include "keymap.h"
#include <functional>
#include <atomic>
#include <deque>
#include <mutex>
#include <fstream>
#include <vector>
#include <windows.h>
#include <xinput.h>

namespace fs = std::filesystem;
using namespace Kernel;

constexpr uint64_t kXuid = 0xB13EBABEBABEBABEull;
constexpr const char* kGamertag = "Player";
constexpr uint32_t ERROR_INSUFFICIENT_BUFFER_ = 122;
constexpr uint32_t ERROR_CANCELLED_ = 1223;
constexpr uint32_t ERROR_EMPTY_ = 4306;
constexpr uint32_t ERROR_PATH_NOT_FOUND_ = 3;
constexpr uint32_t ERROR_ALREADY_EXISTS_ = 183;

// Async XAM calls: complete the XOVERLAPPED immediately and report pending.
static uint32_t Finish(uint32_t overlapped, uint32_t result, uint32_t length = 0)
{
    if (!overlapped) return result;
    CompleteOverlapped(overlapped, result, length);
    return ERROR_IO_PENDING;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
GUEST_EXPORT(XamAlloc)
{
    uint32_t size = ARG(1), pOut = ARG(2);
    uint32_t p = Memory::AllocVirtual(size);
    if (pOut) Store32(pOut, p);
    RETURN(p ? ERROR_SUCCESS : 8 /*ERROR_NOT_ENOUGH_MEMORY*/);
}

GUEST_EXPORT(XamFree) { Memory::FreeVirtual(ARG(0)); RETURN(ERROR_SUCCESS); }

// ---------------------------------------------------------------------------
// System info
// ---------------------------------------------------------------------------
GUEST_EXPORT(XGetLanguage) { RETURN(1); }          // English
GUEST_EXPORT(XGetAVPack) { RETURN(6); }            // HDMI
GUEST_EXPORT(XGetGameRegion) { RETURN(0xFFFF); }
GUEST_EXPORT(XamGetSystemVersion) { RETURN(0x20446700); }

void WriteVideoMode(uint32_t p);   // video.cpp
GUEST_EXPORT(XGetVideoMode) { WriteVideoMode(ARG(0)); RETURN(0); }

GUEST_EXPORT(XamGetExecutionId)
{
    uint32_t info = Loader::XexHeaderField(Loader::XexHeader(), 0x00040006);
    if (ARG(0)) Store32(ARG(0), info);
    RETURN(info ? STATUS_SUCCESS : STATUS_NOT_FOUND);
}

GUEST_EXPORT(XamLoaderLaunchTitle) { LOG("XamLoaderLaunchTitle: exiting\n"); ExitProcess(0); }
GUEST_EXPORT(XamLoaderTerminateTitle) { LOG("XamLoaderTerminateTitle: exiting\n"); ExitProcess(0); }

// Launch data passed between titles. Nothing launches this title with data, but a
// title may set some for itself (kept in memory for this run).
static std::vector<uint8_t> g_launchData;

GUEST_EXPORT(XamLoaderSetLaunchData)
{
    uint32_t data = ARG(0), size = ARG(1);
    g_launchData.assign(GuestPtr<uint8_t>(data), GuestPtr<uint8_t>(data) + size);
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamLoaderGetLaunchData)
{
    uint32_t buffer = ARG(0), size = ARG(1);
    if (g_launchData.empty()) RETURN(ERROR_NOT_FOUND);
    uint32_t n = std::min<uint32_t>(size, uint32_t(g_launchData.size()));
    memcpy(GuestPtr<uint8_t>(buffer), g_launchData.data(), n);
    RETURN(ERROR_SUCCESS);
}

// ---------------------------------------------------------------------------
// Users
// ---------------------------------------------------------------------------
GUEST_EXPORT(XamUserGetSigninState) { RETURN(ARG(0) == 0 ? 1 : 0); }   // signed in locally

GUEST_EXPORT(XamUserGetSigninInfo)
{
    uint32_t user = ARG(0), info = ARG(2);
    memset(GuestPtr(info), 0, 0x28);
    if (user != 0) RETURN(1525 /*ERROR_NO_SUCH_USER*/);
    Store64(info + 0x00, kXuid);
    Store32(info + 0x08, 0);
    Store32(info + 0x0C, 1);
    memcpy(GuestPtr(info + 0x18), kGamertag, strlen(kGamertag));
    RETURN(ERROR_SUCCESS);
}

// XamUserGetName(userIndex, buffer, bufferSize): the gamertag as a NUL-terminated ANSI string.
GUEST_EXPORT(XamUserGetName)
{
    uint32_t user = ARG(0), buffer = ARG(1), size = ARG(2);
    if (user != 0) RETURN(1168);   // ERROR_NOT_FOUND: only user 0 is signed in
    if (!buffer || !size) RETURN(87);   // ERROR_INVALID_PARAMETER
    uint32_t n = (std::min)(uint32_t(strlen(kGamertag)), size - 1);
    memcpy(GuestPtr(buffer), kGamertag, n);
    Store8(buffer + n, 0);
    RETURN(0);
}

GUEST_EXPORT(XamUserGetXUID)
{
    if (ARG(0) != 0) RETURN(1525);
    if (ARG(2)) Store64(ARG(2), kXuid);
    RETURN(ERROR_SUCCESS);
}

// (user, privilege, result*). The profile is local with no Xbox Live account, so the online
// privileges (multiplayer, communications, presence, profile viewing, content sharing and
// purchases: 235-254) are not held; the game then leaves out its EA/Live sign-in and Autolog.
GUEST_EXPORT(XamUserCheckPrivilege)
{
    uint32_t priv = ARG(1);
    bool held = priv < 235 || priv > 254;
    static std::atomic<uint32_t> logged{ 0 };
    if (logged++ < 16) LOG("XamUserCheckPrivilege(user %u, %u): %s\n", ARG(0), priv, held ? "held" : "not held");
    if (ARG(2)) Store32(ARG(2), held ? 1 : 0);
    RETURN(ERROR_SUCCESS);
}

// Profile settings. X_USER_PROFILE_SETTING (0x28): source (0 no value, 1 default, 2 title),
// user index at 0x08, setting id at 0x10, X_USER_DATA at 0x18 (type byte; value or
// cbData/pbData at 0x20/0x24). The id holds the type (bits 28-31) and maximum size (16-27).
// Written settings persist in userdata/profile/<title>_<id>.bin: the type byte, then the
// 8-byte value or the binary/string bytes. Trials keeps its progress in the three
// title-specific binary settings (63E83FFF/FE/FD).
namespace
{
    fs::path ProfileFile(uint32_t titleId, uint32_t id)
    {
        char name[32];
        snprintf(name, sizeof(name), "%08X_%08X.bin", titleId, id);
        return Vfs::UserDir() / "profile" / name;
    }
    std::mutex g_profileLock;
}

// XamUserReadProfileSettings(titleId, userIndex, xuidCount, xuids, settingCount,
//   settingIds, pcbResults, results, overlapped)
GUEST_EXPORT(XamUserReadProfileSettings)
{
    uint32_t titleId = ARG(0), settingCount = ARG(4), settingIds = ARG(5), pcb = ARG(6), results = ARG(7), ov = ARG(8);
    uint32_t xuidCount = (std::max)(ARG(2), 1u);
    uint32_t total = settingCount * xuidCount;
    std::lock_guard lock(g_profileLock);
    std::vector<std::vector<uint8_t>> stored(total);
    uint32_t need = 8 + total * 0x28;
    for (uint32_t i = 0; i < total; i++)
    {
        uint32_t id = Load32(settingIds + (i % settingCount) * 4);
        std::ifstream f(ProfileFile(titleId, id), std::ios::binary);
        if (f) stored[i].assign(std::istreambuf_iterator<char>(f), {});
        uint8_t type = stored[i].empty() ? 0 : stored[i][0];
        if (type == 4 || type == 6) need += (uint32_t(stored[i].size() - 1) + 7) & ~7u;
    }
    if (!results || Load32(pcb) < need)
    {
        Store32(pcb, need);
        RETURN(ERROR_INSUFFICIENT_BUFFER_);
    }
    memset(GuestPtr(results), 0, need);
    Store32(results + 0, total);
    Store32(results + 4, results + 8);
    uint32_t extra = results + 8 + total * 0x28;
    for (uint32_t i = 0; i < total; i++)
    {
        uint32_t s = results + 8 + i * 0x28;
        uint32_t id = Load32(settingIds + (i % settingCount) * 4);
        Store32(s + 0x08, ARG(1));                        // user index
        Store32(s + 0x10, id);
        auto& v = stored[i];
        if (v.empty()) continue;                          // no value: the game uses its defaults
        Store32(s + 0x00, 2);                             // XSOURCE_TITLE
        uint8_t type = v[0];
        *GuestPtr<uint8_t>(s + 0x18) = type;
        if (type == 4 || type == 6)
        {
            uint32_t n = uint32_t(v.size() - 1);
            memcpy(GuestPtr(extra), v.data() + 1, n);
            Store32(s + 0x20, n);
            Store32(s + 0x24, extra);
            extra += (n + 7) & ~7u;
        }
        else if (v.size() >= 9)
            memcpy(GuestPtr(s + 0x20), v.data() + 1, 8);
    }
    RETURN(Finish(ov, ERROR_SUCCESS));
}

// XamUserWriteProfileSettings(titleId, userIndex, settingCount, settings, overlapped)
GUEST_EXPORT(XamUserWriteProfileSettings)
{
    uint32_t titleId = ARG(0), count = ARG(2), settings = ARG(3);
    std::lock_guard lock(g_profileLock);
    std::error_code ec;
    fs::create_directories(Vfs::UserDir() / "profile", ec);
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t s = settings + i * 0x28;
        uint32_t id = Load32(s + 0x10);
        uint8_t type = *GuestPtr<uint8_t>(s + 0x18);
        if (!type) type = uint8_t(id >> 28);              // titles may leave it to the id
        std::vector<uint8_t> v{ type };
        if (type == 4 || type == 6)
        {
            uint32_t n = (std::min)(Load32(s + 0x20), 0x10000u), p = Load32(s + 0x24);
            if (p && n) v.insert(v.end(), GuestPtr<uint8_t>(p), GuestPtr<uint8_t>(p) + n);
        }
        else
            v.insert(v.end(), GuestPtr<uint8_t>(s + 0x20), GuestPtr<uint8_t>(s + 0x20) + 8);
        // Write to a temporary file first so a crash never leaves a half-written setting.
        fs::path f = ProfileFile(titleId, id), tmp = f.string() + ".tmp";
        std::ofstream(tmp, std::ios::binary).write((const char*)v.data(), std::streamsize(v.size()));
        fs::rename(tmp, f, ec);
        LOG("XamUserWriteProfileSettings: %08X type %u, %zu bytes\n", id, type, v.size() - 1);
        if (getenv("BURNOUT_PROFILE_LOG"))
        {
            char hex[0x28 * 3 + 1];
            for (int k = 0; k < 0x28; k++) snprintf(hex + k * 3, 4, "%02X ", *GuestPtr<uint8_t>(s + k));
            LOG("  args %08X %08X %08X %08X %08X raw %s\n", ARG(0), ARG(1), ARG(2), ARG(3), ARG(4), hex);
        }
    }
    RETURN(Finish(ARG(4), ERROR_SUCCESS));
}

// ---------------------------------------------------------------------------
// Input: host XInput controllers, plus the keyboard as controller 0 (merged with the
// first pad). Keys come from userdata/keys.ini (runtime/keymap.cpp); by default Up/W =
// accelerate, Down/S = brake, Left/A and Right/D = steer, Space = A (Crashbreaker), Backspace = B,
// X = X, Y = Y, Enter = Start, Escape = Back, Q/E = bumpers, I/J/K/L = d-pad.
// ---------------------------------------------------------------------------
namespace Window { bool Active(); bool KeyDown(int vk); }

static bool KeyboardKey(int vk)
{
    // Keys come from the game window's messages; headless, from the global key state.
    return Window::Active() ? Window::KeyDown(vk) : (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static bool KeyboardPad(XINPUT_STATE& s)
{
    using namespace Keymap;
    auto down = [](Action a) { return Keymap::Down(a, KeyboardKey); };
    memset(&s, 0, sizeof(s));
    // Accelerate/brake also push the left stick up/down, which moves through menus and gives
    // aftertouch after a crash.
    if (down(Accelerate)) { s.Gamepad.bRightTrigger = 255; s.Gamepad.sThumbLY = 32767; }
    if (down(Brake)) { s.Gamepad.bLeftTrigger = 255; s.Gamepad.sThumbLY = -32767; }
    if (down(SteerLeft)) s.Gamepad.sThumbLX = -32767;
    if (down(SteerRight)) s.Gamepad.sThumbLX = 32767;
    static const struct { Action a; WORD button; } kButtons[] = {
        { ButtonA, XINPUT_GAMEPAD_A }, { ButtonB, XINPUT_GAMEPAD_B }, { ButtonX, XINPUT_GAMEPAD_X },
        { ButtonY, XINPUT_GAMEPAD_Y }, { Start, XINPUT_GAMEPAD_START }, { Back, XINPUT_GAMEPAD_BACK },
        { LeftBumper, XINPUT_GAMEPAD_LEFT_SHOULDER }, { RightBumper, XINPUT_GAMEPAD_RIGHT_SHOULDER },
        { DpadUp, XINPUT_GAMEPAD_DPAD_UP }, { DpadDown, XINPUT_GAMEPAD_DPAD_DOWN },
        { DpadLeft, XINPUT_GAMEPAD_DPAD_LEFT }, { DpadRight, XINPUT_GAMEPAD_DPAD_RIGHT },
    };
    for (auto& b : kButtons)
        if (down(b.a)) s.Gamepad.wButtons |= b.button;
    static DWORD packet = 0;
    s.dwPacketNumber = ++packet;
    return true;
}

static bool PadScriptActive() { return false; }   // Trials scripted input (removed)
uint16_t PadScriptState(uint8_t& lt, uint8_t& rt, int16_t& lx, int16_t& ly);

static bool PadLog() { static const bool on = getenv("BURNOUT_PAD_LOG") != nullptr; return on; }
static bool GetPadRaw(uint32_t user, XINPUT_STATE& s);

// Buttons the game must not see right now (set by burnout_hooks.cpp, e.g. Y on the main menu).
static std::atomic<uint16_t> g_blockedButtons{0};
void InputBlockButtons(uint16_t buttons) { g_blockedButtons = buttons; }
static bool GetPadUnblocked(uint32_t user, XINPUT_STATE& s)
{
    if (!GetPadRaw(user, s)) return false;
    s.Gamepad.wButtons &= ~g_blockedButtons.load();
    return true;
}
static bool RideScriptPad(uint8_t& rightTrigger, uint8_t& leftTrigger, int16_t& lx, int16_t& ly, uint16_t& buttons) { return false; }

// Controller state for XamInputGetState: GetPadRaw plus the BURNOUT_RIDE script on controller 0.
static bool GetPad(uint32_t user, XINPUT_STATE& s)
{
    if (!GetPadUnblocked(user, s)) return false;
    uint8_t rt, lt;
    int16_t lx, ly;
    uint16_t buttons;
    if (user == 0 && RideScriptPad(rt, lt, lx, ly, buttons))
    {
        if (rt) s.Gamepad.bRightTrigger = rt;
        if (lt) s.Gamepad.bLeftTrigger = lt;
        if (lx) s.Gamepad.sThumbLX = lx;
        if (ly) s.Gamepad.sThumbLY = ly;
        s.Gamepad.wButtons |= buttons;
    }
    return true;
}

// Controller state for menu keystrokes: GetPadRaw plus only the buttons of the BURNOUT_RIDE
// script (its held throttle and lean would otherwise navigate the menus).
static bool GetPadKeys(uint32_t user, XINPUT_STATE& s)
{
    if (!GetPadUnblocked(user, s)) return false;
    uint8_t rt, lt;
    int16_t lx, ly;
    uint16_t buttons;
    if (user == 0 && RideScriptPad(rt, lt, lx, ly, buttons)) s.Gamepad.wButtons |= buttons;
    return true;
}

static bool GetPadRaw(uint32_t user, XINPUT_STATE& s)
{
    // BURNOUT_PADSCRIPT: controller 0 plays the script and ignores the real keyboard/pad.
    if (user == 0 && PadScriptActive())
    {
        memset(&s, 0, sizeof(s));
        static DWORD packet = 0x20000000;
        s.dwPacketNumber = ++packet;
        s.Gamepad.wButtons = PadScriptState(s.Gamepad.bLeftTrigger, s.Gamepad.bRightTrigger, s.Gamepad.sThumbLX, s.Gamepad.sThumbLY);
        return true;
    }
    // While the overlay's achievement list is open the game sees nothing pressed.
    if (Overlay::CapturesInput())
    {
        memset(&s, 0, sizeof(s));
        static DWORD packet = 0x40000000;
        s.dwPacketNumber = ++packet;
        if (user == 0) return true;
        bool connected = user < 4 && XInputGetState(user, &s) == ERROR_SUCCESS;
        memset(&s.Gamepad, 0, sizeof(s.Gamepad));
        return connected;
    }
    // Controller 0 is the first XInput pad merged with the keyboard.
    bool pad = user < 4 && XInputGetState(user, &s) == ERROR_SUCCESS;
    if (user != 0) return pad;
    XINPUT_STATE k;
    KeyboardPad(k);
    if (!pad) { s = k; return true; }
    auto& g = s.Gamepad;
    g.wButtons |= k.Gamepad.wButtons;
    g.bLeftTrigger = (std::max)(g.bLeftTrigger, k.Gamepad.bLeftTrigger);
    g.bRightTrigger = (std::max)(g.bRightTrigger, k.Gamepad.bRightTrigger);
    if (k.Gamepad.sThumbLX) g.sThumbLX = k.Gamepad.sThumbLX;
    if (k.Gamepad.sThumbLY) g.sThumbLY = k.Gamepad.sThumbLY;
    static bool logged = false;
    if (!logged) { logged = true; LOG("input: XInput controller 0 connected; keyboard merged into it\n"); }
    return true;
}

GUEST_EXPORT(XamInputGetCapabilities)
{
    uint32_t user = ARG(0), caps = ARG(2);
    static uint32_t seenUsers = 0;
    uint32_t bit = user < 31 ? 1u << user : 0x80000000u;
    if (!(seenUsers & bit))
    {
        seenUsers |= bit;
        LOG("XamInputGetCapabilities: first call for user %08X (flags %08X)\n", user, ARG(1));
    }
    XINPUT_STATE s;
    if (!GetPadRaw(user, s)) RETURN(ERROR_DEVICE_NOT_CONNECTED);
    memset(GuestPtr(caps), 0, 0x14);
    Store8(caps + 0, 1);          // XINPUT_DEVTYPE_GAMEPAD
    Store8(caps + 1, 1);          // XINPUT_DEVSUBTYPE_GAMEPAD
    Store16(caps + 4, 0xFFFF);    // all buttons
    Store8(caps + 6, 0xFF); Store8(caps + 7, 0xFF);
    Store16(caps + 8, 0xFFC0); Store16(caps + 10, 0xFFC0); Store16(caps + 12, 0xFFC0); Store16(caps + 14, 0xFFC0);
    Store16(caps + 16, 0xFFFF); Store16(caps + 18, 0xFFFF);
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamInputGetState)
{
    uint32_t user = ARG(0), state = ARG(2);
    static uint32_t seenUsers = 0;
    uint32_t bit = user < 31 ? 1u << user : 0x80000000u;
    if (!(seenUsers & bit))
    {
        seenUsers |= bit;
        LOG("XamInputGetState: first call for user %08X (flags %08X)\n", user, ARG(1));
    }
    XINPUT_STATE s;
    if (!GetPad(user, s)) RETURN(ERROR_DEVICE_NOT_CONNECTED);
    if (PadLog())   // BURNOUT_PAD_LOG=1: log each change of the state the title reads
    {
        static XINPUT_GAMEPAD last[4] = {};
        if (user < 4 && memcmp(&last[user], &s.Gamepad, sizeof(s.Gamepad)))
        {
            last[user] = s.Gamepad;
            LOG("pad %u: buttons %04X LT %u RT %u LX %d LY %d RX %d RY %d (from %08X)\n", user, s.Gamepad.wButtons,
                s.Gamepad.bLeftTrigger, s.Gamepad.bRightTrigger, s.Gamepad.sThumbLX, s.Gamepad.sThumbLY,
                s.Gamepad.sThumbRX, s.Gamepad.sThumbRY, uint32_t(ctx.lr));
        }
    }
    Store32(state + 0, s.dwPacketNumber);
    Store16(state + 4, s.Gamepad.wButtons);
    Store8(state + 6, s.Gamepad.bLeftTrigger);
    Store8(state + 7, s.Gamepad.bRightTrigger);
    Store16(state + 8, uint16_t(s.Gamepad.sThumbLX));
    Store16(state + 10, uint16_t(s.Gamepad.sThumbLY));
    Store16(state + 12, uint16_t(s.Gamepad.sThumbRX));
    Store16(state + 14, uint16_t(s.Gamepad.sThumbRY));
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamInputSetState)
{
    uint32_t user = ARG(0), vib = ARG(2);
    XINPUT_VIBRATION v{ Load16(vib), Load16(vib + 2) };
    if (user < 4) XInputSetState(user, &v);
    RETURN(ERROR_SUCCESS);
}

// Keystrokes (used by XUI menus): pad state changes turned into VK_PAD_* key events, with
// auto-repeat for held buttons and stick directions.
namespace
{
    struct KeystrokeSource
    {
        uint32_t held = 0;                       // bit per entry of kPadKeys
        std::chrono::steady_clock::time_point repeatAt[32];
    };
    KeystrokeSource g_keystrokes[4];
    std::mutex g_keystrokeLock;

    struct PadKey { uint16_t vk; uint16_t button; int axis; };   // axis: 0 none, else stick/trigger test
    const PadKey kPadKeys[] = {
        { 0x5800, XINPUT_GAMEPAD_A, 0 }, { 0x5801, XINPUT_GAMEPAD_B, 0 }, { 0x5802, XINPUT_GAMEPAD_X, 0 },
        { 0x5803, XINPUT_GAMEPAD_Y, 0 }, { 0x5804, XINPUT_GAMEPAD_RIGHT_SHOULDER, 0 },
        { 0x5805, XINPUT_GAMEPAD_LEFT_SHOULDER, 0 }, { 0x5806, 0, 1 }, { 0x5807, 0, 2 },
        { 0x5810, XINPUT_GAMEPAD_DPAD_UP, 0 }, { 0x5811, XINPUT_GAMEPAD_DPAD_DOWN, 0 },
        { 0x5812, XINPUT_GAMEPAD_DPAD_LEFT, 0 }, { 0x5813, XINPUT_GAMEPAD_DPAD_RIGHT, 0 },
        { 0x5814, XINPUT_GAMEPAD_START, 0 }, { 0x5815, XINPUT_GAMEPAD_BACK, 0 },
        { 0x5816, XINPUT_GAMEPAD_LEFT_THUMB, 0 }, { 0x5817, XINPUT_GAMEPAD_RIGHT_THUMB, 0 },
        { 0x5820, 0, 3 }, { 0x5821, 0, 4 }, { 0x5822, 0, 5 }, { 0x5823, 0, 6 },
    };

    bool KeyActive(const PadKey& k, const XINPUT_GAMEPAD& g)
    {
        switch (k.axis)
        {
        case 1: return g.bLeftTrigger > 30;
        case 2: return g.bRightTrigger > 30;
        case 3: return g.sThumbLY > 16384;
        case 4: return g.sThumbLY < -16384;
        case 5: return g.sThumbLX > 16384;
        case 6: return g.sThumbLX < -16384;
        default: return (g.wButtons & k.button) != 0;
        }
    }

    // Next key event for `user`, or false.
    bool NextKeystroke(uint32_t user, uint16_t& vk, uint16_t& flags)
    {
        XINPUT_STATE s;
        if (!GetPadKeys(user, s)) return false;
        auto now = std::chrono::steady_clock::now();
        auto& src = g_keystrokes[user];
        for (uint32_t i = 0; i < std::size(kPadKeys); i++)
        {
            bool active = KeyActive(kPadKeys[i], s.Gamepad), was = (src.held >> i) & 1;
            if (active == was)
            {
                if (active && now >= src.repeatAt[i])
                {
                    src.repeatAt[i] = now + std::chrono::milliseconds(110);
                    vk = kPadKeys[i].vk;
                    flags = 1 | 4;   // KEYDOWN | REPEAT
                    return true;
                }
                continue;
            }
            src.held ^= 1u << i;
            src.repeatAt[i] = now + std::chrono::milliseconds(450);
            vk = kPadKeys[i].vk;
            flags = active ? 1 : 2;  // KEYDOWN or KEYUP
            return true;
        }
        return false;
    }
}

GUEST_EXPORT(XamInputGetKeystrokeEx)
{
    // (DWORD* userIndex (in: user or XUSER_INDEX_ANY, out: user), flags, XINPUT_KEYSTROKE*)
    uint32_t pUser = ARG(0), out = ARG(2);
    uint32_t want = pUser ? Load32(pUser) : 0xFF;
    static bool logged = false;
    if (!logged) { logged = true; LOG("XamInputGetKeystrokeEx: first call (user %08X, flags %08X)\n", want, ARG(1)); }
    std::lock_guard lock(g_keystrokeLock);
    bool any = false;
    for (uint32_t user = 0; user < 4; user++)
    {
        if (want != 0xFF && want != user) continue;
        XINPUT_STATE s;
        if (!GetPadKeys(user, s)) continue;
        any = true;
        uint16_t vk, flags;
        if (!NextKeystroke(user, vk, flags)) continue;
        static uint32_t logged = 0;
        if (logged++ < 20 || PadLog())
            LOG("XamInputGetKeystrokeEx: user %u key %04X flags %X (args %08X %08X %08X)\n", user, vk, flags, ARG(0),
                ARG(1), ARG(2));
        Store16(out + 0, vk);
        Store16(out + 2, 0);
        Store16(out + 4, flags);
        Store8(out + 6, uint8_t(user));
        Store8(out + 7, 0);
        if (pUser) Store32(pUser, user);
        RETURN(ERROR_SUCCESS);
    }
    RETURN(any ? ERROR_EMPTY_ : ERROR_DEVICE_NOT_CONNECTED);
}

// ---------------------------------------------------------------------------
// Notifications
// ---------------------------------------------------------------------------
namespace
{
    struct Listener
    {
        uint64_t mask = 0;
        std::deque<std::pair<uint32_t, uint32_t>> queue;
    };
    std::mutex g_notifyLock;
    std::vector<std::shared_ptr<Listener>> g_listeners;

    void Broadcast(uint32_t id, uint32_t param)
    {
        std::lock_guard lock(g_notifyLock);
        for (auto& l : g_listeners) l->queue.emplace_back(id, param);
    }
}

void XamBroadcastNotification(uint32_t id, uint32_t param) { Broadcast(id, param); }

GUEST_EXPORT(XamNotifyCreateListener)
{
    auto l = std::make_shared<Listener>();
    l->mask = ARG64(0);
    // Initial state the game expects to observe.
    l->queue.emplace_back(0x0000000A, 1);     // XN_SYS_SIGNINCHANGED (user 0)
    l->queue.emplace_back(0x00000012, 0);     // XN_SYS_INPUTDEVICESCHANGED
    l->queue.emplace_back(0x0000000B, 0);     // XN_SYS_STORAGEDEVICESCHANGED
    {
        std::lock_guard lock(g_notifyLock);
        g_listeners.push_back(l);
    }
    auto obj = std::make_shared<Object>();
    obj->data = l;
    uint32_t ev;
    // Listener handles are waitable: signaled while notifications are queued.
    obj->kind = ObjectKind::Dispatcher;
    obj->guestObject = Memory::AllocKernel(0x10);
    InitDispatcher(obj->guestObject, kNotificationEvent, 1);
    (void)ev;
    RETURN(CreateHandle(obj));
}

GUEST_EXPORT(XNotifyGetNext)
{
    uint32_t h = ARG(0), matchId = ARG(1), pId = ARG(2), pParam = ARG(3);
    auto obj = GetKernelObject(h);
    if (!obj || !obj->data) RETURN(0);
    auto l = std::static_pointer_cast<Listener>(obj->data);
    std::lock_guard lock(g_notifyLock);
    for (auto it = l->queue.begin(); it != l->queue.end(); ++it)
    {
        if (matchId && it->first != matchId) continue;
        LOG("XNotifyGetNext: %08X (param %08X)\n", it->first, it->second);
        if (pId) Store32(pId, it->first);
        if (pParam) Store32(pParam, it->second);
        l->queue.erase(it);
        if (l->queue.empty()) Store32(obj->guestObject + 4, 0);
        RETURN(1);
    }
    RETURN(0);
}

// ---------------------------------------------------------------------------
// System UI (no UI is shown; results are what a user dismissing it would give)
// ---------------------------------------------------------------------------
GUEST_EXPORT(XamShowSigninUI)
{
    Broadcast(0x00000009, 1);   // XN_SYS_UI shown
    Broadcast(0x0000000A, 1);   // signed in
    Broadcast(0x00000009, 0);   // XN_SYS_UI hidden
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamShowMessageBoxUI)
{
    // (user, title, text, buttonCount, buttons, focus, flags, pResult, overlapped)
    std::string text = Utf16ToUtf8(ReadGuestWString(ARG(2)));
    LOG("XamShowMessageBoxUI: %s\n", text.c_str());
    if (ARG(7)) Store32(ARG(7), ARG(5));
    RETURN(Finish(ARG(8), ERROR_SUCCESS));
}

GUEST_EXPORT(XamShowMessageBoxUIEx)
{
    std::string text = Utf16ToUtf8(ReadGuestWString(ARG(2)));
    LOG("XamShowMessageBoxUIEx: %s\n", text.c_str());
    if (ARG(7)) Store32(ARG(7), ARG(5));
    RETURN(Finish(ARG(8), ERROR_SUCCESS));
}

GUEST_EXPORT(XamShowKeyboardUI) { RETURN(Finish(ARG(7), ERROR_CANCELLED_)); }
GUEST_EXPORT(XamShowGamerCardUIForXUID) { RETURN(ERROR_SUCCESS); }
// The achievement list is the overlay's (overlay.cpp); it opens over the game and the call
// returns at once, as the console's guide does.
GUEST_EXPORT(XamShowAchievementsUI)
{
    LOG("XamShowAchievementsUI(user %u)\n", ARG(0));
    Overlay::ShowAchievements();
    RETURN(ERROR_SUCCESS);
}
GUEST_EXPORT(XamShowMarketplaceUI) { RETURN(ERROR_SUCCESS); }

GUEST_EXPORT(XamShowDeviceSelectorUI)
{
    // (user, contentType, flags, totalRequested(u64 in r6), pDeviceId, overlapped)
    LOG("XamShowDeviceSelectorUI(user %u, type %08X, flags %X)\n", ARG(0), ARG(1), ARG(2));
    if (ARG(4)) Store32(ARG(4), 1);
    RETURN(Finish(ARG(5), ERROR_SUCCESS));
}

GUEST_EXPORT(XamWriteGamerTile) { RETURN(Finish(ARG(5), ERROR_SUCCESS)); }

// ---------------------------------------------------------------------------
// Messages / sessions
// ---------------------------------------------------------------------------
// XMsgStartIORequest(app, message, overlapped, buffer, size). App 0xFB is XGI; message
// 0x000B0008 is XUserWriteAchievements, whose buffer is {count, XUSER_ACHIEVEMENT* list}
// with entries {user index, achievement id}.
// XMP (app 0xFA, the system music player): the title's own soundtrack plays only while the title
// is the playback controller (the console reports the title in control unless the user started
// their own music). Buffers are {client, args...}; returns the message result.
static uint32_t XmpMessage(uint32_t msg, uint32_t buffer, uint32_t lr)
{
    static const uint32_t controller = getenv("BURNOUT_XMP_CONTROLLER") ? atoi(getenv("BURNOUT_XMP_CONTROLLER")) : 0;
    static std::atomic<uint32_t> logged{ 0 };
    if (msg != 0x0007001B || logged++ < 4)
        LOG("xmp: msg %08X buffer %08X [%08X %08X %08X %08X] lr=%08X\n", msg, buffer, buffer ? Load32(buffer) : 0,
            buffer ? Load32(buffer + 4) : 0, buffer ? Load32(buffer + 8) : 0, buffer ? Load32(buffer + 12) : 0, lr);
    if (!buffer) return ERROR_SUCCESS;
    switch (msg)
    {
    case 0x0007001B:   // XMPGetPlaybackController {client, controller*, locked*}
        if (uint32_t c = Load32(buffer + 4)) Store32(c, controller);
        if (uint32_t l = Load32(buffer + 8)) Store32(l, 0);
        break;
    case 0x00070008:   // XMPGetStatus {client, state*}: idle
        if (uint32_t st = Load32(buffer + 4)) Store32(st, 0);
        break;
    case 0x00070009:   // XMPGetVolume {client, volume*}
        if (uint32_t v = Load32(buffer + 4)) StoreF32(v, 1.0f);
        break;
    }
    return ERROR_SUCCESS;
}

// Requests to the system apps, through XMsgStartIORequest(Ex) and XMsgInProcessCall. Returns
// the Win32 result. Burnout CRASH! sends its achievements through the Ex form.
static uint32_t XMsgRequest(const char* via, uint32_t app, uint32_t msg, uint32_t buffer, uint32_t lr)
{
    if (app == 0xFA) return XmpMessage(msg, buffer, lr);
    if (app == 0xFB && msg == 0x000B0008)
    {
        if (!buffer) return ERROR_SUCCESS;
        uint32_t count = Load32(buffer), list = Load32(buffer + 4);
        for (uint32_t k = 0; k < count && k < 64 && list; k++)
            Achievements::Unlock(Load32(list + k * 8 + 4));
        return ERROR_SUCCESS;
    }
    if (app == 0xFC)
    {
        // XLiveBase: there is no Xbox Live connection. Fail instead of reporting success with
        // an unfilled reply (Burnout CRASH! read a garbage friend/presence list from msg
        // 0005000E's buffer).
        static std::atomic<uint32_t> logged{ 0 };
        if (logged++ < 20) LOG("%s(app %08X, msg %08X): no Xbox Live, failing\n", via, app, msg);
        return 1627;   // ERROR_FUNCTION_FAILED
    }
    LOG("%s(app %08X, msg %08X)\n", via, app, msg);
    return ERROR_SUCCESS;
}

GUEST_EXPORT(XMsgStartIORequestEx)
{
    RETURN(Finish(ARG(2), XMsgRequest("XMsgStartIORequestEx", ARG(0), ARG(1), ARG(3), uint32_t(ctx.lr))));
}
GUEST_EXPORT(XMsgStartIORequest)
{
    RETURN(Finish(ARG(2), XMsgRequest("XMsgStartIORequest", ARG(0), ARG(1), ARG(3), uint32_t(ctx.lr))));
}
GUEST_EXPORT(XMsgInProcessCall)
{
    RETURN(XMsgRequest("XMsgInProcessCall", ARG(0), ARG(1), ARG(2), uint32_t(ctx.lr)));
}
GUEST_EXPORT(XMsgCancelIORequest) { RETURN(ERROR_SUCCESS); }

GUEST_EXPORT(XamSessionCreateHandle)
{
    uint32_t h = CreateDispatcherHandle(kNotificationEvent, 0, 0x40);
    if (ARG(0)) Store32(ARG(0), h);
    RETURN(ERROR_SUCCESS);
}
GUEST_EXPORT(XamSessionRefObjByHandle)
{
    uint32_t o = ResolveWaitable(ARG(0));
    if (ARG(1)) Store32(ARG(1), o);
    RETURN(o ? ERROR_SUCCESS : STATUS_INVALID_HANDLE);
}

// ---------------------------------------------------------------------------
// Enumerators (achievements, stats, content)
// ---------------------------------------------------------------------------
namespace
{
    struct Enumerator
    {
        uint32_t itemSize = 0;
        std::vector<std::vector<uint8_t>> items;
        size_t next = 0;
        // When set, writes items itself: (buffer, size) -> number written.
        std::function<uint32_t(uint32_t, uint32_t)> write;
    };

    uint32_t NewEnumerator(std::shared_ptr<Enumerator> e)
    {
        auto obj = std::make_shared<Object>();
        obj->data = e;
        return CreateHandle(obj);
    }
}

// Achievements: XACHIEVEMENT_DETAILS (0x24): id, label, description, unachieved (string
// pointers), image id, gamerscore, FILETIME unlocked (high, low), flags (type and
// "show unachieved" from the table, 0x20000 = achieved). Strings follow the items.
GUEST_EXPORT(XamUserCreateAchievementEnumerator)
{
    // (titleId, user, xuid(u64 r5), flags, offset, count, pBufferSize, pHandle)
    // flags: which strings to return (1 label, 2 description, 4 unachieved text). Burnout
    // CRASH! enumerates into a fixed buffer inside its game object sized for the strings it
    // asks for; returning all three overran it.
    uint32_t flags = ARG(3), offset = ARG(4), count = ARG(5);
    auto list = std::make_shared<std::vector<Achievements::Entry>>(Achievements::List());
    if (offset < list->size()) list->erase(list->begin(), list->begin() + offset); else list->clear();
    if (list->size() > count) list->resize(count);
    uint32_t need = 0;
    auto wanted = [flags](const std::u16string& s, uint32_t bit) { return (flags & bit) ? uint32_t(s.size() + 1) * 2 : 0u; };
    for (auto& a : *list)
        need += 0x24 + wanted(a.label, 1) + wanted(a.description, 2) + wanted(a.unachieved, 4);
    auto e = std::make_shared<Enumerator>();
    e->itemSize = 0x24;
    e->write = [list, flags, done = false](uint32_t buffer, uint32_t size) mutable -> uint32_t
    {
        if (done || list->empty()) return 0;
        uint32_t n = (std::min)(uint32_t(list->size()), size / 0x24);   // never write entries past the buffer
        uint32_t strings = buffer + n * 0x24, end = buffer + size;
        auto put = [&](const std::u16string& s) -> uint32_t
        {
            uint32_t at = strings, bytes = uint32_t(s.size() + 1) * 2;
            if (at + bytes > end) return 0;
            for (size_t i = 0; i < s.size(); i++) Store16(at + uint32_t(i) * 2, s[i]);
            Store16(at + uint32_t(s.size()) * 2, 0);
            strings += bytes;
            return at;
        };
        for (uint32_t k = 0; k < n; k++)
        {
            auto& a = (*list)[k];
            uint32_t p = buffer + k * 0x24;
            Store32(p + 0x00, a.id);
            Store32(p + 0x04, (flags & 1) ? put(a.label) : 0);
            Store32(p + 0x08, (flags & 2) ? put(a.description) : 0);
            Store32(p + 0x0C, (flags & 4) ? put(a.unachieved) : 0);
            Store32(p + 0x10, a.imageId);
            Store32(p + 0x14, a.gamerscore);
            Store32(p + 0x18, uint32_t(a.filetime >> 32));
            Store32(p + 0x1C, uint32_t(a.filetime));
            Store32(p + 0x20, a.flags | (a.unlocked ? 0x20000u : 0));
        }
        done = true;
        return n;
    };
    LOG("XamUserCreateAchievementEnumerator(title %08X, flags %X, offset %u, count %u): %zu items, %u bytes\n", ARG(0),
        flags, offset, count, list->size(), need);
    if (ARG(6)) Store32(ARG(6), need);
    if (ARG(7)) Store32(ARG(7), NewEnumerator(e));
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamUserCreateStatsEnumerator)
{
    // (titleId, ?, ?, ?, count, ?, pBufferSize, pHandle) - empty enumerator
    auto e = std::make_shared<Enumerator>();
    if (ARG(6)) Store32(ARG(6), 0x100);
    if (ARG(7)) Store32(ARG(7), NewEnumerator(e));
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamEnumerate)
{
    uint32_t buffer = ARG(2), bufferSize = ARG(3), pReturned = ARG(4), ov = ARG(5);
    auto obj = GetKernelObject(ARG(0));
    if (!obj || !obj->data) RETURN(STATUS_INVALID_HANDLE);
    auto e = std::static_pointer_cast<Enumerator>(obj->data);
    uint32_t count = 0;
    if (e->write) count = e->write(buffer, bufferSize);
    else while (e->next < e->items.size() && (count + 1) * e->itemSize <= bufferSize)
    {
        auto& item = e->items[e->next++];
        memcpy(GuestPtr(buffer + count * e->itemSize), item.data(), item.size());
        count++;
    }
    uint32_t result = count ? ERROR_SUCCESS : ERROR_NO_MORE_FILES;
    LOG("XamEnumerate(handle %08X, buffer %08X, size %u) -> %u items (lr %08X)\n", ARG(0), buffer, bufferSize, count,
        uint32_t(ctx.lr));
    if (pReturned) Store32(pReturned, count);
    RETURN(Finish(ov, result, count));
}

// ---------------------------------------------------------------------------
// Content (saves). XCONTENT_DATA (0x134): DeviceID, ContentType,
// DisplayName wchar[128], FileName char[42]. Each package is a folder
// userdata/content/<type>/<FileName>, with the XCONTENT_DATA kept beside it.
// ---------------------------------------------------------------------------
namespace
{
    constexpr uint32_t kContentDataSize = 0x134;
    constexpr uint32_t kMarketplaceContent = 0x00000002;

    fs::path ContentDir(uint32_t contentData)
    {
        char type[16];
        snprintf(type, sizeof(type), "%08X", Load32(contentData + 4));
        std::string name = ReadGuestString(contentData + 0x108, 42);
        return Vfs::UserDir() / "content" / type / name;
    }
}

GUEST_EXPORT(XamContentCreateEx)
{
    std::string root = ReadGuestString(ARG(1));
    uint32_t data = ARG(2), flags = ARG(3), pDisposition = ARG(4), pLicense = ARG(5);
    uint32_t ov = ARG(8);
    if (Load32(data + 4) == kMarketplaceContent)
    {
        // Downloadable content: read-only, opened from its package (content_package.cpp).
        std::string name = ReadGuestString(data + 0x108, 42);
        const Dlc::Package* pkg = Dlc::Find(name);
        fs::path dir = pkg ? Dlc::Open(*pkg) : fs::path();
        LOG("content '%s:' -> DLC %s: %s\n", root.c_str(), name.c_str(), dir.empty() ? "not found" : dir.string().c_str());
        if (dir.empty()) RETURN(Finish(ov, ERROR_PATH_NOT_FOUND_));
        Vfs::Mount(root + ":", dir);
        if (pDisposition) Store32(pDisposition, 2);   // opened existing
        if (pLicense) Store32(pLicense, 0xFFFFFFFF);
        RETURN(Finish(ov, ERROR_SUCCESS));
    }
    fs::path dir = ContentDir(data);
    bool exists = fs::exists(dir);
    uint32_t mode = flags & 0xF;

    if ((mode == 3 /*OPEN_EXISTING*/ || mode == 5 /*TRUNCATE_EXISTING*/) && !exists)
        RETURN(Finish(ov, ERROR_PATH_NOT_FOUND_));
    if (mode == 1 /*CREATE_NEW*/ && exists)
        RETURN(Finish(ov, ERROR_ALREADY_EXISTS_));
    if ((mode == 2 /*CREATE_ALWAYS*/ || mode == 5) && exists)
        fs::remove_all(dir);

    fs::create_directories(dir);
    std::ofstream(dir.string() + ".xcontent", std::ios::binary).write((const char*)GuestPtr(data), kContentDataSize);
    Vfs::Mount(root + ":", dir);
    LOG("content '%s:' -> %s\n", root.c_str(), dir.string().c_str());
    if (pDisposition) Store32(pDisposition, exists && mode != 2 ? 2 : 1);
    if (pLicense) Store32(pLicense, 0xFFFFFFFF);
    RETURN(Finish(ov, ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentClose)
{
    Vfs::Unmount(ReadGuestString(ARG(0)) + ":");
    RETURN(Finish(ARG(1), ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentDelete)
{
    if (Load32(ARG(1) + 4) == kMarketplaceContent) RETURN(Finish(ARG(2), ERROR_SUCCESS));   // never touch DLC
    fs::path dir = ContentDir(ARG(1));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::remove(dir.string() + ".xcontent", ec);
    RETURN(Finish(ARG(2), ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentCreateEnumerator)
{
    // (user, deviceId, contentType, flags, itemCount, pBufferSize, pHandle)
    uint32_t contentType = ARG(2), itemCount = ARG(4);
    auto e = std::make_shared<Enumerator>();
    e->itemSize = kContentDataSize;
    char type[16];
    snprintf(type, sizeof(type), "%08X", contentType);
    std::error_code ec;
    if (contentType == kMarketplaceContent || contentType == 0)
        for (auto& p : Dlc::Packages())
        {
            std::vector<uint8_t> blob(kContentDataSize);
            auto put32 = [&](size_t at, uint32_t v) { for (int i = 0; i < 4; i++) blob[at + i] = uint8_t(v >> (24 - 8 * i)); };
            put32(0, 1);                         // hard drive
            put32(4, kMarketplaceContent);
            for (size_t i = 0; i < p.displayName.size() && i < 127; i++)
            {
                blob[8 + i * 2] = uint8_t(p.displayName[i] >> 8);
                blob[9 + i * 2] = uint8_t(p.displayName[i]);
            }
            memcpy(blob.data() + 0x108, p.fileName.data(), (std::min<size_t>)(p.fileName.size(), 42));
            e->items.push_back(std::move(blob));
        }
    LOG("XamContentCreateEnumerator(type %08X, device %08X): %zu items (from %08X)\n", contentType, ARG(1), e->items.size(), uint32_t(ctx.lr));
    for (auto& entry : fs::directory_iterator(Vfs::UserDir() / "content" / type, ec))
    {
        if (entry.path().extension() != ".xcontent") continue;
        std::vector<uint8_t> blob(kContentDataSize);
        std::ifstream(entry.path(), std::ios::binary).read((char*)blob.data(), kContentDataSize);
        e->items.push_back(std::move(blob));
    }
    if (ARG(5)) Store32(ARG(5), (std::max)(itemCount, 1u) * kContentDataSize);
    if (ARG(6)) Store32(ARG(6), NewEnumerator(e));
    RETURN(ERROR_SUCCESS);
}

GUEST_EXPORT(XamContentGetCreator)
{
    if (ARG(2)) Store32(ARG(2), 1);
    if (ARG(3)) Store64(ARG(3), kXuid);
    RETURN(Finish(ARG(4), ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentGetLicenseMask)
{
    if (ARG(0)) Store32(ARG(0), 0xFFFFFFFF);   // full game licensed
    RETURN(Finish(ARG(1), ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentSetThumbnail) { RETURN(Finish(ARG(4), ERROR_SUCCESS)); }
GUEST_EXPORT(XamContentGetDeviceState)
{
    if (static int n = 0; n++ < 20) TRACE("XamContentGetDeviceState(device %08X)\n", ARG(0));
    RETURN(Finish(ARG(1), ERROR_SUCCESS));
}

GUEST_EXPORT(XamContentGetDeviceData)
{
    // XDEVICE_DATA: DeviceID, DeviceType, ulDeviceBytes(u64), ulDeviceFreeBytes(u64), wszFriendlyName[27]
    uint32_t p = ARG(1);
    memset(GuestPtr(p), 0, 0x50);
    Store32(p + 0x00, ARG(0));
    Store32(p + 0x04, 1);                       // hard drive
    Store64(p + 0x08, 20ull << 30);
    Store64(p + 0x10, 10ull << 30);
    const char16_t* name = u"Hard Drive";
    for (int i = 0; name[i]; i++) Store16(p + 0x18 + i * 2, name[i]);
    RETURN(ERROR_SUCCESS);
}
