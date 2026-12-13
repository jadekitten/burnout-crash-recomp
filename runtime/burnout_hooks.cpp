// Burnout CRASH! performance hooks: overrides of recompiled D3D functions (XenonRecomp emits
// each guest function as a weak symbol) where console timing assumptions cost time on a PC.
#include "guest.h"
#include <windows.h>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstring>

void GpuKicked();   // video.cpp

// D3D's wait for the GPU (sub_8220AC00 polls the read pointer through sub_82203CB0, which on the
// console pauses with db16cyc, a no-op here). Without a pause the main thread spun at full speed
// and competed with the GPU command processor it was waiting for; yield the core each pass.
extern "C" PPC_FUNC(__imp__sub_82203CB0);
PPC_FUNC(sub_82203CB0)
{
    SwitchToThread();
    __imp__sub_82203CB0(ctx, base);
}

// D3D's kick (hands the commands written so far to the GPU through the write pointer): wake
// the command processor right away. It used to notice new commands only on its next poll,
// after a sleep of up to a timer tick, which pushed busy frames past the vblank they aimed at.
extern "C" PPC_FUNC(__imp__sub_8220BF38);
PPC_FUNC(sub_8220BF38)
{
    __imp__sub_8220BF38(ctx, base);
    GpuKicked();
}

// CSPS3Interface.EarnAchievement(id): marks the achievement for the game's next achievement write
// (XUserWriteAchievements, which the runtime records and announces).
extern "C" PPC_FUNC(__imp__sub_8219EC78);
PPC_FUNC(sub_8219EC78)
{
    LOG("achievements: the game earned #%u\n", ctx.r4.u32);
    __imp__sub_8219EC78(ctx, base);
}

// CSPS3Interface.IsOnlineAllowed (bound to the game's C# by name; the console build answers 1).
// The port has no Xbox Live or EA servers, so online is not allowed: the game skips its EA
// account sign-in and "Connecting to Autolog servers" at start-up, and the connection error
// that followed it.
extern "C" PPC_FUNC(__imp__sub_8219F188);
PPC_FUNC(sub_8219F188)
{
    ctx.r3.u64 = 0;
}

// The EA "ONLINE ACCOUNT" screen's start: the game checks the Xbox Live sign-in and IsOnlineAllowed
// here, then shows "you must be signed in to Xbox LIVE and the EA servers... sign in now?" or
// connects to Autolog.
// There are no such servers for the port, so go straight to what answering NO does: sub_8A7AA95C,
// which closes the screen (the menu object is r3 in both).
extern "C" PPC_FUNC(__imp__sub_8A7AA36C);
extern "C" PPC_FUNC(__imp__sub_8A7AA95C);
PPC_FUNC(sub_8A7AA36C)
{
    static bool logged = false;
    if (!logged) { logged = true; LOG("online: skipping the EA online account sign-in\n"); }
    // BURNOUT_EARN_TEST=<id>: earn that achievement here, once (a test of the unlock path).
    static bool tested = false;
    if (!tested)
    {
        tested = true;
        if (const char* v = getenv("BURNOUT_EARN_TEST"))
        {
            PPCContext c = ctx;
            c.r4.u64 = uint32_t(atoi(v));
            sub_8219EC78(c, base);
        }
    }
    __imp__sub_8A7AA95C(ctx, base);
}

// Main menu entries: sub_8A8351B4(menu, group, text id, icon, tooltip id) adds one. The online
// ones (Autolog Recommends 448, Autolog Challenges 442, Leaderboards 446) need EA's servers,
// which are gone, so they are left out. The rest: Play 447, Achievements 441 (when the
// platform has them), Help & Options 445, Exit Game 444.
extern "C" PPC_FUNC(__imp__sub_8A8351B4);
PPC_FUNC(sub_8A8351B4)
{
    uint32_t text = ctx.r5.u32;
    bool online = text == 448 || text == 442 || text == 446;
    if (online) return;
    __imp__sub_8A8351B4(ctx, base);
}

// Moves a CGt2dFrame far off screen with its set_Position (sub_8A8B1F3C), using guest stack
// below the given context's for the position.
extern "C" PPC_FUNC(__imp__sub_8A8B1F3C);
static void MoveOffScreen(PPCContext& ctx, uint8_t* base, uint32_t frame)
{
    if (!frame) return;
    PPCContext c = ctx;
    c.r1.u32 = ctx.r1.u32 - 256;
    uint32_t pos = c.r1.u32 + 128;
    float off = -10000.0f;
    uint32_t bits;
    memcpy(&bits, &off, 4);
    PPC_STORE_U32(pos, bits);
    PPC_STORE_U32(pos + 4, bits);
    c.r3.u64 = frame;
    c.r4.u64 = pos;
    __imp__sub_8A8B1F3C(c, base);
}

// The main menu's "Connect To Autolog" (Y) button prompt, at menu+84 once sub_8A84C8CC has
// built the menu.
extern "C" PPC_FUNC(__imp__sub_8A84C8CC);
PPC_FUNC(sub_8A84C8CC)
{
    uint32_t menu = ctx.r3.u32;
    PPCContext saved = ctx;
    __imp__sub_8A84C8CC(ctx, base);
    MoveOffScreen(saved, base, PPC_LOAD_U32(menu + 84));
    static bool logged = false;
    if (!logged) { logged = true; LOG("main menu: Autolog entries and prompt left out\n"); }
}

// UI node lookups by name: sub_8A204FEC(container, names) finds a child, sub_8A5037DC(layout,
// names, type) a typed node; names is a string[] (path parts). BURNOUT_UI_LOG=1 logs them.
// Guest .NET objects: the type pointer is 8 bytes and the length 4 bytes before the data.
// A guest object pointer worth looking at: in guest memory, with room for its type word at p-8.
static bool GuestReadable(uint32_t p) { return (p >= 0x40000008 && p < 0x50000000) || (p >= 0x8A000008 && p < 0x8B000000); }
static constexpr uint32_t kStringType = 0x8ABB05D0, kStringArrayType = 0x8ABB0430;

static std::string GuestString(uint8_t* base, uint32_t p)
{
    std::string s;
    if (!GuestReadable(p) || PPC_LOAD_U32(p - 8) != kStringType) return "?";
    uint32_t n = PPC_LOAD_U32(p - 4) & 0x7FFFFFFF;
    for (uint32_t i = 0; i < n && i < 200; i++)
    {
        uint16_t c = uint16_t(base[p + i * 2] << 8 | base[p + i * 2 + 1]);
        s += c < 128 ? char(c) : '?';
    }
    return s;
}

// A string[] (path parts joined with '/') or a single string.
static std::string GuestNames(uint8_t* base, uint32_t arr)
{
    if (!GuestReadable(arr)) return "?";
    if (PPC_LOAD_U32(arr - 8) == kStringType) return GuestString(base, arr);
    if (PPC_LOAD_U32(arr - 8) != kStringArrayType) return "?";
    std::string s;
    uint32_t n = PPC_LOAD_U32(arr - 4) & 0x7FFFFFFF;
    for (uint32_t i = 0; i < n && i < 8; i++)
        s += (i ? "/" : "") + GuestString(base, PPC_LOAD_U32(arr + i * 4));
    return s;
}

static bool UiLog() { static bool on = getenv("BURNOUT_UI_LOG") != nullptr; return on; }

// UI parts for EA's online services, which are gone: hidden whenever the game looks them up.
// BURNOUT_UI_HIDE="name;name" replaces the list (for finding parts).
static bool HiddenUiPart(const std::string& name, uint32_t caller)
{
    static const std::vector<std::string> list = [] {
        // The main menu's Autolog alert badge and the two "0" counters with their neon rings.
        std::string e = "UI\\V2\\MAINMENU\\MAIN_MENU_AUTOLOG_ALERT;UI\\V2\\MAINMENU\\AUTO_LOG_BACKING_ON;"
                        "{NEON_RING_2_ON}1;{NEON_RING_2_ON}2;"
                        // The box of the event screen's Autolog status banner ("Use Autolog
                        // Recommends to make new Friends..."); the frame is shared, so only here.
                        "{Frame02_Text}@8A27FD78;"
                        // The same banner on the vehicle select screen.
                        "UI\\V2\\VEHICLESELECT\\ScaffoldRecommends";
        if (const char* env = getenv("BURNOUT_UI_HIDE")) e = env;
        std::vector<std::string> v;
        for (size_t a = 0; a < e.size();)
        {
            size_t b = e.find(';', a);
            if (b == std::string::npos) b = e.size();
            if (b > a) v.push_back(e.substr(a, b - a));
            a = b + 1;
        }
        return v;
    }();
    // An entry "name@XXXXXXXX" only matches lookups returning to that guest address.
    char at[16];
    snprintf(at, sizeof(at), "@%08X", caller);
    for (auto& n : list)
        if (n == name || n == name + at) return true;
    return false;
}

// Scale 0 (+16, +20) and far off screen (+8, +12 local position, and set_Position when the
// frame has its transform).
static void HideFrame(PPCContext& ctx, uint8_t* base, uint32_t frame)
{
    if (!GuestReadable(frame)) return;
    PPC_STORE_U32(frame + 16, 0);
    PPC_STORE_U32(frame + 20, 0);
    if (GuestReadable(PPC_LOAD_U32(frame))) MoveOffScreen(ctx, base, frame);
}

// Animated screens set their frames' transforms again each frame, so hidden frames are hidden
// again each frame (from the draw hooks below). Each is kept with its type and dropped when that
// no longer matches (the frame was freed).
struct KeptObject { uint32_t object, type; };
static std::vector<KeptObject> g_keptHidden;      // hidden layout nodes
static std::vector<KeptObject> g_hiddenChildren;  // widgets attached to them, never drawn
static uint32_t g_frameNumber = 0;                // counted by the screen manager hook

static bool StillThere(uint8_t* base, const KeptObject& k)
{
    return GuestReadable(k.object) && PPC_LOAD_U32(k.object - 8) == k.type;
}

static void KeepHidden(uint8_t* base, uint32_t frame)
{
    if (!GuestReadable(frame)) return;
    for (auto& k : g_keptHidden)
        if (k.object == frame) return;
    if (g_keptHidden.size() >= 32) g_keptHidden.erase(g_keptHidden.begin());
    g_keptHidden.push_back({ frame, PPC_LOAD_U32(frame - 8) });
}

static void ReapplyHidden(PPCContext& ctx, uint8_t* base)
{
    static uint32_t done = ~0u;
    if (done == g_frameNumber) return;
    done = g_frameNumber;
    for (size_t i = 0; i < g_keptHidden.size();)
    {
        if (!StillThere(base, g_keptHidden[i])) { g_keptHidden.erase(g_keptHidden.begin() + i); continue; }
        HideFrame(ctx, base, g_keptHidden[i].object);
        i++;
    }
    for (size_t i = 0; i < g_hiddenChildren.size();)
        if (!StillThere(base, g_hiddenChildren[i])) g_hiddenChildren.erase(g_hiddenChildren.begin() + i);
        else i++;
}

static bool IsHiddenChild(uint8_t* base, uint32_t o)
{
    for (auto& h : g_hiddenChildren)
        if (o == h.object && PPC_LOAD_U32(o - 8) == h.type) return true;
    return false;
}

// sub_8A204D40(list, child) attaches a widget to a node's child list (+60). Widgets attached to
// a hidden node, such as the scrolling Autolog text and the "A" badge in the event screen's
// banner, are recorded and not drawn.
extern "C" PPC_FUNC(__imp__sub_8A204D40);
PPC_FUNC(sub_8A204D40)
{
    uint32_t list = ctx.r3.u32, child = ctx.r4.u32;
    if (GuestReadable(child) && !IsHiddenChild(base, child))
        for (auto& k : g_keptHidden)
            if (StillThere(base, k) && PPC_LOAD_U32(k.object + 60) == list)
            {
                if (g_hiddenChildren.size() >= 64) g_hiddenChildren.erase(g_hiddenChildren.begin());
                g_hiddenChildren.push_back({ child, PPC_LOAD_U32(child - 8) });
                break;
            }
    __imp__sub_8A204D40(ctx, base);
}

// Draw hooks: the shared frame Render, text and image Render, and the TickerText and
// AlertSymbol per-frame update (interface hash 87313A94), which draws them.
#define BURNOUT_SKIP_HIDDEN(fn)                                   \
    extern "C" PPC_FUNC(__imp__##fn);                              \
    PPC_FUNC(fn)                                                   \
    {                                                              \
        ReapplyHidden(ctx, base);                                  \
        if (IsHiddenChild(base, ctx.r3.u32)) return;               \
        __imp__##fn(ctx, base);                                    \
    }
BURNOUT_SKIP_HIDDEN(sub_8A9037E8)
BURNOUT_SKIP_HIDDEN(sub_8A904CBC)
BURNOUT_SKIP_HIDDEN(sub_8A903A10)
BURNOUT_SKIP_HIDDEN(sub_8A8E2CD0)

// AlertSymbol (type 8ABCB9C0) is the orange Autolog "A" badge (UI\V2\_COMMON\Alert_small), e.g.
// on the CrashWall result message box. sub_8A8BC248 is the OnAddToTree (hash 87313A94) it shares
// with five other UI types: only an AlertSymbol is kept out of the tree, so it never draws.
extern "C" PPC_FUNC(__imp__sub_8A8BC248);
PPC_FUNC(sub_8A8BC248)
{
    constexpr uint32_t kAlertSymbolType = 0x8ABCB9C0;
    uint32_t obj = ctx.r3.u32;
    if (GuestReadable(obj) && PPC_LOAD_U32(obj - 8) == kAlertSymbolType)
    {
        static bool logged = false;
        if (!logged) { logged = true; LOG("AlertSymbol: Autolog badge hidden\n"); }
        return;
    }
    ReapplyHidden(ctx, base);
    if (IsHiddenChild(base, obj)) return;
    __imp__sub_8A8BC248(ctx, base);
}

// EventIntro and EventVehicleSelect (their per-frame methods sub_8A8D4C64 and sub_8A8D40D4,
// r3 = screen) scroll Autolog status text in a TickerText ("Use Autolog Recommends to make new
// Friends...", "None of your Friends have used this car..."): every TickerText they hold is hidden.
static void HideScreenTickers(uint8_t* base, uint32_t screen)
{
    constexpr uint32_t kTickerTextType = 0x8ABC8A50;
    for (uint32_t off = 0; off < 256; off += 4)
    {
        uint32_t o = PPC_LOAD_U32(screen + off);
        if (!GuestReadable(o) || PPC_LOAD_U32(o - 8) != kTickerTextType || IsHiddenChild(base, o)) continue;
        if (g_hiddenChildren.size() >= 64) g_hiddenChildren.erase(g_hiddenChildren.begin());
        g_hiddenChildren.push_back({ o, kTickerTextType });
    }
}

#define BURNOUT_HIDE_TICKERS(fn)                                  \
    extern "C" PPC_FUNC(__imp__##fn);                              \
    PPC_FUNC(fn)                                                   \
    {                                                              \
        if (GuestReadable(ctx.r3.u32)) HideScreenTickers(base, ctx.r3.u32); \
        __imp__##fn(ctx, base);                                    \
    }
BURNOUT_HIDE_TICKERS(sub_8A8D4C64)
BURNOUT_HIDE_TICKERS(sub_8A8D40D4)

extern "C" PPC_FUNC(__imp__sub_8A204FEC);
PPC_FUNC(sub_8A204FEC)
{
    uint32_t names = ctx.r4.u32, lr = uint32_t(ctx.lr);
    PPCContext saved = ctx;
    __imp__sub_8A204FEC(ctx, base);
    std::string name = GuestNames(base, names);
    if (UiLog()) LOG("ui: find '%s' -> %08X (lr %08X)\n", name.c_str(), ctx.r3.u32, lr);
    if (HiddenUiPart(name, lr))
    {
        HideFrame(saved, base, ctx.r3.u32);
        KeepHidden(base, ctx.r3.u32);
    }
}

extern "C" PPC_FUNC(__imp__sub_8A5037DC);
PPC_FUNC(sub_8A5037DC)
{
    uint32_t names = ctx.r4.u32, lr = uint32_t(ctx.lr);
    __imp__sub_8A5037DC(ctx, base);
    if (UiLog()) LOG("ui: node '%s' -> %08X (lr %08X)\n", GuestNames(base, names).c_str(), ctx.r3.u32, lr);
}

// Screen manager (sub_8A4F1010, run each frame): +8 is the current screen id, +16 the current
// screen once it is up. Y on the main menu (7) opens the Autolog connect screen, which only shows
// "Connecting to Autolog servers" now that EA's servers are gone, so the game doesn't see Y there.
void InputBlockButtons(uint16_t buttons);
extern "C" PPC_FUNC(__imp__sub_8A4F1010);
PPC_FUNC(sub_8A4F1010)
{
    constexpr uint32_t kMainMenu = 7;
    constexpr uint16_t kButtonY = 0x8000;
    uint32_t m = ctx.r3.u32;
    g_frameNumber++;
    bool mainMenu = PPC_LOAD_U32(m + 8) == kMainMenu && PPC_LOAD_U32(m + 4) == kMainMenu;
    InputBlockButtons(mainMenu ? kButtonY : 0);
    __imp__sub_8A4F1010(ctx, base);
}
