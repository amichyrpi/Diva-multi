#include "pause_guard.h"
#include "memory.h"
#include "main_menu.h"
#include "session.h"
#include "launch.h"
#include "../core/log.h"

#include <atomic>
#include <cstring>
#include <detours.h>
#include <intrin.h>
#include <mutex>
#include <windows.h>

namespace md::pause {

// The pause menu is its own task (TaskPauseManagerSwitch, static object). Its ctrl (0x14065BE90) is a state
// machine on +0x70: in state 0 (closed) it checks the pause button (input button 0xA0, Esc / Start) and opens
// the menu, which then asks pv_game::ctrl to stop the song. The guard answers "not pressed" to that one
// button check. See docs/re-notes.md.
namespace addr {
constexpr uintptr_t ButtonTapped = 0x1402AB260;      // bool (input*, int button), shared by the whole game
constexpr uintptr_t PauseButtonCheckRet = 0x14065BF8C; // return address of the menu's pause button check
constexpr uintptr_t SongSelectConfirmRet = 0x140669B42; // return address of song select's confirm check (button 10); the
                                                        // song starts about 0.8 s after a tap there (logs, 10 of 10)
constexpr uintptr_t CloseSettings = 0x1406FC130;
constexpr uintptr_t SettingsReturn = 0x1406F8C98;
constexpr uintptr_t PauseMenuState = 0x14CC0CA90 + 0x70; // int: 0 = menu closed
} // namespace addr

using ButtonFn = bool(__fastcall*)(void* input, int button);
static ButtonFn s_buttonOriginal = nullptr;

static std::atomic<bool (*)()> s_startGate{nullptr};
static std::atomic<bool> s_ballot{false};
static std::atomic<int> s_nomination{-1};
static bool s_settingsHook = false;
using CloseSettingsFn = void(__fastcall*)(unsigned char*, bool);
static CloseSettingsFn s_closeSettings = (CloseSettingsFn)addr::CloseSettings;

void SetBallotActive(bool active)
{
    s_ballot = active;
    if (!active) s_nomination = -1;
}

int TakeNomination() { return s_nomination.exchange(-1); }

// Both mouse and mapped controls reach the same native Start Settings
// animation. Convert Start into the panel's normal Back transition before
// song select tears down the list. Only the frame tick sends the vote.
static void __fastcall CloseSettingsHook(unsigned char* panel, bool start)
{
    if (start && s_ballot && (uintptr_t)_ReturnAddress() == addr::SettingsReturn
        && launch::InSongSelect() && panel[0x31] && panel[0x33]) {
        // Start Settings is embedded in PVsel at +0x78. Random keeps -2
        // in the parent and stores the resolved song in its list.
        int pv = -1;
        const uintptr_t selector = (uintptr_t)panel - 0x78;
        if (SafeRead(selector + 0x262A4, pv) && pv == -2)
            SafeRead(selector + 0x3380 + 0xA88, pv);
        panel[0x32] = 1;
        panel[0x33] = 0;
        s_nomination = pv;
        start = false;
    }
    s_closeSettings(panel, start);
}

static void InstallSettingsHook()
{
    // Verify the panel flags, call site, target and prologue together.
    static constexpr uint8_t flags[] = {0xC6,0x47,0x33,1,0xC6,0x47,0x31,1,0xB2,1,0x48,0x8B,0xCF,0xE8};
    static constexpr uint8_t entry[] = {0x40,0x53,0x48,0x83,0xEC,0x70,0x84,0xD2};
    uint8_t a[sizeof(flags)], b[sizeof(entry)];
    int32_t rel;
    if (!SafeRead(addr::SettingsReturn-4-sizeof(flags),a) || memcmp(a,flags,sizeof(a))
        || !SafeRead(addr::SettingsReturn-4,rel) || addr::SettingsReturn+rel != addr::CloseSettings
        || !SafeRead(addr::CloseSettings,b) || memcmp(b,entry,sizeof(b))) {
        Log("song vote: unrecognized Start Settings, leaving native code alone");
        return;
    }
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    LONG attach = DetourAttach((void**)&s_closeSettings,(void*)CloseSettingsHook);
    LONG commit = DetourTransactionCommit();
    s_settingsHook = attach == NO_ERROR && commit == NO_ERROR;
    Log("song vote: native Start Settings hook %s",s_settingsHook ? "installed" : "failed");
}
static std::atomic<bool> s_guard{false};
static std::atomic<bool> s_forced{false};
static std::mutex s_mutex;
static State s_state;
static uint32_t s_firstRequest = 0; // 0 = no pending first request

void SetGuardActive(bool active) { s_guard = active; }
void SetForced(bool forced)
{
    if (s_forced.exchange(forced) != forced)
        Log("pause guard: test mode %s", forced ? "on" : "off");
}
bool IsForced() { return s_forced; }
bool GuardActive() { return s_guard || s_forced; }

static bool MenuOpen()
{
    int32_t state = 0;
    return SafeRead(addr::PauseMenuState, state) && state != 0;
}

State GetState()
{
    std::lock_guard lock(s_mutex);
    State st = s_state;
    st.paused = MenuOpen();
    return st;
}

void Reset()
{
    std::lock_guard lock(s_mutex);
    s_state = State{};
    s_firstRequest = 0;
}

// Returns whether this press of the pause button may open the menu.
static bool AllowPause()
{
    std::lock_guard lock(s_mutex);
    uint32_t now = GetTickCount();
    uint32_t since = now - s_firstRequest;
    if (!s_firstRequest || since > ConfirmWindowMs) {
        s_firstRequest = now;
        s_state.hint = Hint::Blocked;
        s_state.hintTick = now;
        return false;
    }
    if (since < ConfirmAfterMs) {
        s_state.hint = Hint::TooSoon;
        return false;
    }
    s_firstRequest = 0;
    s_state.hint = Hint::None;
    return true;
}

// Focus loss (alt-tab), the Steam overlay and similar make the song's per-frame code call the pause manager's
// "request pause" (interface vtable slot 7, 0x14065C780, sets the menu's open flag at iface+0x4C9). During a
// round those requests are dropped: the slot is swapped in the vtable (data, no code patch).
constexpr uintptr_t InterfaceVtable = 0x140CC2548;
constexpr int RequestPauseSlot = 7;
constexpr uintptr_t RequestPause = 0x14065C780;
using RequestPauseFn = void(__fastcall*)(void* iface, bool flag);
static RequestPauseFn s_requestOriginal = nullptr;

static void __fastcall RequestPauseHook(void* iface, bool flag)
{
    if (s_guard || s_forced) {
        static DWORD s_lastLog = 0;
        if (GetTickCount() - s_lastLog > 2000) {
            s_lastLog = GetTickCount();
            Log("pause guard: system pause request (alt-tab, overlay...) ignored");
        }
        return;
    }
    s_requestOriginal(iface, flag);
}

void SetStartGate(bool (*gate)()) { s_startGate = gate; }

// The frontmost multiplayer screen still needs mapped pad input when the
// game underneath it is blocked.
bool RawTap(void* input, int button)
{
    return s_buttonOriginal && s_buttonOriginal(input, button);
}

static bool __fastcall ButtonHook(void* input, int button)
{
    bool pressed = s_buttonOriginal(input, button);
    if (pressed && (button == 9 || button == 10 || button == 145)) {
        if (menu::Modal() && (g_session.inResult || launch::InSongSelect())) return false;
        if (s_ballot) {
            // Back may close Start Settings. It must not leave the browser.
            if (button == 9) return (uintptr_t)_ReturnAddress() == 0x1406F8472;
            return s_settingsHook;
        }
    }
    // Song select's confirm: the room's rules may say no (only that one caller, never the other menus' confirm).
    if (pressed && button == 10 && (uintptr_t)_ReturnAddress() == addr::SongSelectConfirmRet) {
        if (bool (*gate)() = s_startGate.load(); gate && !gate())
            return false;
    }
    if (!pressed || (uintptr_t)_ReturnAddress() != addr::PauseButtonCheckRet || !(s_guard || s_forced))
        return pressed;
    bool allow = AllowPause();
    Log("pause guard: pause pressed (guard %d, test %d) -> %s", (int)s_guard.load(), (int)s_forced.load(),
        allow ? "allowed" : "blocked");
    return allow;
}

void Install()
{
    // lea r8, [rip - 0x2E7]; jmp ...
    static const uint8_t expected[] = { 0x4C, 0x8D, 0x05, 0x19, 0xFD, 0xFF, 0xFF, 0xE9 };
    // call ButtonTapped right before the return address
    static const uint8_t expectedCall = 0xE8;
    uint8_t head[sizeof(expected)] = {};
    uint8_t call = 0;
    int32_t rel = 0;
    bool ok = SafeRead(addr::ButtonTapped, head) && SafeRead(addr::PauseButtonCheckRet - 5, call) &&
              SafeRead(addr::PauseButtonCheckRet - 4, rel) && call == expectedCall &&
              addr::PauseButtonCheckRet + rel == addr::ButtonTapped && memcmp(head, expected, sizeof(head)) == 0;
    if (!ok) {
        Log("pause guard: game code differs from v1.03, not installed");
        return;
    }
    s_buttonOriginal = (ButtonFn)addr::ButtonTapped;
    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    LONG attach = DetourAttach((void**)&s_buttonOriginal, (void*)ButtonHook);
    LONG commit = DetourTransactionCommit();
    if (attach != NO_ERROR || commit != NO_ERROR) {
        Log("pause guard: hook FAILED (attach=%ld commit=%ld)", attach, commit);
        return;
    }
    Log("pause guard: installed");
    InstallSettingsHook();


    void** slot = (void**)(InterfaceVtable + RequestPauseSlot * sizeof(void*));
    uintptr_t current = 0;
    DWORD old;
    if (SafeRead((uintptr_t)slot, current) && current == RequestPause
        && VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
        s_requestOriginal = (RequestPauseFn)current;
        *slot = (void*)RequestPauseHook;
        VirtualProtect(slot, sizeof(void*), old, &old);
        Log("pause guard: system pause requests guarded");
    } else {
        Log("pause guard: request-pause slot is %llX, not guarded", (unsigned long long)current);
    }
}

} // namespace md::pause
