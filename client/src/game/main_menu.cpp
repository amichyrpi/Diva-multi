#include "main_menu.h"
#include "memory.h"
#include "session.h"
#include "launch.h"
#include "songs.h"
#include "../ui/game_sprites.h"
#include "pause_guard.h"
#include "steam.h"
#include "../core/log.h"
#include <detours.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace md::menu {
namespace {
// v1.03 MainMenu@main_menu_switch. Keep the six game-owned strings and the
// selector's item count intact. Only the transient presentation has a seventh item.
constexpr uintptr_t Vtable = 0x140CC6F88, Controller = 0x1406BE770;
constexpr uintptr_t Refresh = 0x1406BF1A0, Select = 0x1406699E0;
constexpr uintptr_t RowIndex = 0x14066AB90, FreeLayer = 0x1402CA330;
constexpr uintptr_t Input = 0x1402AC970;
constexpr int Selector = 0x70, Layers = 0x2E0, NormalNames = 0x160;
using CtrlFn = bool(*)(void*);
using RefreshFn = void(*)(void*, int);
using SelectFn = bool(*)(void*, bool);
CtrlFn ctrl = (CtrlFn)Controller;
RefreshFn refresh = (RefreshFn)Refresh;
SelectFn selectRow = (SelectFn)Select;

bool installed, extra, openRequested, modal, returnRequested;
bool enabled = false, redraw = false, backdrop = false, frozen = false;
void* current;
Row row;
constexpr int Interactive = 2, Departing = 10, ExitDialog = 11;
// v1.03 reads this value in the menu's fade completion check.
constexpr uintptr_t FadeCheck = 0x14043DDC0, ScreenFade = 0x1416EBC04;
bool fadeReadable;
float departureOpacity = 1;
int LivePhase();

template<class T> T& field(void* obj, int offset)
{
    return *reinterpret_cast<T*>(static_cast<unsigned char*>(obj) + offset);
}

// The menu owns these AET instances for the lifetime of the selector. Resolve
// handles in the game's registry, never retain an instance across a refresh.
constexpr uintptr_t FindAet = 0x1402912A0, DrawAet = 0x14028E970;
constexpr uintptr_t DrawVideo = 0x14028F1E0, DrawHelp = 0x1406C14B0;
auto findAet = (void*(*)(void*, unsigned))FindAet;
auto drawAet = (void(*)(void*))DrawAet;
auto drawVideo = (void(*)(void*, const float*, void*, float, float))DrawVideo;
auto drawHelp = (void(*)(void*, unsigned char))DrawHelp;
// v1.03 native footer rendering. Never intercept the shared localization
// lookup. Some callers keep live data in R8 across that private game call.
constexpr uintptr_t FindLayout = 0x1402CA780, InitPrint = 0x1402C53D0;
constexpr uintptr_t InitFont = 0x1402C4E10, PrintText = 0x1402C56A0;
auto findLayout = (void*(*)(void*, const char*))FindLayout;
auto initPrint = (void*(*)(void*))InitPrint;
auto initFont = (void*(*)(void*, int, bool))InitFont;
auto printText = (void(*)(void*, unsigned, const char*, ...))PrintText;
bool helpReady;
float helpScroll = -1;
unsigned rowId;
void* rowAet;
void* menuFooter;
void* scene;
int choice = -1;
ConnectionPage connection = ConnectionPage::None;
bool HasFooter() { return choice >= 0 || connection != ConnectionPage::None; }
ULONGLONG entered;
Row modes[2];

// Multiplayer has no stock destination ID. Keep the parent task suspended
// and run a separate page lifecycle on its controller thread.
enum class Page { Closed, Opening, Loading, Ready };
Page page = Page::Closed;
ULONGLONG loadingSince;
constexpr ULONGLONG LoadingMs = 900;

// v1.03 WAIT_SCREEN uses just these two handles in its display helpers.
// Own separate instances so a real scene change never loses its loader.
struct WaitScreen {
    unsigned char reserved[0x7C];
    unsigned background, caption;
} loader{};
constexpr uintptr_t StartBg = 0x140654280, StopBg = 0x1406544A0;
constexpr uintptr_t StartCaption = 0x1406544C0, StopCaption = 0x1406545C0;
using LoaderFn = void(*)(WaitScreen*);
auto startBg = (LoaderFn)StartBg, stopBg = (LoaderFn)StopBg;
auto startCaption = (LoaderFn)StartCaption, stopCaption = (LoaderFn)StopCaption;
bool loaderReady, hiddenPrompts, keysReady;
ui::sprites::BackLegend backLegend;
constexpr uintptr_t DrawPCKeys = 0x14060A1B0;
auto drawPCKeys = (void(*)(void*))DrawPCKeys;

void StopLoading()
{
    if (loader.caption) stopCaption(&loader);
    if (loader.background) stopBg(&loader);
    loader = {};
}

// Use the same common AET set and argument lifecycle as WAIT_SCREEN. These
// are our own actors. Never resize another task's dialog or release its ID.
constexpr uintptr_t InitArgs = 0x14028D560, CreateAet = 0x1402CA220;
constexpr uintptr_t DestroyArgs = 0x1401A9100, ShowAet = 0x1402CA3A0;
auto initArgs = (void*(*)(void*, unsigned, const char*, int, unsigned))InitArgs;
auto createAet = (unsigned(*)(void*, unsigned))CreateAet;
auto destroyArgs = (void(*)(void*))DestroyArgs;
auto showAet = (void(*)(unsigned))ShowAet;
auto freeLayer = (void(*)(unsigned*))FreeLayer;
bool windowsReady;
bool Named(void* aet, const char* expected);

struct CommonLayer {
    const char* name;
    unsigned id = 0;
    void* actor = nullptr;

    bool Valid() const {
        return id && actor && findAet(nullptr, id) == actor && Named(actor, name);
    }
    bool Open(int priority = 10, int playback = 2) {
        alignas(16) unsigned char args[0x160]{};
        initArgs(args, 0x521, name, priority, playback);
        id = createAet(args, 0);
        destroyArgs(args);
        actor = id ? findAet(nullptr, id) : nullptr;
        if (!Valid()) {
            if (id) freeLayer(&id);
            actor = nullptr;
            return false;
        }
        showAet(id);
        return true;
    }
    void Close() {
        if (Valid()) freeLayer(&id);
        id = 0;
        actor = nullptr;
    }
};
CommonLayer joinWindow{"cmn_win_g"}, hostWindow{"cmn_win_y"}, actionButton{"cmn_menu_yes"};
// An AET composition has a count and an array of 0x50-byte layers.
// Resolve once per private actor, while its common scene is resident.
template<size_t N>
uintptr_t FindSceneLayer(uintptr_t comp, const char (&name)[N], unsigned char type)
{
    unsigned count = 0;
    uintptr_t layers = 0;
    if (!comp || !SafeRead(comp, count) || count > 4096 ||
        !SafeRead(comp + 8, layers) || !layers) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const auto layer = layers + i * 0x50;
        uintptr_t text = 0;
        unsigned char kind = 0;
        char actual[N]{};
        if (SafeRead(layer + 0x1B, kind) && kind == type && SafeRead(layer, text) &&
            text && SafeRead(text, actual) && !memcmp(actual, name, N)) return layer;
    }
    return 0;
}

void* FindLobbyPicture(uintptr_t actor)
{
    uintptr_t common = 0, pictures = 0, video = 0, source = 0;
    if (!actor || !SafeRead(actor + 0x10, common)) return nullptr;
    auto group = FindSceneLayer(common, "loading_bg", 3);
    if (!group || !SafeRead(group + 0x20, pictures)) return nullptr;
    auto pic = FindSceneLayer(pictures, "nswgam_cmn_loading_bg_01.pic", 1);
    unsigned short size[2]{};
    unsigned frames = 0;
    if (!pic || !SafeRead(pic + 0x20, video) || !video ||
        !SafeRead(video + 4, size) || size[0] != 1920 || size[1] != 1080 ||
        !SafeRead(video + 12, frames) || frames != 1 ||
        !SafeRead(video + 16, source) || !source) return nullptr;
    return reinterpret_cast<void*>(pic);
}

void* lobbyPicture;
bool lobbyBackdropDrawn;
ConnectionActions requestedActions, drawnActions;
float windowOpacity;
ULONGLONG windowSince;

void CloseWindows()
{
    lobbyPicture = nullptr;
    lobbyBackdropDrawn = false;
    actionButton.Close();
    requestedActions = drawnActions = {};
    joinWindow.Close();
    hostWindow.Close();
    windowOpacity = 0;
}

void TickWindows(ULONGLONG now)
{
    if (!scene || connection == ConnectionPage::None || !windowsReady) {
        CloseWindows();
        return;
    }
    // Background effects are priority 5. The native help, footer back
    // and title are 7, 11 and 15. Keep the lobby art beneath all three.
    if (IsLobby(connection)) {
        if (joinWindow.id || hostWindow.id) CloseWindows();
        windowOpacity = 1;
        if (!actionButton.id) {
            // Lobby buttons only sample animation. Their private actor can
            // submit the image directly, without a second loading task.
            if (actionButton.Open(6, 3)) {
                lobbyPicture = FindLobbyPicture((uintptr_t)actionButton.actor);
                if (!lobbyPicture) Log("menu: lobby background picture missing from the common scene");
            } else windowsReady = false;
        }
        return;
    }
    const bool single = connection == ConnectionPage::Address;
    const bool wasSingle = !joinWindow.id;
    if ((!hostWindow.id && actionButton.id) || (hostWindow.id && single != wasSingle)) CloseWindows();
    if (!hostWindow.id) {
        windowSince = now;
        // Windows play the game's entrance followed by its idle loop.
        if (hostWindow.Open() && (single || joinWindow.Open())) {
            // The common button has a separate, looping cursor animation.
            actionButton.Open(11, 3);
            return;
        }
    } else if (hostWindow.Valid() && (single || joinWindow.Valid())) {
        // A replacement common set can be missing the visible window art.
        if (windowOpacity > 0 || now - windowSince < 500) return;
    }
    CloseWindows();
    windowsReady = false;
    Log("menu: common windows unavailable, using standalone cards");
}

void TickPage()
{
    const auto now = GetTickCount64();
    if (page == Page::Opening && modal) {
        page = Page::Ready;
        if (HasFooter() && scene) songs::BeginMenuMusic();
        if (HasFooter() && scene && loaderReady) {
            startBg(&loader);
            startCaption(&loader);
            if (loader.background && loader.caption) {
                loadingSince = now;
                page = Page::Loading;
            } else {
                StopLoading();
            }
        }
    }
    if (HasFooter() && scene && !backLegend.id)
        backLegend = ui::sprites::RequestBackLegend();
    // Give the native Back sprite a short grace period on slower disks.
    // Never block navigation indefinitely if another mod replaced the set.
    if (page == Page::Loading && (!HasFooter() ||
        now - loadingSince >= LoadingMs + (backLegend.id ? 0 : 600))) {
        StopLoading();
        entered = now;
        page = Page::Ready;
    }
    if (page == Page::Ready) {
        songs::TickMenuMusic();
        TickWindows(now);
    }
}

// key_help_anm supplies coordinates to a separate key renderer. Disabling
// only its AET sends the parent's Quit legend to (0,0). Gate that specific
// renderer as well, leaving every other screen's input and legends alone.
constexpr int KeyHelp = 0x910, ShowKeys = KeyHelp + 9;
constexpr uintptr_t KeyHelpVtable = 0x140CC70B8;
void ClosePage(void* obj, bool restoreMusic = false)
{
    StopLoading();
    CloseWindows();
    songs::EndMenuMusic(restoreMusic);
    ui::sprites::ReleaseBackLegend();
    backLegend = {};
    if (hiddenPrompts && obj == current && field<uintptr_t>(obj, KeyHelp) == KeyHelpVtable)
        field<unsigned char>(obj, ShowKeys) = 1;
    hiddenPrompts = false;
    page = Page::Closed;
    modes[0] = modes[1] = {};
    helpScroll = -1;
}

void* Instance(void* owner, int offset)
{
    unsigned id = field<unsigned>(owner, offset);
    return id ? findAet(nullptr, id) : nullptr;
}

bool Named(void* aet, const char* expected)
{
    if (!aet || field<uintptr_t>(aet, 0) != 0x140C8CDE0) return false;
    void* root = field<void*>(aet, 0x18);
    return root && field<const char*>(root, 0) && !strcmp(field<const char*>(root, 0), expected);
}

// Only substitute artwork inside one synchronous draw. The same rhythm-game
// sprite can be visible in the adjacent slot, using the very same composition.
struct Label {
    void* aet;
    Row* slot;
    float opacity;
    Row::Occlusion* answer;
    const Panel* panel;
    const ActionPlate* action;
    ActionPlate* sample;
};
thread_local Label label;

void VideoHook(void* aet, const float* matrix, void* layer, float frame, float opacity)
{
    if (label.aet == aet && layer) {
        const char* name = field<const char*>(layer, 0);
        if (label.action || label.panel) {
            // Transform only this actor's video submissions. Each stock
            // dialog also has a viewport dimmer and each stock action a
            // localized Yes legend. Neither belongs on the connection page.
            Panel from, to;
            if (label.action) {
                if (!name || !strstr(name, "nswgam_cmn_menu_base")) return;
                const auto& p = *label.action;
                from = {-440,-52,880,104};
                to = {p.x,p.y,p.width,p.height};
                opacity *= windowOpacity;
                label.opacity = std::max(label.opacity, opacity);
            } else {
                if (!name || !strstr(name, "nswgam_cmn_win_base")) return;
                if (!strcmp(name, "nswgam_cmn_win_base.pic"))
                    windowOpacity = std::clamp(opacity, 0.f, 1.f);
                from = {231,118,1462,852};
                to = *label.panel;
            }
            const float sx = to.w / from.w, sy = to.h / from.h;
            alignas(16) float m[16];
            memcpy(m, matrix, sizeof(m));
            m[0] *= sx;
            m[1] *= sx;
            m[4] *= sy;
            m[5] *= sy;
            m[3] = to.x + (matrix[3] - from.x) * sx;
            m[7] = to.y + (matrix[7] - from.y) * sy;
            if (label.sample) {
                // Present draws the lobby art after AET submission. Retain the
                // authored cursor movement and pulse for that same frame.
                if (strstr(name, "_cursol")) {
                    label.sample->cursor = {m[3], m[7], 888*m[0], 102*m[5]};
                    label.sample->cursorAlpha = opacity;
                } else if (strstr(name, "_sel") && opacity < 1.f) {
                    label.sample->glow = opacity;
                }
                return;
            }
            return drawVideo(aet, m, layer, frame, opacity);
        }
        if (backLegend.id && name && !label.slot && page == Page::Ready && HasFooter()) {
            // Console prompts are AET sprites. Substitute only the quit
            // legend in a temporary layer, retaining the native pad art.
            const float dx = backLegend.quitWidth - backLegend.width;
            if (!strcmp(name, "nswgam_menu_keytxt_p_21.pic")) {
                auto* video = field<void*>(layer, 0x20);
                if (video && field<unsigned>(video, 12) == 1 && field<void*>(video, 16)) {
                    alignas(16) unsigned char copy[80], clip[24], source[16];
                    memcpy(copy, layer, sizeof(copy));
                    memcpy(clip, video, sizeof(clip));
                    memcpy(source, field<void*>(video, 16), sizeof(source));
                    field<unsigned>(source, 8) = backLegend.id;
                    field<void*>(clip, 16) = source;
                    float m[16];
                    memcpy(m, matrix, sizeof(m));
                    m[3] += dx;
                    m[7] += (field<unsigned short>(clip, 6) - backLegend.height) * .5f;
                    field<unsigned short>(clip, 4) = (unsigned short)backLegend.width;
                    field<unsigned short>(clip, 6) = (unsigned short)backLegend.height;
                    field<void*>(copy, 0x20) = clip;
                    return drawVideo(aet, m, copy, frame, opacity);
                }
            } else if (strstr(name, "keyicon_p_") && matrix[3] < 1600) {
                float m[16];
                memcpy(m, matrix, sizeof(m));
                m[3] += dx;
                return drawVideo(aet, m, layer, frame, opacity);
            }
        }
        if (!label.slot) {
            // Read the same fade and animated bounds as the game's exit
            // confirmation. Pass every dialog sprite through unchanged.
            if (name && !strcmp(name, "nswgam_menu_popup_bg01.pic"))
                row.dim = opacity;
            if (label.answer && name && strstr(name, "nswgam_menu_btn_base_") && opacity > label.opacity) {
                void* video = field<void*>(layer, 0x20);
                float bottom = matrix[7] + matrix[5] * field<unsigned short>(video, 6);
                if (matrix[3] > 0 && matrix[7] >= 0 && bottom > matrix[7] && bottom <= 1080) {
                    *label.answer = {matrix[3], matrix[7], bottom};
                    label.opacity = opacity;
                }
            }
            return drawVideo(aet, matrix, layer, frame, opacity);
        }
        if (name && (strstr(name, "_txt") || !strcmp(name, "nswgam_menu_selector_rhythmgame.pic"))) {
            // The focused artwork has an extra additive pass. Follow its
            // actual intensity and the parent scale, including the hover pulse.
            if (strstr(name, "_txt") && opacity > 0) {
                Row& slot = *label.slot;
                if (opacity < .999f && opacity > slot.highlight) slot.highlight = opacity;
                if (&slot == &row && std::isfinite(matrix[0]) && matrix[0] > .5f && matrix[0] < 1.5f)
                    row.scale = matrix[0];
            }
            return;
        }
        // Anchor the new caption to the animated base, including its entry
        // motion. A crossfade can draw two bases, so follow the stronger one.
        if (name && strstr(name, "_base") && std::isfinite(opacity) && opacity > 0) {
            void* video = field<void*>(layer, 0x20);
            float w = field<unsigned short>(video, 4) * .5f;
            float h = field<unsigned short>(video, 6) * .5f;
            // The AET renderer stores translation in the last column.
            float x = matrix[3] + w * matrix[0] + h * matrix[1];
            float y = matrix[7] + w * matrix[4] + h * matrix[5];
            if (x > 0 && x < 2100 && y > 0 && y < 1080) {
                // During a focus change the two bases crossfade. Combine
                // their coverage so the caption doesn't blink at the midpoint.
                Row& slot = *label.slot;
                slot.opacity = std::min(1.f, (slot.visible ? slot.opacity : 0.f) + opacity);
                slot.visible = true;
                if (opacity > label.opacity) {
                    slot.x = x;
                    slot.y = y;
                    label.opacity = opacity;
                }
            }
        }
    }
    drawVideo(aet, matrix, layer, frame, opacity);
}

void DrawFiltered(void* aet, Row* slot, Row::Occlusion* answer = nullptr, const Panel* panel = nullptr)
{
    Label previous = label;
    label = {aet, slot, 0, answer, panel, nullptr};
    drawAet(aet);
    label = previous;
}

float ModeFrame(bool selected, float elapsed)
{
    // The entrance overshoot settles on frame 11. Rewinding the inactive
    // plate to frame 7 every 200 ms repeatedly nudges it sideways.
    if (elapsed < 11) return elapsed;
    return selected ? 11 + std::fmod(elapsed - 11, 79.f) : 12.f;
}

void DrawChoices()
{
    constexpr int handles[2][2] = {{0x43A8,0x3F78}, {0x45A0,0x4170}};
    constexpr const char* names[2][2] = {
        {"nsw_menu_selector_arcade_mode_off", "nsw_menu_selector_arcade_mode_on"},
        {"nsw_menu_selector_mix_mode_off", "nsw_menu_selector_mix_mode_on"}
    };
    modes[0] = modes[1] = {};
    void* buttons[2];
    for (int i = 0; i < 2; ++i) {
        bool on = i == choice;
        buttons[i] = Instance(current, handles[i][on]);
        if (!Named(buttons[i], names[i][on]) || field<void*>(buttons[i], 0x10) != scene) return;
    }
    float elapsed = float(GetTickCount64() - entered) * .06f;
    for (int i = 0; i < 2; ++i) {
        // Borrow dormant mode buttons only for this draw. The game's own
        // Arcade/Mix selector retains its playback state and input routing.
        void* button = buttons[i];
        auto& flags = field<unsigned>(button, 0x28);
        auto& x = field<float>(button, 0x48);
        auto& y = field<float>(button, 0x4C);
        auto& frame = field<float>(button, 0x8C);
        unsigned savedFlags = flags;
        float savedX = x, savedY = y, savedFrame = frame;
        flags &= ~8u;
        x = -420;
        y = -130; // centre the pair above the footer
        bool on = choice == i;
        frame = ModeFrame(on, elapsed);
        modes[i].selected = on;
        DrawFiltered(button, &modes[i]);
        flags = savedFlags;
        x = savedX;
        y = savedY;
        frame = savedFrame;
    }
}

void DrawAction(void* aet, const ActionPlate& plate, ActionPlate& drawn)
{
    if (plate.width <= 0) return;
    auto& frame = field<float>(aet, 0x8C);
    const float saved = frame;
    // The authored inactive segment precedes the 30..89 focus loop.
    if (!plate.focused) frame = 12.f;
    Label previous = label;
    ActionPlate sample = plate;
    label = {aet, nullptr, 0, nullptr, nullptr, &plate, IsLobby(connection) ? &sample : nullptr};
    drawAet(aet);
    if (label.opacity > 0) drawn = sample;
    label = previous;
    frame = saved;
}

void AetHook(void* aet)
{
    // The Technical Zone panel uses the same left margin as the standings.
    // The actor stays allocated on the final, invisible frame after its exit.
    if (g_session.inSong && Named(aet, "bonus_zone") && !(field<unsigned>(aet, 0x28) & 8)
        && field<float>(aet, 0x8C) < 375.f)
        g_session.technicalZoneUntil = GetTickCount64() + 100;

    // These are two independent GameResultTask awards. Observe the actual
    // animation, including its authored leading space, without changing it.
    if (g_session.inResult) {
        if (!g_session.scoreRecord && (Named(aet, " eff_record_scorebord_total") || Named(aet, "eff_record_scorebord_total")))
            g_session.scoreRecord = true;
        if (!g_session.completionRecord && Named(aet, "eff_record_acv_02"))
            g_session.completionRecord = true;
    }
    if (aet == actionButton.actor && actionButton.Valid()) {
        if (connection != ConnectionPage::None && Active()) {
            if (IsLobby(connection) && lobbyPicture && !lobbyBackdropDrawn) {
                // Match the standalone lobby's horizontal flip, using the
                // game's complete 1920x1080 picture behind both footer strips.
                alignas(16) const float mirror[16] = {
                    -1,0,0,1920, 0,1,0,0, 0,0,1,0, 0,0,0,1
                };
                drawVideo(aet, mirror, lobbyPicture, 0.f, 1.f);
                lobbyBackdropDrawn = true;
            }
            for (int i = 0; i < ConnectionActions::Count; ++i)
                DrawAction(aet, requestedActions.plates[i], drawnActions.plates[i]);
        }
        return;
    }
    // Common windows belong to a different scene from the main menu.
    if (aet == joinWindow.actor || aet == hostWindow.actor) {
        const bool join = aet == joinWindow.actor;
        if ((join ? joinWindow : hostWindow).Valid()) {
            if (connection == ConnectionPage::None || !Active()) return;
            if (IsLobby(connection)) return;
            const Panel& bounds = connection == ConnectionPage::Address ? AddressPanel : join ? JoinPanel : HostPanel;
            return DrawFiltered(aet, nullptr, nullptr, &bounds);
        }
    }
    if (scene && field<void*>(aet, 0x10) == scene && Active()) {
        if (page != Page::Ready || !HasFooter()) return;
        // Submit only this page's layers, once per engine draw.
        if (aet == menuFooter) {
            if (choice >= 0) DrawChoices();
            return drawAet(aet);
        }
        if (Named(aet, "footer_back") || Named(aet, "help_text") || Named(aet, "key_help_anm"))
            return drawAet(aet);
        if (Named(aet, "key_help_xb_01") || Named(aet, "key_help_ps_01") ||
            Named(aet, "key_help_st_01") || Named(aet, "key_help_sw_01"))
            return DrawFiltered(aet, nullptr);
        return;
    }
    if (enabled && rowAet) {
        // The game keeps drawing the carousel after input has been
        // disabled for confirmation, submenus and departure animations.
        // Match the exact instance and handle, even if its address is reused.
        if (aet == rowAet && findAet(nullptr, rowId) == aet) {
            row.scale = 1;
            row.highlight = 0;
            return DrawFiltered(aet, &row);
        } else if (frozen && LivePhase() == ExitDialog) {
            if (Named(aet, "dialog_01")) return DrawFiltered(aet, nullptr);
            if (Named(aet, "cmn_menu_yes")) return DrawFiltered(aet, nullptr, &row.answers[0]);
            if (Named(aet, "cmn_menu_no")) return DrawFiltered(aet, nullptr, &row.answers[1]);
        }
    }
    drawAet(aet);
}

void DrawMultiplayerHelp(void* footer, const char* text)
{
    void* anchor = findLayout(footer, "p_help_text_c");
    if (!anchor) return;
    float x = field<float>(anchor, 0x40), y = field<float>(anchor, 0x44);
    float opacity = field<float>(anchor, 0x60);
    if (!(x > 0 && x <= 1920 && y > 0 && y <= 1080 && opacity > 0 && opacity <= 1)) return;

    // The native marquee advances 2.5 authored pixels per draw and wraps
    // after 36 pixels per character, including spaces and accented letters.
    int letters = 0;
    for (auto p = text; *p; ++p)
        if ((*p & 0xC0) != 0x80) ++letters;
    helpScroll = helpScroll < 0 ? 0 : helpScroll + 2.5f;
    if (helpScroll > x + 36 * letters) helpScroll = 0;

    // Same short-lived print and font records as the other main-menu hints.
    // The game selects the language variant and composites the title above it.
    alignas(16) unsigned char work[0x70]{}, font[0x48]{};
    initPrint(work);
    initFont(font, 0x12, true);
    field<void*>(work, 0x48) = font;
    field<unsigned>(work, 0x04) = (field<unsigned>(anchor, 0x64) & 0xFFFFFF) |
        (unsigned(opacity * 255.f) << 24);
    field<int>(work, 0x20) = 13; // sprite priority
    field<int>(work, 0x28) = 14; // 1920x1080 resolution mode
    field<float>(work, 0x30) = field<float>(work, 0x38) = x - helpScroll;
    field<float>(work, 0x34) = field<float>(work, 0x3C) = y;
    printText(work, 0x21, "%s", text);
}

// The paused controller no longer evaluates the key_help position. Use
// key_help_anm's settled centre in the game's 1920x1080 coordinate space.
// Both the sprite and text passes add this origin to their local offsets.
float* PageKeyOrigin(void*, float* xyz)
{
    xyz[0] = 964.f;
    xyz[1] = 1048.f;
    xyz[2] = 0.f;
    return xyz;
}

// The PC renderer owns the localized captions, key bindings, sizing and
// layout. Adjust just its Quit group for the narrower Back sprite during
// one synchronous draw. The parent task's legend is restored immediately.
void DrawPageKeys()
{
    auto* parent = static_cast<unsigned char*>(current) + KeyHelp;
    if (!hiddenPrompts || !keysReady || !parent[10] || field<int>(parent, 0x284) != 4) return;

    // DrawPCKeys reads through +0x2BC and calls only the position getter
    // (slot 2). Supply a draw-local view, leaving the live dispatch intact.
    alignas(16) unsigned char keys[0x2C0];
    memcpy(keys, parent, sizeof(keys));
    const uintptr_t methods[] = {0, 0, (uintptr_t)PageKeyOrigin};
    field<const uintptr_t*>(keys, 0) = methods;
    if (!backLegend.id || field<int>(keys, 0x280) != 0) return drawPCKeys(keys);
    auto groups = field<uintptr_t>(keys, 0x290);
    if (!groups || field<uintptr_t>(keys, 0x298) - groups < 0x208) return;
    uintptr_t head = 0, ok = 0, back = 0, sprites = 0, text = 0, caption = 0;
    unsigned id = 0;
    if (!SafeRead(groups + 0x1F8, head) || !head || !SafeRead(head, ok) || ok == head ||
        !SafeRead(ok, back) || back == head || !SafeRead(back + 0x50, sprites) ||
        !SafeRead(back + 0x60, text) || !SafeRead(text, caption) || caption == text)
        return drawPCKeys(keys);
    // Quit, right cap, stretchable middle and left cap (SPR_NSWGAM_MENU).
    constexpr unsigned original[] = {59591, 59602, 59601, 59600};
    uintptr_t part[4]{}, next = sprites;
    for (int i = 0; i < 4; ++i) {
        if (!SafeRead(next, part[i]) || !part[i] || part[i] == sprites ||
            !SafeRead(part[i] + 0x14, id) || id != original[i])
            return drawPCKeys(keys);
        next = part[i];
    }
    float* positions[] = { (float*)(part[0]+0x44), (float*)(part[1]+0x44),
        (float*)(part[2]+0x44), (float*)(part[3]+0x44), (float*)(caption+0x10) };
    float saved[5];
    for (int i = 0; i < 5; ++i)
        if (!SafeRead((uintptr_t)positions[i], saved[i]) || !(saved[i] > -960 && saved[i] < 960))
            return drawPCKeys(keys);
    auto& sprite = *reinterpret_cast<unsigned*>(part[0]+0x14);
    sprite = backLegend.id;
    for (int i = 0; i < 5; ++i)
        *positions[i] = saved[i] + (backLegend.quitWidth - backLegend.width) * (i ? 1.f : .5f);
    drawPCKeys(keys);
    for (int i = 0; i < 5; ++i) *positions[i] = saved[i];
    sprite = original[0];
}

void HelpHook(void* footer, unsigned char index)
{
    if (!current || footer != static_cast<unsigned char*>(current) + 0x300)
        return drawHelp(footer, index);
    if (backdrop && Active()) {
        if (scene && page == Page::Ready && HasFooter()) {
            DrawPageKeys();
            if (!helpReady) return;
            const bool fr = steam::French();
            switch (connection) {
            case ConnectionPage::Local:
                return DrawMultiplayerHelp(footer, fr ? "Rejoignez une partie ou hébergez-en une sur votre réseau local."
                    : "Join or host a game on your local network.");
            case ConnectionPage::Online:
                return DrawMultiplayerHelp(footer, fr ? "Saisissez l'adresse du serveur ou hébergez une partie en ligne."
                    : "Enter a server address or host an online game.");
            case ConnectionPage::Rooms:
                return DrawMultiplayerHelp(footer, fr ? "Choisissez un salon ou créez le vôtre."
                    : "Choose a room or create your own.");
            case ConnectionPage::Address:
                return DrawMultiplayerHelp(footer, fr ? "Saisissez votre adresse permanente et le jeton du tunnel."
                    : "Enter your permanent address and tunnel token.");
            case ConnectionPage::Lobby:
                return DrawMultiplayerHelp(footer, LobbyHelp(fr));
            case ConnectionPage::LobbyOptions:
                return DrawMultiplayerHelp(footer, fr ? "Modifiez les options du salon. Retour pour revenir au salon."
                    : "Change the lobby settings. Press Back to return to the lobby.");
            case ConnectionPage::None: break;
            }
            DrawMultiplayerHelp(footer, choice == 0
                ? (fr ? "Jouez avec vos amis sur le même réseau local." : "Play with friends on the same local network.")
                : (fr ? "Créez ou rejoignez un salon en ligne." : "Create or join an online lobby."));
        }
        return;
    }
    if (enabled && extra && rowAet && LivePhase() >= 0) {
        if (helpReady) DrawMultiplayerHelp(footer, steam::French()
            ? "Jouez avec vos amis en réseau local ou en ligne."
            : "Play with friends on your local network or online.");
        return;
    }
    if (helpScroll >= 0) {
        // Rhythm Game shares our selector index, so the game may not detect
        // a selection change when returning to it. Restart its line as well.
        field<float>(footer, 0x1C) = 0;
        helpScroll = -1;
    }
    drawHelp(footer, index);
}

bool Valid(void* obj)
{
    return field<uintptr_t>(obj, 0) == Vtable && field<int>(obj, Selector + 8) == 6
        && field<int>(obj, Selector + 12) == 6 && field<int>(obj, Selector + 28) == 0x512
        && unsigned(field<int>(obj, Selector + 4)) < 6;
}

// Refresh builds AET layers from a fixed-length table. Give it a temporary view
// with names rotated around the extra row, then keep only the resulting handles.
// The AET system copies names synchronously. No borrowed string is ever destroyed.
void Present(void* obj, int event)
{
    alignas(16) unsigned char view[0x300];
    memcpy(view, obj, sizeof(view));
    auto* selector = view + Selector;
    int index = field<int>(selector, 4), focus = ToVirtual(index, extra);
    int count = field<int>(selector, 0xB0), first = field<int>(selector, 0xB4);
    uintptr_t positions = field<uintptr_t>(selector, 0xD0);
    row = {};
    rowAet = nullptr;
    if (count < 6 || count > 7 || first < 0 || first + count > 8 || !positions)
        return refresh(obj, event);

    int blank = -1;
    for (int i = 0; i < count; ++i) {
        int native = ((int(*)(void*, int))RowIndex)(selector, i);
        if (unsigned(native) >= 6)
            return refresh(obj, event);
        int delta = (native - index + 6) % 6;
        if (delta > 3) delta -= 6;
        int item = ItemAt(focus, delta);
        if (item == 1) {
            uintptr_t layout = 0;
            float xy[2]{};
            if (SafeRead(positions + (first + i) * 16, layout) && layout &&
                SafeRead(layout + 0x40, xy) && std::isfinite(xy[0]) && std::isfinite(xy[1]) && xy[0] > 0) {
                // Give this slot its own instance, even when Rhythm Game
                // is also visible. Its animated plate stays in the game.
                memcpy(view + NormalNames + native * 32, static_cast<unsigned char*>(obj) + NormalNames, 32);
                blank = i;
                row.selected = extra && event != 2;
            }
        } else {
            memcpy(view + NormalNames + native * 32,
                static_cast<unsigned char*>(obj) + NormalNames + ToNative(item) * 32, 32);
        }
    }
    refresh(view, event);
    if (blank >= 0) {
        rowId = field<unsigned>(view, Layers + 4 * blank);
        rowAet = rowId ? findAet(nullptr, rowId) : nullptr;
    }
    memcpy(static_cast<unsigned char*>(obj) + Layers, view + Layers, sizeof(view) - Layers);
}

void RefreshHook(void* obj, int event)
{
    if (event != 0 && obj != current) return refresh(obj, event);
    frozen = event == 3;
    menuFooter = rowAet = scene = nullptr;
    if (event == 0) {
        ClosePage(obj);
        current = obj;
        departureOpacity = 1;
        helpScroll = -1;
        extra = openRequested = returnRequested = backdrop = false;
        refresh(obj, 0); // let the game initialise its own selector
        if (!enabled) return;
        event = 1;
    }
    row = {};
    // Esc freezes the carousel with event 3. Closing the confirmation
    // resumes it with 5. Only 4 releases all buttons.
    if (!enabled || !Valid(obj) || event == 4 || unsigned(event) > 5)
        return refresh(obj, event);
    Present(obj, event);
}

bool SelectHook(void* selector, bool input)
{
    if (modal && launch::InSongSelect()) return false;
    if (!enabled || !current || selector != static_cast<unsigned char*>(current) + Selector || !Active() || !Valid(current))
        return selectRow(selector, input);
    int& index = field<int>(selector, 4);
    int before = index, focus = ToVirtual(index, extra);
    bool changed = selectRow(selector, input);
    if (index != before) {
        // Native keyboard, wheel, directional repeat and controller all take this path.
        int step = (index - before + 6) % 6;
        if (step > 3) step -= 6;
        focus = Wrap(focus + step);
        extra = focus == 1;
        index = ToNative(focus);
    }
    auto& confirmed = field<unsigned char>(selector, 0xC0);
    if (extra && confirmed) {
        confirmed = 0; // consume before the native Rhythm Game action sees it
        openRequested = true;
    }
    return changed;
}

bool ControllerHook(void* obj)
{
    if (obj == current && field<int>(obj, 0x68) == Interactive && Valid(obj)) {
        if (modal || openRequested) {
            // Event 4 releases only the native button layers. Leave the game's
            // background running until we restore the carousel on Back.
            if (!backdrop) {
                rowAet = nullptr;
                row = {};
                refresh(obj, 4);
                void* footer = Instance(obj, 0x680);
                if (Named(footer, "nsw_menu_fotter")) {
                    menuFooter = footer;
                    scene = field<void*>(footer, 0x10);
                }
                hiddenPrompts = keysReady && field<uintptr_t>(obj, KeyHelp) == KeyHelpVtable
                    && field<unsigned char>(obj, ShowKeys) == 1;
                if (hiddenPrompts) field<unsigned char>(obj, ShowKeys) = 0;
                backdrop = true;
                page = Page::Opening;
            }
            TickPage();
            return false;
        }
        if (redraw || backdrop || returnRequested) {
            if (backdrop) ClosePage(obj, !returnRequested);
            if (redraw || returnRequested) extra = false;
            if (returnRequested) field<int>(obj, Selector + 4) = 0;
            returnRequested = redraw = backdrop = false;
            RefreshHook(obj, 1);
            return false;
        }
    }
    if (obj == current && backdrop) {
        ClosePage(obj);
        backdrop = false;
        menuFooter = scene = nullptr;
    }
    return ctrl(obj);
}
} // namespace

void Install()
{
    uintptr_t tick = 0;
    const unsigned char expected[] = {0x48,0x8B,0xC4,0x48,0x89,0x58,0x10,0x48,0x89,0x70,0x18};
    const unsigned char selector[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x6C,0x24,0x18};
    const unsigned char getInput[] = {0x4C,0x8B,0x05,0x69,0xB8,0xE9,0x00};
    const unsigned char rowLookup[] = {0xE9,0xCB,0xA0,0x94,0x1E};
    const unsigned char release[] = {0x48,0x85,0xC9,0x74,0x1E};
    const unsigned char layout[] = {0x45,0x33,0xC0,0xE9,0xF8,0xFE,0xFF,0xFF};
    const unsigned char printInit[] = {0xC7,0x41,0x08,0x80,0x80,0x80,0xFF};
    const unsigned char fontInit[] = {0x40,0x53,0x48,0x83,0xEC,0x20,0x33,0xC0};
    const unsigned char print[] = {0x4C,0x89,0x44,0x24,0x18,0x4C,0x89,0x4C,0x24,0x20};
    const unsigned char lookup[] = {0x4C,0x8B,0x05,0xA1,0xA1,0x21,0x01,0x49};
    const unsigned char display[] = {0x4C,0x8B,0xDC,0x49,0x89,0x5B,0x18,0x49,0x89,0x73,0x20,0x55};
    const unsigned char video[] = {0x4C,0x8B,0xDC,0x49,0x89,0x6B,0x18,0x56,0x57,0x41,0x57,0x48};
    auto matches = [](uintptr_t p, const auto& bytes) {
        unsigned char actual[sizeof(bytes)]{};
        return SafeRead(p, actual) && !memcmp(actual, bytes, sizeof(bytes));
    };
    if (!SafeRead(Vtable + 16, tick) || tick != Controller || !matches(Refresh, expected)
        || !matches(Select, selector) || !matches(Controller, selector) || !matches(FreeLayer, release)
        || !matches(FindAet, lookup) || !matches(DrawAet, display)
        || !matches(DrawVideo, video) || !matches(DrawHelp, expected)
        || !matches(Input, getInput) || !matches(RowIndex, rowLookup)) {
        Log("menu: unrecognised layout, using F8");
        return;
    }
    const unsigned char readFade[] = {0xF3,0x0F,0x10,0x05,0x3C,0xDE,0x2A,0x01};
    const unsigned char bgIn[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x7C,0x24,0x18,0x55,0x48};
    const unsigned char bgOut[] = {0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8D,0x59,0x7C,0xB2,0x01};
    const unsigned char captionIn[] = {0x40,0x53,0x48,0x81,0xEC,0xC0,0x01,0x00,0x00,0x48,0x8B,0x05};
    const unsigned char captionOut[] = {0x40,0x53,0x48,0x83,0xEC,0x20,0x48,0x8D,0x99,0x80,0x00,0x00};
    loaderReady = matches(StartBg, bgIn) && matches(StopBg, bgOut)
        && matches(StartCaption, captionIn) && matches(StopCaption, captionOut);
    if (!loaderReady) Log("menu: unrecognised loading screen, skipping transition");
    const unsigned char argsIn[] = {0x48,0x89,0x5C,0x24,0x10,0x48,0x89,0x4C,0x24,0x08,0x55,0x56};
    const unsigned char argsOut[] = {0x48,0x89,0x5C,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x48,0x8B};
    const unsigned char create[] = {0x40,0x53,0x48,0x81,0xEC,0x90,0x01,0x00,0x00,0x48,0x8B,0x05};
    const unsigned char show[] = {0x8B,0xD1,0xE9,0xD9,0x88,0xFC,0xFF};
    windowsReady = matches(InitArgs, argsIn) && matches(DestroyArgs, argsOut)
        && matches(CreateAet, create) && matches(ShowAet, show);
    if (!windowsReady) Log("menu: unrecognised common AET helpers, using standalone cards");
    const unsigned char readOrigin[] = {0x48,0x8B,0x03,0x48,0x8D,0x54,0x24,0x20,0x48,0x8B,0xCB,0xFF,0x50,0x10};
    keysReady = matches(DrawPCKeys, expected) && matches(DrawPCKeys + 0x7C, readOrigin);
    fadeReadable = matches(FadeCheck, readFade);
    helpReady = matches(FindLayout, layout) && matches(InitPrint, printInit)
        && matches(InitFont, fontInit) && matches(PrintText, print);
    if (!helpReady) Log("menu: unrecognised text renderer, skipping multiplayer hint");
    if (DetourTransactionBegin() != NO_ERROR) return;
    DetourUpdateThread(GetCurrentThread());
    if (DetourAttach((void**)&ctrl, (void*)ControllerHook) ||
        DetourAttach((void**)&refresh, (void*)RefreshHook) ||
        DetourAttach((void**)&drawAet, (void*)AetHook) ||
        DetourAttach((void**)&drawVideo, (void*)VideoHook) ||
        DetourAttach((void**)&drawHelp, (void*)HelpHook) ||
        DetourAttach((void**)&selectRow, (void*)SelectHook)) {
        DetourTransactionAbort();
        Log("menu: cannot attach, using F8");
        return;
    }
    installed = DetourTransactionCommit() == NO_ERROR;
    Log("menu: selector %s", installed ? "installed" : "unavailable, using F8");
}

namespace {
int LivePhase()
{
    int m[12]{}, phase = 0;
    uintptr_t live = 0;
    if (!installed || !current || !SafeRead(addr::ModeState, m) || m[0] != 9 || m[7] != 42 ||
        !SafeRead(0x14CC5EEF8, live) || live != (uintptr_t)current ||
        !SafeRead(live + 0x68, phase))
        return -1;
    return phase;
}
} // namespace
bool Active() { return LivePhase() == Interactive; }
Row TakeDrawnRow()
{
    // VideoHook marks the row visible only when the game submits its base.
    // Consume it once so the label cannot linger after the carousel leaves.
    Row drawn = row;
    row.visible = false;
    if (!enabled || !drawn.visible) return {};
    int phase = LivePhase();
    if (phase < 1 || phase > ExitDialog) return {};

    // The overlay is submitted after the game's full-screen fade. Sample
    // that fade at presentation time, independently of the button's AET.
    float fade = 0;
    if (!fadeReadable || !SafeRead(ScreenFade, fade) || !std::isfinite(fade))
        fade = phase == Departing ? 1.f : 0.f;
    float visibility = 1.f - std::clamp(fade, 0.f, 1.f);
    if (phase == Departing) {
        // The global fade can reset before the old menu stops drawing.
        departureOpacity = visibility > departureOpacity ? 0.f : visibility;
        visibility = departureOpacity;
    } else {
        departureOpacity = 1;
    }
    drawn.opacity *= visibility;
    return drawn.opacity > 0 ? drawn : Row{};
}
bool Modal() { return modal; }
bool ModePageVisible()
{
    return page == Page::Ready && scene && choice >= 0 && Active();
}
bool EnteringModes()
{
    return Active() && (choice < 0 || page != Page::Ready || GetTickCount64() - entered < 150);
}
Row ModeRow(int slot)
{
    return unsigned(slot) < 2 && ModePageVisible() ? modes[slot] : Row{};
}
void SetEnabled(bool show)
{
    if (enabled == show) return;
    enabled = show;
    redraw = true;
    openRequested = false;
}
bool TakeOpen() { bool result = openRequested; openRequested = false; return result; }
void SetConnectionActions(const ConnectionActions& actions)
{
    requestedActions = actions;
    drawnActions = {};
    lobbyBackdropDrawn = false;
}
ConnectionLayout GetConnectionLayout(ConnectionPage requested)
{
    if (!Active() || (page == Page::Ready && !scene)) return {};
    if (page != Page::Ready || connection == ConnectionPage::None) return {false, 0};
    // A server reply can arrive after this frame's AETs were submitted.
    // Wait for the next controller tick before using the new panel bounds.
    if (IsLobby(requested) != IsLobby(connection)) return {true, 0};
    return {true, windowsReady ? windowOpacity : 1.f, windowsReady && !IsLobby(connection), drawnActions,
        IsLobby(connection) && lobbyBackdropDrawn};
}
void SetModal(bool open, int mode, ConnectionPage requested)
{
    modal = open;
    int next = open && unsigned(mode) < 2 ? mode : -1;
    if (!open || next >= 0) requested = ConnectionPage::None;
    if (choice == next && connection == requested) return;
    connection = requested;
    requestedActions = drawnActions = {};
    helpScroll = -1;
    if (choice < 0 || next < 0) modes[0] = modes[1] = {};
    if (choice < 0) entered = GetTickCount64();
    else if (next >= 0) entered = GetTickCount64() - 200; // start at the settled highlight, without replaying entry
    choice = next;
}
void ReturnToRhythm() { returnRequested = true; }
bool Tapped(int button)
{
    if (!installed) return false;
    void* input = ((void*(*)(int))Input)(0);
    return input && pause::RawTap(input, button);
}
} // namespace md::menu
