#include "room_scene.h"
#include "avatars.h"
#include "game_sprites.h"
#include "overlay.h"
#include "../core/log.h"
#include "../core/version.h"
#include "../game/titles.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <vector>
#include <imgui.h>
#include <imgui_internal.h>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>

namespace md::ui {

// The game's large menu labels are authored as individual sprites. Its
// 36px chat/title sheet loses definition when enlarged to their size. Bake
// only the Latin menu text at the swap chain's resolution on each atlas build.
void LoadMenuFonts(Fonts& fonts, float screenHeight)
{
    char windows[MAX_PATH]{};
    GetWindowsDirectoryA(windows, MAX_PATH);
    const std::string dir = std::string(windows) + "\\Fonts\\";
    auto load = [&](const char* name, float height) -> ImFont* {
        std::string path = dir + name;
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            path = dir + "segoeuib.ttf";
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            return nullptr;
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        cfg.PixelSnapH = true;
        float px = std::clamp(std::round(height * screenHeight / 1080), 12.f, 240.f);
        return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), px, &cfg);
    };
    fonts.menuLabel = load("seguibl.ttf", 80);
    fonts.menuFooter = load("seguibl.ttf", 94);
    fonts.pauseLabel = load("segoeuib.ttf", 64);
}

float SceneTitlePx(float h) { return std::round(h * 0.052f); }
float SceneButtonPx(float h) { return std::round(h * 0.036f); }
float SceneTextPx(float h) { return std::round(h * 0.026f); }
float SceneSmallPx(float h) { return std::round(h * 0.023f); }

namespace {

using sprites::Font;
namespace set = sprites::set;

const ImU32 White = IM_COL32(255, 255, 255, 255);
const ImU32 Ink = IM_COL32(40, 40, 44, 255);       // song select's title color
const ImU32 InkSoft = IM_COL32(110, 112, 118, 255);
const ImU32 MenuIdle = IM_COL32(139, 141, 147, 255); // white menu plates
const ImU32 Shadow = IM_COL32(20, 20, 30, 170);
const ImU32 TealDark = IM_COL32(10, 110, 118, 255);

ImU32 Alpha(ImU32 c, float a)
{
    return (c & ~IM_COL32_A_MASK) | ((ImU32)(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f)) << IM_COL32_A_SHIFT);
}

// Everything is laid out in 1080p pixels (the size the game's sprites are authored for) and scaled.
struct Ctx {
    ImDrawList* dl;
    ImVec2 o;
    float s;
    ImVec2 P(float x, float y) const { return ImVec2(o.x + x * s, o.y + y * s); }
};

// A game sprite at 1080p position (x, y), `scale` times its authored size. Returns false if not loaded.
bool Spr(const Ctx& c, uint32_t setId, const char* name, float x, float y, float scale = 1, ImU32 tint = White)
{
    const sprites::Sprite* sp = sprites::Find(setId, name);
    if (!sp)
        return false;
    sprites::Draw(c.dl, *sp, c.P(x, y), c.P(x + sp->size.x * scale, y + sp->size.y * scale), tint);
    return true;
}

// Text in the game's font (falls back to ImGui's until the game font has been seen loaded). Sizes in 1080p px.
struct Style {
    Font font = Font::Bold;
    float px = 36;
    ImU32 color = Ink;
    ImU32 outline = 0; // 0 = none
    float outlineW = 3;
    float spacing = -1; // < 0: song select's title spacing
    float weight = 0;   // extra horizontal strokes, for headings heavier than the bold sheet
    ImU32 shadow = 0;   // drop shadow down-right, like the game's headings
};

// The overlay font used while the game's own font isn't available (never null: the screens used to crash on a null
// scene font whenever the game's font sheet hadn't been found).
ImFont* FallbackFont()
{
    const Fonts& f = GetFonts();
    return f.sceneButton ? f.sceneButton : f.regular ? f.regular : ImGui::GetFont();
}

float TextW(const Style& st, const char* text, float maxWidth = FLT_MAX, const char** remaining = nullptr)
{
    float sp = st.spacing < 0 ? st.px * sprites::TitleSpacingOfSize : st.spacing;
    if (sprites::TextReady(st.font))
        return sprites::TextWidth(st.font, text, st.px, sp, maxWidth - st.weight, remaining) + st.weight;
    return FallbackFont()->CalcTextSizeA(st.px, maxWidth, 0, text, nullptr, remaining).x;
}

void Text(const Ctx& c, float x, float y, const char* text, const Style& st, float alpha = 1)
{
    float px = st.px * c.s;
    float sp = (st.spacing < 0 ? st.px * sprites::TitleSpacingOfSize : st.spacing) * c.s;
    bool game = sprites::TextReady(st.font);
    static bool s_loggedFallback = false;
    if (!game && !s_loggedFallback) {
        s_loggedFallback = true;
        Log("screens: the game's font isn't available yet, drawing text with the overlay font");
    }
    auto draw = [&](float dx, float dy, ImU32 col) {
        ImVec2 p = c.P(x, y);
        p.x += dx;
        p.y += dy;
        if (game)
            sprites::DrawText(c.dl, st.font, p, text, px, Alpha(col, alpha), sp);
        else
            c.dl->AddText(FallbackFont(), px, p, Alpha(col, alpha), text);
    };
    float heavy = st.weight * c.s;
    if (st.shadow)
        for (float w = 0; w <= heavy; w += 1)
            draw(w + 4 * c.s, 4 * c.s, st.shadow);
    if (st.outline) {
        float r = st.outlineW * c.s;
        for (int i = 0; i < 12; i++) {
            float a = i * 3.14159265f / 6;
            for (float w = 0; w <= heavy; w += 1)
                draw(std::cos(a) * r + w, std::sin(a) * r, st.outline);
        }
    }
    for (float w = 0; w <= heavy; w += 1)
        draw(w, 0, st.color);
}

// ---- hover animation ----

std::map<int, float> s_hover; // row key -> 0..1

float Ease(int key, bool on)
{
    float& t = s_hover[key];
    float dt = ImGui::GetIO().DeltaTime;
    t = std::clamp(t + (on ? dt : -dt) * 7.0f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// An invisible ImGui button over a 1080p rectangle: the screen's ImGui window takes the mouse (so the game doesn't
// see it), and hover/clicks resolve like any ImGui item, also when another window covers part of the screen.
struct Hit {
    bool hovered = false, clicked = false, rightClicked = false;
};
Hit HitTest(const Ctx& c, int key, float x, float y, float w, float h)
{
    ImGui::SetCursorScreenPos(c.P(x, y));
    ImGui::PushID(key);
    Hit r;
    ImVec2 size(std::max(1.f,w*c.s), std::max(1.f,h*c.s));
    if (key >= 1000) {
        r.clicked = ImGui::InvisibleButton("##hit", size); // player rows
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, 0);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, 0);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, 0);
        ImGui::PushStyleColor(ImGuiCol_NavHighlight, 0);
        r.clicked = ImGui::Button("##hit", size);
        ImGui::PopStyleColor(4);
    }
    // IsItemHovered already follows keyboard/pad navigation in this
    // ImGui version. IsItemFocused also remembers a previous mouse click.
    r.hovered = ImGui::IsItemHovered();
    r.rightClicked = ImGui::IsItemClicked(ImGuiMouseButton_Right);
    ImGui::PopID();
    return r;
}

// ---- player rows: song select's song bars ----

// Bar color by status, from the game's difficulty bars: host gold, ready green, playing purple, missing the song
// red; not ready stays grey. Drawn from the star-less grey bar, recolored (the stars made rows look like songs).
ImU32 BarColor(const mp::State& s, const mp::Player& p)
{
    if (p.away)
        return IM_COL32(90, 94, 104, 255);
    if (p.missing)
        return IM_COL32(218, 0, 30, 255);
    if (p.playing)
        return IM_COL32(168, 14, 234, 255);
    if (p.id == s.hostId)
        return IM_COL32(216, 152, 0, 255);
    return (s.voteEnabled || p.ready) ? IM_COL32(25, 180, 6, 255) : 0;
}

// Inner layout of a bar (normal and selected sprites), in that sprite's pixels.
struct BarLayout {
    float w, h;
    float picX, picY, picSize; // the white picture box on the left
    float nameX, nameY, namePx;
    float lineX, lineY, linePx; // status line in the colored band
    float starX, starY;         // centre of the star on the right
};
const BarLayout Normal = { 778, 114, 24, 14, 70, 140, 12, 38, 150, 62, 30, 722, 60 };
const BarLayout Selected = { 939, 126, 30, 15, 82, 176, 12, 44, 186, 70, 34, 880, 50 };

void Bar(const Ctx& c, ImU32 color, bool sel, float x, float y, float scale, float alpha)
{
    const sprites::Sprite* sp = sprites::Find(set::SongSelect, sel ? "LIST_BASE_BLANK_SEL" : "LIST_BASE_BLANK");
    if (!sp) {
        const auto& layout = sel ? Selected : Normal;
        c.dl->AddRectFilled(c.P(x,y), c.P(x + layout.w*scale, y + layout.h*scale), Alpha(White, alpha), 10*c.s);
        c.dl->AddRectFilled(c.P(x,y+54*scale), c.P(x + layout.w*scale, y + layout.h*scale),
            Alpha(color ? color : InkSoft, alpha), 10*c.s);
        return;
    }
    ImVec2 a = c.P(x, y), b = c.P(x + sp->size.x * scale, y + sp->size.y * scale);
    if (!color)
        sprites::Draw(c.dl, *sp, a, b, Alpha(White, alpha));
    else // the grey bar: band 94, top 177 (sampled)
        sprites::DrawRecolored(c.dl, *sp, a, b, color, White, 94 / 255.0f, 177 / 255.0f, Alpha(White, alpha));
}

const char* StatusText(const mp::State& s, const mp::Player& p, bool french)
{
    if (french) {
        if (p.away) return "Reconnexion...";
        if (p.missing) return "Titre manquant";
        if (p.playing) return "En jeu";
        if (p.id == s.hostId) return "Hôte";
        if (s.voteEnabled) return "Dans le salon";
        return p.ready ? "Prêt" : "Pas prêt";
    }
    if (p.away)
        return "Reconnecting...";
    if (p.missing)
        return "No song";
    if (p.playing)
        return s.roomState == "playing" ? "Playing" : "Song in progress";
    if (p.id == s.hostId)
        return "Host";
    if (s.voteEnabled) return "In lobby";
    return p.ready ? "Ready" : "Not ready";
}

float Lerp(float a, float b, float t) { return a + (b - a) * t; }

void Picture(const Ctx& c, const mp::Player& p, float x, float y, float size, float alpha)
{
    ImVec2 a = c.P(x, y), b = c.P(x + size, y + size);
    if (ID3D11ShaderResourceView* tex = PlayerAvatar(p)) {
        c.dl->AddImage((ImTextureID)tex, a, b, ImVec2(0, 0), ImVec2(1, 1), Alpha(White, alpha));
        return;
    }
    c.dl->AddRectFilled(a, b, Alpha(IM_COL32(120, 190, 210, 255), alpha));
    // The first letter (a whole UTF-8 character: names can be Japanese), upper case if ASCII.
    std::string initial = p.name.empty() ? "?" : p.name.substr(0, 1);
    unsigned char lead = p.name.empty() ? 0 : (unsigned char)p.name[0];
    size_t len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    if (len > 1)
        initial = p.name.substr(0, len);
    else if (!p.name.empty())
        initial[0] = (char)toupper(lead);
    Style st;
    st.px = size * 0.62f;
    st.color = White;
    st.spacing = 0;
    Text(c, x + (size - TextW(st, initial.c_str())) / 2, y + size * 0.18f, initial.c_str(), st, alpha);
}

Hit PlayerRow(const Ctx& c, const mp::State& s, const mp::Player& p, float x, float y, bool canHover, bool french)
{
    Hit hit = HitTest(c, 1000 + p.id, x, y, Normal.w, Normal.h);
    bool hot = canHover && hit.hovered;
    float t = Ease(p.id, hot);
    // The selected bar pokes out to the left and is taller, like song select's highlighted song.
    float sx = x - 40 * t, sy = y - 6 * t;
    float grow = Lerp(0.86f, 1.0f, t);
    ImU32 color = BarColor(s, p);
    if (t < 1)
        Bar(c, color, false, x, y, 1, 1 - t * 0.999f);
    if (t > 0) {
        Bar(c, color, true, sx, sy, grow, t);
        const sprites::Sprite* cur = sprites::Find(set::SongSelect, "LIST_BASE_CURSOL");
        if (cur) {
            float pulse = 0.75f + 0.25f * std::sin((float)ImGui::GetTime() * 5);
            float cx = sx - 22 * grow, cy = sy - 15 * grow;
            sprites::Draw(c.dl, *cur, c.P(cx, cy), c.P(cx + cur->size.x * grow, cy + cur->size.y * grow), Alpha(White, t * pulse));
        }
    }
    // Contents follow the bar between its two sizes.
    auto lx = [&](float n, float sel) { return Lerp(x + n, sx + sel * grow, t); };
    auto ly = [&](float n, float sel) { return Lerp(y + n, sy + sel * grow, t); };
    // The bar's slanted white picture box is painted away (its lower part, below the white top band, gets the
    // band's color back), then the square picture sits there like a sticker. Corners measured on both sprites.
    static const ImVec2 bandN[4] = { { 22, 54.5f }, { 127, 54.5f }, { 137, 88 }, { 32, 88 } };
    static const ImVec2 bandS[4] = { { 26, 60.5f }, { 157, 60.5f }, { 171, 100 }, { 38, 100 } };
    ImVec2 band[4];
    for (int i = 0; i < 4; i++)
        band[i] = c.P(lx(bandN[i].x, bandS[i].x), ly(bandN[i].y, bandS[i].y));
    c.dl->AddConvexPolyFilled(band, 4, color ? color : IM_COL32(94, 93, 94, 255));
    float pic = Lerp(72, 80 * grow, t);
    float px = lx(36, 40), py = ly(13, 14);
    c.dl->AddRectFilled(c.P(px - 3, py - 3), c.P(px + pic + 3, py + pic + 3), White);
    Picture(c, p, px, py, pic, 1);

    Style name;
    name.px = Lerp(Normal.namePx, Selected.namePx * grow, t);
    std::string label = p.name + (p.id == s.myId ? (french ? "  (vous)" : "  (you)") : "");
    float left = lx(Normal.nameX, Selected.nameX), right = lx(Normal.w-56, Selected.w-56);
    while (name.px > 26 && TextW(name,label.c_str()) > right-left) --name.px;
    c.dl->PushClipRect(c.P(left,y-5),c.P(right,y+56),true);
    Text(c, left, ly(Normal.nameY, Selected.nameY), label.c_str(), name);
    c.dl->PopClipRect();

    Style line;
    line.px = Lerp(Normal.linePx, Selected.linePx * grow, t);
    line.color = White;
    line.outline = IM_COL32(0, 0, 0, 110);
    line.outlineW = 2;
    std::string status = StatusText(s, p, french);
    if (p.wins > 0) // the session scoreboard: rounds won in this room
        status += french ? "  -  " + std::to_string(p.wins) + (p.wins == 1 ? " victoire" : " victoires") : p.wins == 1 ? "  -  1 win" : "  -  " + std::to_string(p.wins) + " wins";
    Text(c, lx(Normal.lineX, Selected.lineX), ly(Normal.lineY, Selected.lineY), status.c_str(), line);
    if (!canHover)
        hit = Hit{};
    return hit;
}

using Controls = menu::ConnectionActions;

// The game submits the common button animation before Present. Register
// this frame's bounds and focus, then use the focus that was actually drawn
// for the label. The first frame and standalone F8 use the same sprite set.
bool ActionPlate(const Ctx& c, const menu::ConnectionLayout& layout, Controls& actions,
    Controls::Slot slot, menu::Panel bounds, bool focused)
{
    const auto [x,y,w,h] = bounds;
    actions.plates[slot] = {x, y, w, focused, h};
    const auto& drawn = layout.drawn.plates[slot];
    const bool submitted = drawn.width == w && drawn.height == h && drawn.x == x && drawn.y == y;
    const bool lobby = slot >= Controls::Invite;
    const bool lit = submitted && !lobby ? drawn.focused : focused;
    if (!submitted || lobby) {
        // The lobby art is composited after the game draws the footer.
        // Reapply its live button animation above that art. Before the first
        // song, the common dialog set provides the same size pause buttons.
        auto sprite = [&](const char* pause, const char* common) {
            if (slot >= Controls::Rules) {
                if (auto* sp = sprites::Find(set::Gameplay, pause)) return sp;
            }
            return sprites::Find(set::Common, common);
        };
        auto* base = lit ? sprite("TOPMENU_BTN_ON", "MENU_BASE_SEL") : sprite("TOPMENU_BTN", "MENU_BASE");
        if (base)
            sprites::Draw(c.dl, *base, c.P(x,y), c.P(x+w,y+h));
        else
            c.dl->AddRectFilled(c.P(x,y), c.P(x+w,y+h), lit ? TealDark : White, 8*c.s);
        if (lit) {
            if (base && submitted && drawn.glow > 0)
                sprites::DrawRecolored(c.dl, *base, c.P(x,y), c.P(x+w,y+h), White, White, 0, 1, Alpha(White,drawn.glow*.25f));
            if (auto* cursor = sprite("TOPMENU_BTN_CURSOL", "MENU_BASE_CURSOL")) {
                const auto& r = drawn.cursor;
                if (submitted && r.w > 0 && r.h > 0)
                    sprites::Draw(c.dl, *cursor, c.P(r.x,r.y), c.P(r.x+r.w,r.y+r.h), Alpha(White,drawn.cursorAlpha));
                else
                    sprites::Draw(c.dl, *cursor, c.P(x-5,y-2), c.P(x+w+5,y+h+2));
            }
        }
    }
    return lit;
}

// The start button: cyan when it is the thing to press, with the game's cursor around it when hovered.
bool StartButton(const Ctx& c, float x, float y, const char* label, const char* labelSprite, bool lit, int key)
{
    Hit hit = HitTest(c, key, x, y, 530, 84);
    bool hot = hit.hovered;
    float t = Ease(key, hot);
    // Hovered: 4% bigger around its centre, with the game's cursor frame pulsing around it.
    float g = 1 + 0.04f * t, gx = x - 265 * (g - 1), gy = y - 42 * (g - 1);
    if (!Spr(c, set::SongSelect, lit ? "STARTSETTING_START_BTN_SEL" : "STARTSETTING_START_BTN", gx - (lit ? 14 : 0) * g,
        gy - (lit ? 2 : 0) * g, g)) {
        auto* plate = sprites::Find(set::MainMenu, lit ? "BASE_SEL" : "BASE");
        if (plate)
            sprites::Draw(c.dl, *plate, c.P(gx, gy), c.P(gx + 530*g, gy + 94*g));
        else
            c.dl->AddRectFilled(c.P(gx,gy), c.P(gx+530*g,gy+90*g), lit ? IM_COL32(0,179,187,255) : White, 10*c.s);
    }
    if (t > 0) {
        float pulse = 0.75f + 0.25f * std::sin((float)ImGui::GetTime() * 5);
        for (int i = 0; i < 2; i++) // twice: one pass is too faint on the cyan button
            Spr(c, set::SongSelect, "STARTSETTING_STARTBTN_CURSOL", gx - 18 * g, gy - 2 * g, g, Alpha(White, t * pulse));
    }
    if (labelSprite && Spr(c, set::SongSelect, labelSprite, x + 65, y + 10))
        return hit.clicked;
    Style st;
    st.px = 46;
    st.color = lit ? White : InkSoft;
    st.outline = lit ? TealDark : 0;
    st.outlineW = 4;
    st.weight = 2;
    while (st.px > 28 && TextW(st, label) > 445) --st.px;
    Text(c, x + (530 - TextW(st, label)) / 2, y + 16, label, st);
    return hit.clicked;
}

// ---- shared screen parts ----

// The native lobby draws the mirrored art in the game's background pass,
// before its translucent footer. Only draw it here for standalone screens
// or if the game's common background layer wasn't available this frame.
void DrawBackdrop(const Ctx& c, const menu::ConnectionLayout* lobby = nullptr)
{
    const bool native = lobby && lobby->native;
    auto* dl = c.dl;
    const auto* vp = ImGui::GetMainViewport();
    ImVec2 o = vp->Pos, e(o.x + vp->Size.x, o.y + vp->Size.y);
    if (native) e.y = c.P(0,920).y;
    if (!native || !lobby->lobbyBackdrop) {
        dl->PushClipRect(o, e, true);
        dl->AddRectFilled(o, e, IM_COL32(60, 190, 210, 255));
        if (auto* bg = sprites::Find(set::Common, "LOADING_BG_01"))
            sprites::Draw(dl, *bg, c.P(1920, 0), c.P(0, 1080));
        dl->PopClipRect();
    }
    // Fade the readability wash out before the footer so the image
    // stays continuous across the scrolling help and key prompt strips.
    const float right = o.x + vp->Size.x * .62f;
    const float fade = lobby ? c.P(0,760).y : e.y;
    const ImU32 wash = IM_COL32(230,250,252,170), clear = IM_COL32(230,250,252,0);
    dl->AddRectFilledMultiColor(o, {right,fade}, wash,clear,clear,wash);
    if (lobby)
        dl->AddRectFilledMultiColor({o.x,fade}, {right,c.P(0,920).y}, wash,clear,clear,clear);
    if (!Spr(c, set::SongSelect, "HEADER", 0, 0))
        dl->AddRectFilled(c.P(0, 0), c.P(1920, 120), IM_COL32(10, 52, 73, 218));
}

Ctx BeginScreen(const char* id, bool skipBackdrop = false)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    // Below debug windows and popups. Handle the mouse wheel in the scene.
    ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float S = std::min(vp->Size.y / 1080.0f, vp->Size.x / 1920.0f);
    // Keep the 16:9 layout centred on wider screens.
    Ctx c{ dl, ImVec2(vp->Pos.x + (vp->Size.x - 1920 * S) / 2, vp->Pos.y + (vp->Size.y - 1080 * S) / 2), S };
    if (!skipBackdrop) DrawBackdrop(c);
    return c;
}

enum class Align { Left, Center, Right };

// Anchor to the cap height. Snap each pass to full pixels so the cursor
// animation never blurs the label between two neighbouring pixels.
void MenuText(const Ctx& c, ImFont* font, float x, float y, const char* text, float height,
    Align align, ImU32 color, ImU32 outline = 0, ImU32 shadow = 0, ImU32 depth = 0)
{
    if (!font) font = FallbackFont();
    float px = std::max(1.f, std::round(height * c.s));
    ImVec2 pos = c.P(x,y);
    float width = font->CalcTextSizeA(px, FLT_MAX, 0, text).x;
    if (align == Align::Center) pos.x -= width * .5f;
    if (align == Align::Right) pos.x -= width;
    auto* cap = font->FindGlyph('M');
    float center = cap ? (cap->Y0 + cap->Y1) * .5f / font->FontSize : .5f;
    pos.x = std::round(pos.x);
    pos.y = std::round(pos.y - center * px);
    auto draw = [&](float dx, float dy, ImU32 ink) {
        c.dl->AddText(font, px, {pos.x + std::round(dx), pos.y + std::round(dy)}, ink, text);
    };
    auto stroke = [&](float dx, float dy, float radius, ImU32 ink) {
        float r = std::max(1.f, std::round(radius * c.s));
        for (int i = 0; i < 24; ++i) {
            float a = i * 3.14159265f / 12;
            draw(dx + r*std::cos(a), dy + r*std::sin(a), ink);
        }
    };
    if (depth) {
        // The menu lettering has a dark outer keyline and a solid
        // bevel that extends below the white face.
        stroke(2*c.s, 5*c.s, 6, shadow);
        stroke(0, 0, 6, shadow);
        stroke(c.s, 4*c.s, 4, depth);
    } else if (shadow) {
        draw(2*c.s, 6*c.s, shadow);
    }
    if (outline) stroke(0, 0, 4, outline);
    draw(0,0,color);
}

// ---- song card: the jacket frame, title plate and difficulty ----
void SongCard(const Ctx& c, RoomView& view)
{
    constexpr float center = 1466;
    constexpr float y = 150;
    const float jk = view.status.empty() ? 270.f : 224.f;
    const float coverX = center - jk/2;
    float k = jk / 502;
    Spr(c, set::SongSelect, "SONG_JK_SDW", coverX + 10, y + 10, k, Alpha(White, 0.8f));
    // The song's own jacket once the game has loaded it for us, else the game's NOW PRINTING placeholder.
    if (const sprites::Sprite* jacket = view.songPv >= 0 ? sprites::Jacket(view.songPv) : nullptr)
        sprites::Draw(c.dl, *jacket, c.P(coverX, y), c.P(coverX + jk, y + jk));
    else if (!Spr(c, set::SongSelect, "SONG_JK_DUMMY", coverX, y, k) && !Spr(c, set::Common, "SONG_JK_DUMMY", coverX, y, k))
        c.dl->AddRectFilled(c.P(coverX, y), c.P(coverX + jk, y + jk), IM_COL32(120, 120, 120, 255));

    // Title on the game's white menu plate, the difficulty chip on its right end.
    float py = y + jk + 16;
    constexpr float left = center - 359;
    ActionPlate(c, view.layout, view.actions, Controls::Song, {left,py,718,80}, false);
    bool song = !view.songTitle.empty();
    const char* title = song ? view.songTitle.c_str() : view.songHint.c_str();
    const float chipW = 184 * 0.9f, chipH = 52 * 0.9f, margin = (80 - chipH) / 2;
    bool chip = song && view.songDifficulty >= 0;
    float space = 705 - 50 - (chip ? chipW + margin * 2 : 30); // title room on the plate
    if (song) {
        Style st{Font::Bold,40,Ink};
        while (st.px > 24 && TextW(st,title) > space) --st.px;
        c.dl->PushClipRect(c.P(left,py), c.P(left+50+space,py+80), true);
        Text(c,left+50,py+(80-st.px)/2-3,title,st);
        c.dl->PopClipRect();
    } else {
        MenuText(c, GetFonts().menuLabel, center, py+33, title, 40, Align::Center, MenuIdle);
    }
    if (chip) {
        static const char* chips[] = { "LV_ESY", "LV_NML", "LV_HRD", "LV_EXT", "LV_EXEX" };
        // Plate: 876x98 at 0.82 -> white area ends ~705 px in, middle at 40 px; chip 184x52 at 0.9.
        Spr(c, set::SongSelect, chips[std::clamp(view.songDifficulty, 0, 4)], left + 705 - margin - chipW,
            py + 40 - chipH / 2, 0.9f);
    }
    // A highlight has no difficulty yet: list the song's charts, each in its colour.
    bool hasCharts = false;
    for (float lv : view.charts)
        hasCharts |= lv >= 0;
    if (hasCharts || (view.songDifficulty < 0 && view.songBpm > 0)) {
        static const char* short_[] = { "Easy", "Normal", "Hard", "Extreme", "Extra" };
        struct Piece { std::string text; ImU32 color; bool selected; };
        std::vector<Piece> pieces;
        for (int i = 0; i < 5; i++) {
            if (view.charts[i] < 0)
                continue;
            std::string t = short_[i];
            if (view.charts[i] > 0) {
                char lv[16];
                snprintf(lv, sizeof(lv), " %.1f", view.charts[i]);
                t += lv;
            }
            // Only the selected chart keeps its colour; the others are grey (all coloured while the selection is unknown).
            bool grey = view.selectedChart >= 0 && i != view.selectedChart;
            pieces.push_back({ t, grey ? IM_COL32(150, 152, 160, 255) : DifficultyColor(i), i == view.selectedChart });
        }
        if (view.songBpm > 0)
            pieces.push_back({ "BPM " + std::to_string(view.songBpm), White, false });
        Style d;
        d.font = Font::Bold;
        d.px = 32;
        d.outline = IM_COL32(0, 0, 0, 170);
        d.outlineW = 2;
        const float room = 705 - 60, gapW = 24;
        auto total = [&]() {
            float w = -gapW;
            for (const Piece& p : pieces)
                w += TextW(d, p.text.c_str()) + gapW;
            return w;
        };
        while (d.px > 20 && total() > room) // many charts with levels: shrink to fit the plate
            d.px -= 1;
        float cx = left + 50;
        for (const Piece& p : pieces) {
            float w = TextW(d, p.text.c_str());
            if (p.selected) { // the chart the host has selected: a tinted tab behind it
                c.dl->AddRectFilled(c.P(cx - 10, py + 98 - 4), c.P(cx + w + 10, py + 98 + d.px + 8),
                    (p.color & 0x00FFFFFF) | 0x66000000, 8 * c.s);
                c.dl->AddRect(c.P(cx - 10, py + 98 - 4), c.P(cx + w + 10, py + 98 + d.px + 8), p.color, 8 * c.s, 0, 2);
            }
            d.color = p.color;
            Text(c, cx, py + 98, p.text.c_str(), d);
            cx += w + gapW;
        }
        py += 44;
    }
    // Difficulty (in its colour), level and tempo under the plate (a picked song; a highlight has the chart row above).
    if (view.songDifficulty >= 0 && !hasCharts) {
        static const char* names[] = { "Easy", "Normal", "Hard", "Extreme", "Extra Extreme" };
        std::string info;
        if (view.songDifficulty >= 0 && view.songDifficulty < 5) {
            info = names[view.songDifficulty];
            if (view.songLevel > 0) {
                char lv[24];
                snprintf(lv, sizeof(lv), "  %.1f", view.songLevel);
                info += lv;
            }
        }
        if (view.songBpm > 0)
            info += std::string(info.empty() ? "" : "     ") + "BPM " + std::to_string(view.songBpm);
        Style d;
        d.font = Font::Bold;
        d.px = 34;
        d.color = view.songDifficulty >= 0 ? DifficultyColor(view.songDifficulty) : White;
        d.outline = IM_COL32(0, 0, 0, 170);
        d.outlineW = 2;
        Text(c, left + 50, py + 98, info.c_str(), d);
        py += 44; // the status line moves down
    }
    if (!view.status.empty()) {
        Style h;
        h.font = Font::Thin;
        h.px = 28;
        h.spacing = 1;
        h.color = view.statusTone == RoomView::Tone::Bad ? IM_COL32(255, 150, 150, 255)
            : view.statusTone == RoomView::Tone::Good ? IM_COL32(170, 255, 235, 255) : White;
        h.outline = IM_COL32(0, 0, 0, 150);
        h.outlineW = 2;
        while (h.px > 20 && TextW(h,view.status.c_str()) > 660) --h.px;
        c.dl->PushClipRect(c.P(left+40,py+100),c.P(left+718,py+144),true);
        Text(c, left + 50, py + 104, view.status.c_str(), h);
        c.dl->PopClipRect();
    }
}

void Footer(const Ctx& c, bool french, std::initializer_list<std::pair<const char*, const char*>> hints,
    bool lobby = false)
{
    if (!lobby) {
        c.dl->AddRectFilled(c.P(0,1000),c.P(1920,1080),IM_COL32(35,24,51,255));
        Spr(c, set::MainMenu, "FOOTER_BACK", 0, 1000);
    }
    // Use the active language's key legends. The three keycap pieces are
    // separate sprites so that e.g. ENTREE and ECHAP can be different widths.
    Style key{ Font::Thin, 26, IM_COL32(60,20,50,255), 0, 0, 1 };
    Style action{ Font::Bold, 30, IM_COL32(240,120,200,255), 0, 0, 1 };
    float right = lobby ? 1879.f : 1880.f, y = lobby ? 1029.f : 1028.f;
    if (lobby) key = {Font::Thin,36,IM_COL32(161,54,132,255),0,0,4};
    for (auto it = hints.end(); it != hints.begin();) {
        auto [name, label] = *--it;
        bool ok = !strcmp(name,"Enter") || !strcmp(name,"Entrée");
        bool back = !strcmp(name,"Esc");
        const auto* legend = ok ? sprites::Find(set::MainMenu,"KEYTXT_P_02")
            : back ? sprites::Find(set::Customization,"KEYTXT_P_01") : nullptr;
        if (legend) {
            right -= legend->size.x;
            const float top = y + (lobby && back ? 6 : 5);
            sprites::Draw(c.dl,*legend,c.P(right,top),c.P(right+legend->size.x,top+legend->size.y));
        } else {
            right -= TextW(action,label);
            Text(c,right,y+2,label,action);
        }
        right -= lobby ? 8 : 12;
        auto& io = ImGui::GetIO();
        bool pad = (io.BackendFlags & ImGuiBackendFlags_HasGamepad) && ImGui::GetCurrentContext()->NavInputSource == ImGuiInputSource_Gamepad;
        if (pad && (ok || back) && Spr(c,set::MainMenu,ok ? "KEYICON_P_BTN_A" : "KEYICON_P_BTN_B",right-40,y-1)) {
            right -= 40;
        } else {
            if (ok) name = french ? "ENTREE" : "ENTER";
            if (back) name = french ? "ECHAP" : "ESC";
            // The keycap sprites have one transparent pixel on each edge.
            float width = lobby ? 52.f + 16.f * float(strlen(name)) : TextW(key,name)+28;
            right -= width;
            const auto* mid = sprites::Find(set::MainMenu,"KEYBS_P_C");
            if (mid && Spr(c,set::MainMenu,"KEYBS_P_L",right,y) && Spr(c,set::MainMenu,"KEYBS_P_R",right+width-14,y))
                sprites::Draw(c.dl,*mid,c.P(right+14,y),c.P(right+width-14,y+38));
            else
                c.dl->AddRectFilled(c.P(right,y),c.P(right+width,y+38),action.color,4*c.s);
            Text(c,right+(width-TextW(key,name))/2,y+(lobby ? 3 : (38-key.px)/2),name,key);
        }
        right -= lobby ? 16 : 36;
    }
}

// A field on the game's white menu plate: small label, then the value (cyan plate + cursor while typing).
// `w` is the plate's width; its height follows the sprite (876x98). `value` null = shown, not editable.
// A hidden ImGui text box does the typing (keys, clipboard, IME, Tab to the next field); we draw the text.
struct FieldResult {
    bool enter = false;  // Enter pressed in it
    bool edited = false; // changed and left (save now)
};
int s_caret = 0; // cursor position (bytes) of the active text box, from its callback
int CaretCallback(ImGuiInputTextCallbackData* d)
{
    s_caret = d->CursorPos;
    return 0;
}
FieldResult Field(const Ctx& c, float x, float y, float w, const char* label, std::string* value, const char* shownValue,
    const char* hint, size_t maxLen, int key, bool secret = false)
{
    float k = w / 876, h = 98 * k;
    FieldResult res;
    bool focused = false, hot = false;
    if (value) {
        char buf[512];
        strncpy_s(buf, value->c_str(), _TRUNCATE);
        ImGui::SetCursorScreenPos(c.P(x, y));
        ImGui::PushID(key);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, 0);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, 0);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, 0);
        ImGui::PushStyleColor(ImGuiCol_NavHighlight, 0);
        float fontH = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, std::max(0.0f, (h * c.s - fontH) / 2)));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);
        ImGui::SetNextItemWidth(w * c.s);
        size_t room = std::min(sizeof(buf), maxLen + 1);
        auto flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways;
        if (secret) flags |= ImGuiInputTextFlags_Password;
        res.enter = ImGui::InputText("##field", buf, room, flags, CaretCallback);
        focused = ImGui::IsItemActive();
        hot = ImGui::IsItemHovered();
        res.edited = ImGui::IsItemDeactivatedAfterEdit();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(6);
        ImGui::PopID();
        *value = buf;
    }
    float t = Ease(key, hot || focused);
    if (!Spr(c, set::Common, focused ? "MENU_BASE_SEL" : "MENU_BASE", x, y, k, !value ? IM_COL32(215, 215, 220, 255) : White))
        c.dl->AddRectFilled(c.P(x,y),c.P(x+w,y+h),focused ? TealDark : IM_COL32(226,237,242,255),8*c.s);
    if (t > 0)
        Spr(c, set::Common, "MENU_BASE_CURSOL", x - 6 * k, y - 2 * k, k, Alpha(White, t * (focused ? 1.0f : 0.6f)));
    Style l;
    l.font = Font::Thin;
    l.px = 26;
    l.spacing = 1;
    l.color = focused ? White : InkSoft;
    Text(c, x + 48 * k + 10, y + (h - 26) / 2 - 2, label, l);
    std::string text = value ? *value : std::string(shownValue ? shownValue : "");
    if (secret && !text.empty()) text = "************";
    Style v;
    v.px = 32;
    v.spacing = 2;
    v.color = focused ? White : text.empty() ? MenuIdle : Ink;
    if (focused)
        v.outline = TealDark, v.outlineW = 2;
    const char* shown = text.empty() && !focused ? hint : text.c_str();
    float space = w - 48 * k - 150 - 70 * k; // up to the plate's slanted right end
    while (v.px > 22 && TextW(v, shown) > space)
        v.px -= 1, v.spacing = v.px / 16;
    const float start = x + 48*k + 150;
    float caret = 0;
    if (focused) {
        std::string before = text.substr(0, std::min<size_t>(text.size(), (size_t)std::max(0, s_caret)));
        caret = before.empty() ? 0 : TextW(v, before.c_str()) + v.spacing;
    }
    const float origin = start - std::max(0.f, caret + 6 - space);
    c.dl->PushClipRect(c.P(start-3, y), c.P(start + space, y + h), true);
    Text(c, origin, y + (h - v.px) / 2 - 3, shown, v);
    if (focused && std::fmod(ImGui::GetTime(), 1.0) < 0.55) {
        float cx = origin + caret + 2;
        c.dl->AddRectFilled(c.P(cx, y + h * 0.28f), c.P(cx + 3, y + h * 0.72f), v.color);
    }
    c.dl->PopClipRect();
    return res;
}

// The game's help window as a square card: light panel, colored strips on top and bottom (cyan or orange), a title.
using Card = menu::Panel;
Card DrawCard(const Ctx& c, float x, float y, float w, float h, bool orange, const char* title)
{
    auto stretch = [&](const char* name, float sx, float sy, float sw, float sh, ImU32 tint = White) {
        if (const sprites::Sprite* sp = sprites::Find(set::Common, name))
            sprites::Draw(c.dl, *sp, c.P(sx, sy), c.P(sx + sw, sy + sh), tint);
    };
    c.dl->AddRectFilled(c.P(x + 10, y + 12), c.P(x + w + 10, y + h + 12), IM_COL32(0, 30, 50, 60)); // soft shadow
    if (!sprites::Find(set::Common, "WIN_BASE")) {
        c.dl->AddRectFilled(c.P(x, y), c.P(x+w, y+h), IM_COL32(250, 253, 255, 248));
        c.dl->AddRectFilled(c.P(x, y), c.P(x+w, y+18), orange ? IM_COL32(255,172,26,255) : IM_COL32(0,195,195,255));
    }
    stretch("WIN_BASE", x, y, w, h, Alpha(White, 0.96f));
    stretch(orange ? "WIN_BASE_TOP_Y" : "WIN_BASE_TOP_G", x, y, w, 30);
    stretch(orange ? "WIN_BASE_BOTTOM_Y" : "WIN_BASE_BOTTOM_G", x, y + h - 38, w, 38);
    Style st;
    st.px = 44;
    st.color = Ink;
    while (st.px > 26 && TextW(st,title) > w-88) --st.px;
    c.dl->PushClipRect(c.P(x+40,y+40),c.P(x+w-40,y+124),true);
    Text(c, x + 44, y + 58, title, st);
    c.dl->PopClipRect();
    return Card{ x, y, w, h };
}

// Compact overlay controls for popups and secondary shortcuts.
bool SmallButton(const Ctx& c, float x, float y, const char* label, int key)
{
    Style st;
    st.px = 28;
    st.spacing = 1;
    const float h = 60, w = TextW(st, label) + 90;
    Hit hit = HitTest(c, key, x, y, w, h);
    bool hot = hit.hovered, clicked = hit.clicked;
    float t = Ease(key, hot);
    if (const sprites::Sprite* sp = sprites::Find(set::Common, t > 0.5f ? "MENU_BASE_SEL" : "MENU_BASE"))
        sprites::Draw(c.dl, *sp, c.P(x, y), c.P(x + w, y + h));
    else
        c.dl->AddRectFilled(c.P(x,y),c.P(x+w,y+h),t > .5f ? TealDark : IM_COL32(232,241,247,255),8*c.s);
    st.color = t > 0.5f ? White : MenuIdle;
    if (t > 0.5f)
        st.outline = TealDark, st.outlineW = 2;
    Text(c, x + 45, y + (h - 28) / 2 - 3, label, st);
    return clicked;
}

void StatusLine(const Ctx& c, float x, float y, const std::string& text, ImU32 color)
{
    if (text.empty())
        return;
    Style st;
    st.font = Font::Thin;
    st.px = 30;
    st.spacing = 1;
    st.color = color;
    c.dl->AddRectFilled(c.P(x - 24, y - 10), c.P(x + TextW(st, text.c_str()) + 24, y + 30 + 12), IM_COL32(20, 30, 50, 170), 10 * c.s);
    Text(c, x, y, text.c_str(), st);
}

// A room in the server's list: a white plate row (cyan while hovered) with name, host, players and state.
bool RoomRow(const Ctx& c, const mp::RoomInfo& r, float x, float y, float w, int key, bool fr)
{
    const float h = 74;
    Hit hit = HitTest(c, key, x, y, w, h);
    bool hot = hit.hovered;
    float t = Ease(key, hot);
    if (const sprites::Sprite* sp = sprites::Find(set::Common, t > 0.5f ? "MENU_BASE_SEL" : "MENU_BASE"))
        sprites::Draw(c.dl, *sp, c.P(x, y), c.P(x + w, y + h));
    else
        c.dl->AddRectFilled(c.P(x,y),c.P(x+w,y+h),t > .5f ? TealDark : IM_COL32(232,241,247,255),8*c.s);
    if (t > 0)
        if (const sprites::Sprite* cur = sprites::Find(set::Common, "MENU_BASE_CURSOL"))
            sprites::Draw(c.dl, *cur, c.P(x - 5, y - 2), c.P(x + w + 5, y + h + 2), Alpha(White, t));
    bool lit = t > 0.5f;
    Style name;
    name.px = 34;
    name.color = lit ? White : MenuIdle;
    if (lit)
        name.outline = TealDark, name.outlineW = 2;
    c.dl->PushClipRect(c.P(x+48,y),c.P(x+w-442,y+h),true);
    Text(c, x + 50, y + (h - 34) / 2 - 3, r.name.c_str(), name);
    c.dl->PopClipRect();
    Style info;
    info.font = Font::Thin;
    info.px = 26;
    info.spacing = 1;
    info.color = lit ? White : InkSoft;
    // Fixed columns: host, players, state (right-aligned to the plate's end).
    float ty = y + (h - 26) / 2 - 2;
    c.dl->PushClipRect(c.P(x+w-430,y),c.P(x+w-295,y+h),true);
    Text(c, x + w - 430, ty, r.host.c_str(), info);
    c.dl->PopClipRect();
    char players[16];
    snprintf(players, sizeof(players), "%d / 8", r.players);
    Text(c, x + w - 210 - TextW(info, players), ty, players, info);
    const char* state = r.playing ? (fr ? "En jeu" : "Playing") : (fr ? "Libre" : "Waiting");
    Text(c, x + w - 60 - TextW(info, state), ty, state, info);
    return hit.clicked;
}

// The song-select start window is 720x370. Its rows follow the left edge
// of the slanted frame. Keep the hit targets fixed as the cursor expands.
void PlayerWindow(const Ctx& c)
{
    if (Spr(c, set::SongSelect, "STARTSETTING_WINDOW", 0, 0)) return;
    // The F8 screen can open before the song-select set has loaded.
    auto panel = [&](float inset, ImU32 color) {
        c.dl->AddQuadFilled(c.P(4+inset,4+inset), c.P(614-inset,4+inset),
            c.P(716-inset,360-inset), c.P(106+inset,360-inset), color);
    };
    panel(0, IM_COL32(0,204,205,245));
    panel(12, IM_COL32(7,91,96,235));
}

// STARTSETTING_BASE has the value box and arrows baked into the texture.
// Use the game's plain menu plate for the player header and both actions.
void PlayerPlate(const Ctx& c, float x, float y, bool selected)
{
    if (auto* sp = sprites::Find(set::Common, selected ? "MENU_BASE_SEL" : "MENU_BASE"))
        sprites::Draw(c.dl, *sp, c.P(x,y), c.P(x+532,y+50));
    else
        c.dl->AddRectFilled(c.P(x,y),c.P(x+532,y+46),selected ? TealDark : White);
    if (selected) {
        if (auto* cursor = sprites::Find(set::Common, "MENU_BASE_CURSOL")) {
            float pulse = .8f + .2f*std::sin((float)ImGui::GetTime()*5);
            sprites::Draw(c.dl, *cursor, c.P(x-4,y-2), c.P(x+536,y+52), Alpha(White,pulse));
        }
    }
}

int MenuStep()
{
    auto repeat = [](ImGuiNavInput key) { return ImGui::IsNavInputTest(key, ImGuiInputReadMode_Repeat); };
    const float wheel = ImGui::GetIO().MouseWheel;
    if (ImGui::IsKeyPressed(VK_UP) || repeat(ImGuiNavInput_DpadUp) || repeat(ImGuiNavInput_LStickUp) || wheel > 0) return -1;
    if (ImGui::IsKeyPressed(VK_DOWN) || repeat(ImGuiNavInput_DpadDown) || repeat(ImGuiNavInput_LStickDown) || wheel < 0) return 1;
    return 0;
}

RoomAction::Kind PlayerControls(const Ctx& c, const mp::State& s, const mp::Player& p, RoomView& view)
{
    const bool fr = view.french;
    PlayerWindow(c);
    PlayerPlate(c,58,42,false);
    const char* status = StatusText(s,p,fr);
    Style info{Font::Thin,25,InkSoft,0,0,1};
    const float statusX = 560-TextW(info,status);
    Picture(c,p,88,47,34,1);
    Style name{Font::Bold,28,InkSoft,0,0,1};
    while (name.px > 20 && TextW(name,p.name.c_str()) > statusX-154) --name.px;
    c.dl->PushClipRect(c.P(132,42),c.P(statusX-18,88),true);
    Text(c,134,63-name.px/2,p.name.c_str(),name);
    c.dl->PopClipRect();
    Text(c,statusX,63-info.px/2,status,info);

    // Each opening starts on Back. Gaps, the player header and the area
    // outside the popup leave the last actionable row selected.
    const menu::Panel rows[] = {{76,102,532,50}, {96,162,532,50}, {116,222,530,84}};
    constexpr RoomAction::Kind actions[] = {RoomAction::GiveHost, RoomAction::Kick, RoomAction::DismissPlayerMenu};
    constexpr int back = 2;
    const int first = p.away ? 1 : 0;
    const bool opening = ImGui::IsWindowAppearing();
    int& selected = *ImGui::GetStateStorage()->GetIntRef(ImGui::GetID("##selection"),back);
    if (opening || selected < first) selected = back;
    const int previous = selected;
    if (!opening) {
        const int count = 3-first;
        selected = first + (selected-first+count+MenuStep())%count;
    }
    const auto delta = ImGui::GetIO().MouseDelta;
    const bool pointing = !opening && (delta.x || delta.y || ImGui::IsMouseClicked(0));
    RoomAction::Kind result = RoomAction::None;
    for (int i = first; i <= back; ++i) {
        const auto [x,y,w,h] = rows[i];
        ImGui::SetCursorScreenPos(c.P(x,y));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##playerAction",{w*c.s,h*c.s})) result = actions[i];
        if (pointing && ImGui::IsItemHovered()) selected = i;
        ImGui::PopID();
    }
    view.optionMoved = selected != previous;
    if (!opening && (ImGui::IsKeyPressed(VK_RETURN,false) ||
        ImGui::IsNavInputTest(ImGuiNavInput_Activate,ImGuiInputReadMode_Pressed)))
        result = actions[selected];

    const char* captions[] = {fr ? "Céder le salon" : "Give host", fr ? "Exclure" : "Kick"};
    for (int i = 0; i < back; ++i) {
        const auto [x,y,w,h] = rows[i];
        const bool lit = selected == i, enabled = i >= first;
        PlayerPlate(c,x,y,lit);
        Style text{Font::Bold,27,lit ? White : enabled ? MenuIdle : Alpha(MenuIdle,.6f),0,0,1.5f};
        Text(c,x+(w-TextW(text,captions[i]))/2,y+7,captions[i],text);
    }
    const bool lit = selected == back;
    if (!Spr(c,set::SongSelect,lit ? "STARTSETTING_START_BTN_SEL" : "STARTSETTING_START_BTN",
        lit ? 102.f : 116.f,lit ? 220.f : 222.f)) {
        c.dl->AddRectFilled(c.P(116,222),c.P(646,306),lit ? IM_COL32(0,191,197,255) : White);
    }
    if (lit) {
        float pulse = .85f + .15f*std::sin((float)ImGui::GetTime()*5);
        Spr(c,set::SongSelect,"STARTSETTING_STARTBTN_CURSOL",98,220,1,Alpha(White,pulse));
    }
    MenuText(c,GetFonts().menuLabel,381,258,fr ? "Retour" : "Back",48,Align::Center,lit ? White : MenuIdle,
        lit ? IM_COL32(0,155,162,255) : 0,lit ? IM_COL32(8,92,99,255) : 0,lit ? IM_COL32(0,144,151,255) : 0);
    return result;
}

void PlayerMenu(const Ctx& c, const mp::State& s, int& menuPlayer, RoomAction& action, RoomView& view)
{
    if (menuPlayer < 0) return;
    // ImGui can already have dismissed the popup during NewFrame on pad B.
    if (view.back) action = {RoomAction::DismissPlayerMenu};
    const auto mouse = ImGui::GetMousePos();
    float x = std::clamp((mouse.x-c.o.x)/c.s-54,12.f,1188.f);
    float y = std::clamp((mouse.y-c.o.y)/c.s-64,116.f,540.f);
    ImGui::SetNextWindowPos(c.P(x,y),ImGuiCond_Appearing);
    ImGui::SetNextWindowSize({720*c.s,370*c.s});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0,0));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0);
    if (ImGui::BeginPopup("##playermenu", ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const auto player = std::find_if(s.players.begin(),s.players.end(),
            [&](const mp::Player& p) { return p.id == menuPlayer; });
        if (player == s.players.end() || s.hostId != s.myId || menuPlayer == s.myId || view.back ||
            (!ImGui::IsWindowAppearing() && ImGui::IsMouseClicked(1))) {
            action = {RoomAction::DismissPlayerMenu};
        } else {
            Ctx popup{ImGui::GetWindowDrawList(), ImGui::GetWindowPos(), c.s};
            auto selected = PlayerControls(popup,s,*player,view);
            if (selected != RoomAction::None) action = {selected,menuPlayer};
        }
        if (action.kind != RoomAction::None) {
            menuPlayer = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        menuPlayer = -1;
    }
    ImGui::PopStyleVar(2);
}

} // namespace

// Build the whole duet silhouette at each depth. Both handles extend
// inside the capsules, so there is no seam or separate collar at the joint.
static void DuetIcon(const Ctx& c, float x, float y, float scale, bool selected,
    ImU32 ink, ImU32 rim, ImU32 depth, ImU32 edge)
{
    // Turn the left microphone away and tip the handles toward the viewer,
    // then roll the pair clockwise like the Customize icon.
    constexpr float roll = 18.f * IM_PI / 180.f;
    constexpr float yaw = -24.f * IM_PI / 180.f;
    constexpr float pitch = 18.f * IM_PI / 180.f;
    constexpr float camera = 180.f;
    const float cr = std::cos(roll), sr = std::sin(roll);
    const float cy = std::cos(yaw), sy = std::sin(yaw);
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    auto point = [&](float side, float a, float b, float dx = 0.f, float dy = 0.f) {
        const float px = .707107f * (a + side*b) * 1.10f; // keep the projected pair at menu width
        const float py = .707107f * (b - side*a);
        const float tx = cy*px + sy*sp*py, ty = cp*py;
        const float z = sy*px - cy*sp*py;
        const float k = camera / (camera + z);
        // Center the projected bounds. Keep the shadow parallel to the label's.
        return c.P(x + scale * ((cr*tx - sr*ty)*k - 8.f + dx),
                   y + scale * ((sr*tx + cr*ty)*k - 7.f + dy));
    };
    auto silhouette = [&](float border, float dx, float dy, ImU32 color) {
        for (float side : {-1.f,1.f}) {
            auto p = [&](float a, float b) { return point(side,a,b,dx,dy); };
            c.dl->AddQuadFilled(p(-12-border,-34),p(12+border,-34),
                p(7+border,56+border),p(-7-border,56+border),color);
            // Project the whole rim so the far capsule foreshortens with its grip.
            ImVec2 head[48];
            for (int i = 0; i < IM_ARRAYSIZE(head); ++i) {
                const float angle = 2.f * IM_PI * i / IM_ARRAYSIZE(head);
                head[i] = p((22+border)*std::cos(angle), -42+(22+border)*std::sin(angle));
            }
            c.dl->AddConvexPolyFilled(head, IM_ARRAYSIZE(head), color);
        }
    };
    if (selected) {
        silhouette(5, 2, 5, edge);
        silhouette(5, 0, 0, edge);
        silhouette(3, 1, 4, depth);
        silhouette(3, 0, 0, rim);
    }
    silhouette(0, 0, 0, ink);
    // Recessed grille slots stay inside the head and leave its outline intact.
    for (float side : {-1.f,1.f}) {
        for (int i = 0; i < 2; ++i) {
            float b = -53.f + i*7, w = 10.f + i*4;
            c.dl->AddQuadFilled(point(side,-w,b-1.75f), point(side,w,b-1.75f),
                point(side,w,b+1.75f), point(side,-w,b+1.75f), selected ? rim : White);
        }
    }
}

static void MenuPlate(const Ctx& c, float x, float y, bool active, float k)
{
    float w = 414*k, h = active ? 90 : 72*k;
    if (auto* sp = sprites::Find(set::MainMenu, active ? "BASE_SEL" : "BASE")) {
        sprites::Draw(c.dl, *sp, c.P(x-w,y-h), c.P(x+w,y+h));
    } else {
        auto layer = [&](float inset, float dy, ImU32 color) {
            float a = w-inset, b = h-inset;
            ImVec2 p[] = { c.P(x-a,y+dy-b*.36f), c.P(x-a+40,y+dy-b), c.P(x+a-25,y+dy-b),
                c.P(x+a,y+dy+b*.36f), c.P(x+a-40,y+dy+b), c.P(x-a+25,y+dy+b) };
            c.dl->AddConvexPolyFilled(p, 6, color);
        };
        layer(0, 10, Shadow);
        layer(0, 0, White);
        layer(6, 0, active ? TealDark : IM_COL32(220,222,226,255));
        layer(11, 0, active ? IM_COL32(0,195,198,255) : IM_COL32(250,250,250,255));
    }
}

static Ctx MenuCanvas()
{
    auto* vp = ImGui::GetMainViewport();
    float k = std::min(vp->Size.x/1920, vp->Size.y/1080);
    return { ImGui::GetBackgroundDrawList(),
        { vp->Pos.x+(vp->Size.x-1920*k)/2, vp->Pos.y+(vp->Size.y-1080*k)/2 }, k };
}

void DrawMultiplayerRow(const menu::Row& row, bool french, bool native)
{
    if (!(row.opacity > 0)) return;
    Ctx c = MenuCanvas();
    float x = row.x, y = row.y;
    const bool selected = row.selected;
    const float k = row.scale;
    const float iconScale = (selected ? 1.18f : 1.f) * k;
    const int glow = int(90 * std::clamp(row.highlight, 0.f, 1.f));
    const ImU32 face = selected ? White : MenuIdle;
    const ImU32 edge = IM_COL32(8, 92+glow, 99+glow, 255);
    const ImU32 depth = IM_COL32(0, 144+glow, 151+glow, 255);
    const ImU32 rim = IM_COL32(0, 155+glow, 162+glow, 255);
    auto artwork = [&]() {
        DuetIcon(c,x-302*iconScale,y-1,iconScale,selected,face,rim,depth,edge);
        MenuText(c, GetFonts().menuLabel, x-(selected ? 263.f : 210.f)*k, y-7,
            french ? "Multijoueur" : "Multiplayer", 80*k, Align::Left, face,
            selected ? rim : 0, selected ? edge : 0, selected ? depth : 0);
    };
    c.dl->PushClipRect(c.P(0,0), c.P(1920,922), true);
    if (!native) MenuPlate(c,x,y,selected,iconScale);
    int first = c.dl->VtxBuffer.Size;
    if (row.dim > 0) {
        // The exit dialog's Yes/No plates sit in front of the carousel.
        // Leave those regions to the game, including their cursor borders.
        auto band = [&](float top, float bottom, float right) {
            if (y+90 < top || y-90 > bottom) return;
            c.dl->PushClipRect(c.P(0,top), c.P(right,bottom), true);
            artwork();
            c.dl->PopClipRect();
        };
        float top = 0;
        for (const auto& answer : row.answers) {
            if (answer.bottom <= top) continue;
            if (answer.top > top) band(top,answer.top,1920);
            band(std::max(top,answer.top),answer.bottom,answer.left);
            top = answer.bottom;
        }
        if (top < 922) band(top,922,1920);
        float dim = std::clamp(row.dim, 0.f, 1.f);
        for (int i = first; i < c.dl->VtxBuffer.Size; ++i) {
            auto& color = c.dl->VtxBuffer[i].col;
            ImVec4 rgb = ImGui::ColorConvertU32ToFloat4(color);
            float light = 1 - .75f*dim;
            rgb.x *= light;
            rgb.y = rgb.y*light + .07f*dim;
            rgb.z = rgb.z*light + .05f*dim;
            color = ImGui::ColorConvertFloat4ToU32(rgb);
        }
    } else {
        artwork();
    }
    if (row.opacity < 1) {
        for (int i = first; i < c.dl->VtxBuffer.Size; ++i) {
            auto& color = c.dl->VtxBuffer[i].col;
            color = Alpha(color, row.opacity);
        }
    }
    c.dl->PopClipRect();
}

static void DrawPageTitle(const char* title, Ctx c = MenuCanvas())
{
    // Only the flat pink title field contains baked lettering. Sample its
    // blank margin from the active language's sheet. The engine still draws
    // the diagonal, help marquee, divider, lower pattern and all key prompts.
    auto* right = sprites::Find(set::MainMenu, "FOOTER_RIGHT");
    auto* font = GetFonts().menuFooter;
    if (!right || !font) return;
    auto blank = *right;
    const float du = (right->uv1.x - right->uv0.x) / 778.f;
    const float dv = (right->uv1.y - right->uv0.y) / 160.f;
    blank.uv0 = {right->uv0.x + du*194, right->uv0.y + dv*4};
    blank.uv1 = {right->uv0.x + du*197, right->uv0.y + dv*87};
    c.dl->PushClipRect(c.P(1339,924), c.P(1920,1010), true);
    sprites::Draw(c.dl, blank, c.P(1339,924), c.P(1920,1010));
    MenuText(c, font, 1884, 959, title,
        94, Align::Right, White, 0, IM_COL32(158,40,111,255));
    c.dl->PopClipRect();
}

void DrawModeTitle(bool french)
{
    DrawPageTitle(french ? "Multijoueur" : "Multiplayer");
}

ModeAction DrawModeChoice(bool french, int& selection, bool move, bool accept, bool cancel, const ModeLayout& layout)
{
    Ctx c = layout.native ? MenuCanvas() : BeginScreen("##md_modes");
    if (move) selection ^= 1;
    if (!layout.native) MenuText(c, GetFonts().menuLabel, 64, 55, french ? "Multijoueur" : "Multiplayer",
        64, Align::Left, White, 0, Shadow);
    ModeAction action = ModeAction::None;
    const auto mouse = ImGui::GetIO().MouseDelta;
    for (int i = 0; i < 2; ++i) {
        float x = layout.x[i], y = layout.y[i];
        bool hover = ImGui::IsMouseHoveringRect(c.P(x-364,y-66),c.P(x+364,y+66),false);
        if (hover && (mouse.x || mouse.y || ImGui::IsMouseClicked(0))) selection = i;
        bool selected = (layout.focused >= 0 ? layout.focused : selection) == i;
        const char* text = i ? (french ? "En ligne" : "Online") : "Local";
        // F8 outside the menu task has no game selector to borrow.
        if (!layout.native) {
            float t = Ease(401+i,selected);
            const char* base = selected ? (i ? "SELECTOR_MIX_BASE_SEL" : "SELECTOR_ARCADE_BASE_SEL") : "SELECTOR_MODE_BASE";
            if (auto* sp = sprites::Find(set::MainMenu,base)) {
                x += 38*(1-t);
                if (selected) Spr(c,set::MainMenu,"SELECTOR_MODESELECT_EFF",x-378,y-66,1,Alpha(White,t));
                Spr(c,set::MainMenu,base,x-sp->size.x/2,y-sp->size.y/2);
            } else {
                MenuPlate(c,x,y,selected,selected ? .91f : .81f);
            }
        }
        if (selected) {
            // Use the main menu's raised lettering with the colour and
            // additive animation of the selected Arcade or Mix plate.
            int glow = int(72 * std::clamp(layout.highlight[i], 0.f, 1.f));
            ImU32 edge = i ? IM_COL32(104+glow,28,76+glow,255) : IM_COL32(15,46+glow,100+glow,255);
            ImU32 depth = i ? IM_COL32(182+glow,53,126+glow,255) : IM_COL32(34,90+glow,166+glow,255);
            ImU32 rim = i ? IM_COL32(153+glow,44,106+glow,255) : IM_COL32(25,70+glow,139+glow,255);
            int first = c.dl->VtxBuffer.Size;
            MenuText(c, GetFonts().menuLabel, x, y-8, text, 80, Align::Center, White, rim, edge, depth);
            if (layout.opacity[i] < 1) {
                for (int j = first; j < c.dl->VtxBuffer.Size; ++j) {
                    auto& color = c.dl->VtxBuffer[j].col;
                    color = Alpha(color, layout.opacity[i]);
                }
            }
        } else {
            MenuText(c, GetFonts().menuLabel, x, y-6, text, 72, Align::Center, Alpha(InkSoft, layout.opacity[i]));
        }
        if ((selection == i && accept) || (hover && ImGui::IsMouseClicked(0)))
            action = i ? ModeAction::Online : ModeAction::Local;
    }
    if (cancel) action = ModeAction::Back;
    if (!layout.native) ImGui::End();
    return action;
}

static void ConnectionCard(const Ctx& c, const menu::ConnectionLayout& layout, Card card, bool gold, const char* title)
{
    if (!layout.windows) {
        DrawCard(c, card.x, card.y, card.w, card.h, gold, title);
        return;
    }
    // The game has already drawn the animated body and trim. Only the
    // multiplayer-specific caption and editable controls belong here.
    MenuText(c, GetFonts().menuLabel, card.x+46, card.y+82, title, 54, Align::Left, Ink);
}

static void EndConnection(const Ctx& c, int first, float opacity)
{
    if (opacity < 1) {
        for (int i = first; i < c.dl->VtxBuffer.Size; ++i) {
            auto& color = c.dl->VtxBuffer[i].col;
            color = Alpha(color, opacity);
        }
    }
    ImGui::End();
}

static bool MenuButton(const Ctx& c, const menu::ConnectionLayout& layout, Controls& actions,
    Controls::Slot slot, Card bounds, const char* caption, float size, bool enabled = true)
{
    const auto [x,y,w,h] = bounds;
    Hit hit = enabled ? HitTest(c, 500 + slot, x, y, w, h) : Hit{};
    const bool lit = ActionPlate(c, layout, actions, slot, bounds, hit.hovered);
    // Keep a long room name inside the angled ends, including the bevel.
    std::string shortened;
    if (slot == Controls::Rejoin) {
        auto* font = GetFonts().menuLabel;
        if (!font) font = FallbackFont();
        if (font->CalcTextSizeA(size, FLT_MAX, 0, caption).x > w-100) {
            const char* end = nullptr;
            float dots = font->CalcTextSizeA(size, FLT_MAX, 0, "...").x;
            font->CalcTextSizeA(size, w-100-dots, 0, caption, nullptr, &end);
            shortened.assign(caption, end);
            shortened += "...";
            caption = shortened.c_str();
        }
    }
    if (lit)
        MenuText(c, GetFonts().menuLabel, x+w/2, y+h*.41f, caption, size, Align::Center, White,
            IM_COL32(0,155,162,255), IM_COL32(8,92,99,255), IM_COL32(0,144,151,255));
    else
        MenuText(c, GetFonts().menuLabel, x+w/2, y+h*.41f, caption, size, Align::Center, enabled ? MenuIdle : Alpha(MenuIdle, .65f));
    return hit.clicked;
}

static bool ConnectionButton(const Ctx& c, const menu::ConnectionLayout& layout, Controls& actions,
    Controls::Slot slot, Card panel, float offset, const char* caption, bool enabled = true)
{
    const float x = panel.x + (panel.w - 780) / 2, y = panel.y + offset;
    if (!layout.native && (slot == Controls::Join || slot == Controls::Host))
        return StartButton(c, x+125, y, caption, nullptr, enabled, 500 + slot);
    const float size = slot == Controls::Join || slot == Controls::Host || slot == Controls::Save ? 60.f : 54.f;
    return MenuButton(c, layout, actions, slot, {x,y,780,90}, caption, size, enabled);
}

bool DrawAddressSetup(bool french, std::string& url, std::string& token,
    const menu::ConnectionLayout& layout, Controls& actions)
{
    actions = {};
    const char* mode = french ? "En ligne" : "Online";
    if (layout.native) DrawPageTitle(mode);
    if (layout.opacity <= 0) return false;
    Ctx c = BeginScreen("##md_address", layout.native);
    if (!layout.native) Text(c,60,30,mode,{Font::Bold,48,White});
    int first = c.dl->VtxBuffer.Size;
    ConnectionCard(c, layout, menu::AddressPanel, true, french ? "Adresse permanente" : "Permanent address");
    Field(c,420,340,1080,french ? "Adresse" : "Address",&url,nullptr,"wss://multidiva.example.com",255,450);
    Field(c,420,480,1080,french ? "Jeton" : "Token",&token,nullptr,
        french ? "Jeton du tunnel Cloudflare" : "Cloudflare tunnel token",511,451,true);
    Text(c,432,630,french ? "Ne partagez pas votre jeton. Il reste sur ce PC." : "Keep your token private. It stays on this PC.",
        {Font::Thin,32,InkSoft});
    bool done = ConnectionButton(c, layout, actions, Controls::Save, menu::AddressPanel, 480, french ? "Enregistrer" : "Save");
    if (!layout.native)
        Footer(c,french,{{"Esc",french ? "Retour" : "Back"},{"Enter",french ? "Valider" : "Select"}});
    EndConnection(c, first, layout.opacity);
    return done;
}

namespace {
constexpr ImU32 ResultInk = IM_COL32(12,54,79,255);

bool ResultSprite(const Ctx& c, const char* name, float x, float y, float w, float h)
{
    auto* sp = sprites::Find(set::Result,name);
    if (!sp) return false;
    sprites::Draw(c.dl,*sp,c.P(x,y),c.P(x+w,y+h));
    return true;
}

void ResultText(const Ctx& c, const std::string& text, float x, float cy, float width, float px,
    ImU32 color = ResultInk, bool outline = false)
{
    Style st{Font::Bold,px,color,outline ? ResultInk : 0,3,1};
    while (st.px > 18 && TextW(st,text.c_str()) > width-6) --st.px;
    c.dl->PushClipRect(c.P(x-width/2,cy-px),c.P(x+width/2,cy+px),true);
    Text(c,x-std::min(width-6,TextW(st,text.c_str()))/2,cy-st.px/2,text.c_str(),st);
    c.dl->PopClipRect();
}

// The game's completion digits have their own outlines, decimal point and percent sign.
void Completion(const Ctx& c, double value, float x, float y, float scale)
{
    char text[32];
    snprintf(text,sizeof(text),"%.2f%%",std::floor(std::clamp(value,0.,999.)*100+1e-6)/100);
    if (!sprites::Find(set::Result,"TXT_AHV_NUM_00") || !std::isfinite(value)) {
        ResultText(c,text,x,y,374*scale,70*scale,White,true);
        return;
    }
    float left = x - ((strlen(text)-2)*60.f+20+56)*scale/2;
    for (const char* p = text; *p; ++p) {
        char digit[24];
        snprintf(digit,sizeof(digit),"TXT_AHV_NUM_0%c",*p);
        const char* key = *p == '.' ? "TXT_AHV_NUM_DOT" : *p == '%' ? "TXT_AHV02" : digit;
        const float advance = (*p == '.' ? 20 : *p == '%' ? 56 : 60)*scale;
        if (auto* sp = sprites::Find(set::Result,key))
            Spr(c,set::Result,key,left+advance/2-sp->size.x*scale/2,y-sp->size.y*scale/2,scale);
        left += advance;
    }
}

void ResultNumber(const Ctx& c, int value, float x, float y, bool large = false)
{
    const std::string text = std::to_string(value);
    const auto* strip = sprites::Find(set::Result,large ? "SCO_NUM46X44" : "SCO_NUM34X32");
    const float step = std::min(large ? 46.f : 34.f,284.f/text.size());
    if (!strip || value < 0) {
        ResultText(c,text,x,y,290,step+6,White,true);
        return;
    }
    // Thirteen cells per strip, each with a one-pixel transparent gutter.
    const float du = (strip->uv1.x-strip->uv0.x)/13;
    float left = x-step*text.size()/2;
    for (char ch : text) {
        auto sprite = *strip;
        sprite.uv0.x += (ch-'0')*du;
        sprite.uv1.x = sprite.uv0.x+du;
        sprites::Draw(c.dl,sprite,c.P(left-1,y-step/2),c.P(left+step+1,y+step/2));
        left += step;
    }
}

void ResultGrade(const Ctx& c, const mp::FinalResult& r, float x, float y, float width, float height, bool fr)
{
    const char* grades[] = {"TXT_NCLR","VALUE_MSTK","VALUE_STD","VALUE_GRT","VALUE_EXT","VALUE_PFCT"};
    const char* labels[] = {"Not Clear","Cheap","Standard","Great","Excellent","Perfect"};
    int grade = r.failed || unsigned(r.grade)>5 ? 0 : r.grade;
    const bool quit = r.failed && !r.maxCombo && !r.grade;
    if (!quit) {
        if (auto* sp = sprites::Find(set::Result,grades[grade])) {
            float k = std::min({1.f,width/sp->size.x,height/sp->size.y});
            Spr(c,set::Result,grades[grade],x-sp->size.x*k/2,y-sp->size.y*k/2,k);
            return;
        }
    }
    ResultText(c,quit ? (fr ? "Abandon" : "Quit") : labels[grade],x,y,width,height*.78f,White,true);
}

void RecordBadge(const Ctx& c, float x, float cy, float width)
{
    if (!Spr(c,set::Result,"TXT_RCD",x-width/2,cy-34*width/372,width/372))
        MenuText(c,GetFonts().menuLabel,x,cy,"NEW RECORD!",width*.121f,Align::Center,
            IM_COL32(255,215,35,255),IM_COL32(206,72,0,255));
}

void ResultSong(const Ctx& c, const mp::Pick* pick, bool fr, bool accuracy)
{
    const int pv = pick ? pick->pv : -1;
    const auto art = sprites::RequestResultArt(pv);
    auto* vp = ImGui::GetMainViewport();
    c.dl->AddRectFilled(vp->Pos,{vp->Pos.x+vp->Size.x,vp->Pos.y+vp->Size.y},ResultInk);
    const auto* bg = art.background ? art.background : sprites::Find(set::Result,"SONG_BG_DUMMY");
    if (!bg) bg = art.jacket;
    if (bg) sprites::Draw(c.dl,*bg,c.P(0,0),c.P(1920,1080));
    else c.dl->AddRectFilledMultiColor(c.P(0,0),c.P(1920,1080),TealDark,IM_COL32(0,178,205,255),ResultInk,ResultInk);
    c.dl->AddRectFilledMultiColor(c.P(0,670),c.P(1920,1080),0,0,IM_COL32(0,0,0,170),IM_COL32(0,0,0,170));

    // jk_img_loop and logo_img_loop use a 90% jacket rotated seven degrees
    // around its centre, with a separate shadow, and an unrotated 70% logo.
    auto tilted = [&](const sprites::Sprite* sp, float x, float y, float alpha) {
        if (!sp) return;
        int first = c.dl->VtxBuffer.Size;
        sprites::Draw(c.dl,*sp,c.P(x-225.9f,y-225.9f),c.P(x+225.9f,y+225.9f),Alpha(White,alpha));
        const ImVec2 center = c.P(x,y);
        constexpr float angle = 7.f*IM_PI/180;
        for (int i=first; i<c.dl->VtxBuffer.Size; ++i) {
            auto& pos = c.dl->VtxBuffer[i].pos;
            float dx = pos.x-center.x, dy = pos.y-center.y;
            pos = {center.x+dx*std::cos(angle)-dy*std::sin(angle),center.y+dx*std::sin(angle)+dy*std::cos(angle)};
        }
    };
    tilted(sprites::Find(set::Result,"SONG_JK_SDW"),389,666,.5f);
    const auto* jacket = art.jacket ? art.jacket : sprites::Find(set::Result,"SONG_JK_DUMMY");
    if (!jacket) jacket = sprites::Find(set::Common,"SONG_JK_DUMMY");
    tilted(jacket,362,635,1);
    if (art.logo) sprites::Draw(c.dl,*art.logo,c.P(67,784),c.P(669,994));
    const std::string title = pick && !pick->title.empty() ? pick->title : pv >= 0 ? titles::Describe(pv) : "";
    ResultText(c,title,360,art.logo ? 1026.f : 908.f,646,art.logo ? 33.f : 48.f,White,true);

    if (!Spr(c,set::Result,"MIX_BELT_01",277,118))
        c.dl->AddRectFilled(c.P(288,122),c.P(1230,182),White);
    const char* mode = accuracy ? (fr ? "MULTI / PRÉCISION" : "MULTI / ACCURACY") : "MULTI / SCORE";
    MenuText(c,GetFonts().menuLabel,626,151,mode,48,Align::Center,IM_COL32(27,180,236,255));
    if (pick) {
        const int d = pick->edition ? 4 : std::clamp(pick->difficulty,0,4);
        const char* levels[] = {"MIX_ESY","MIX_NML","MIX_HRD","MIX_EXT","MIX_EXEXT"};
        const char* labels[] = {"EASY","NORMAL","HARD","EXTREME","EXTRA EXTREME"};
        if (!Spr(c,set::Result,levels[d],875,121)) {
            c.dl->AddRectFilled(c.P(875,122),c.P(1580,182),DifficultyColor(d));
            ResultText(c,labels[d],1228,152,650,44);
        }
    }
}

void ResultRow(const Ctx& c, int i, float y, float h)
{
    const char* key = i == 0 ? "SCOREBORD_ARCADE_01" : i%2 ? "SCOREBORD_ARCADE_02" : "SCOREBORD_ARCADE_03";
    if (!ResultSprite(c,key,685,y,1080,h))
        c.dl->AddRectFilled(c.P(685,y),c.P(1757,y+h),i%2 ? IM_COL32(212,230,231,236) : Alpha(White,.91f));
}

constexpr const char* Judgments[] = {"VALU_COOL","VALU_FINE","VALU_SAFE","VALU_SAD","VALU_WORST","VALU_COMBO"};
constexpr const char* JudgmentText[] = {"COOL","GOOD","SAFE","BAD","MISS","COMBO"};

// Keep the nine 52px rows and the total strip of win_arcard_slide.
// The native count and percentage columns become side-by-side player results.
static std::string ResultName(const mp::FinalResult& row)
{
    static const char* charts[] = {"Easy","Normal","Hard","Extreme","EX Extreme"};
    return unsigned(row.chart)<5 ? row.name+"  /  "+charts[row.chart] : row.name;
}

void CompareResults(const Ctx& c, const mp::State& s, bool fr)
{
    for (int i=0; i<9; ++i) ResultRow(c,i,381+52.f*i,52);
    if (!Spr(c,set::Result,"SCOREBORD_TOTAL_01",685,848))
        c.dl->AddRectFilled(c.P(685,849),c.P(1757,925),IM_COL32(255,222,132,235));
    ResultText(c,fr ? "Classement" : "Ranking",864,407,255,36);
    ResultText(c,fr ? "Évaluation" : "Grade",864,459,255,32);
    if (!Spr(c,set::Result,"TXT_AHV01",753,488,.8f))
        ResultText(c,fr ? "Terminé" : "Completion",864,511,255,31);
    for (int j=0; j<6; ++j) {
        float cy = 563+52.f*j;
        if (!Spr(c,set::Result,Judgments[j],753,cy-16))
            ResultText(c,JudgmentText[j],838,cy,176,32);
    }
    if (!Spr(c,set::Result,"VALU_SCORE",750,873))
        ResultText(c,"SCORE",852,889,220,43);

    for (size_t i=0; i<s.results.size(); ++i) {
        const auto& r = s.results[i];
        float x = s.results.size()==1 ? 1365.f : 1165.f+350*i;
        const auto name = "#" + std::to_string(r.place) + "  " + ResultName(r);
        ResultText(c,name,x,407,332,36,r.id == s.myId ? TealDark : ResultInk);
        ResultGrade(c,r,x,459,307,45,fr);
        Completion(c,r.completion,x-(r.completionRecord ? 77 : 0),511,r.completionRecord ? .46f : .52f);
        if (r.completionRecord) RecordBadge(c,x+88,511,150);
        const int values[] = {r.cool,r.fine,r.safe,r.sad,r.worst,r.maxCombo};
        for (int j=0; j<6; ++j) ResultNumber(c,values[j],x,563+52.f*j);
        ResultNumber(c,r.score,x,887,true);
        if (r.scoreRecord) RecordBadge(c,x,928,270);
    }
}

// Larger rooms keep everyone visible. The final row breaks down the local
// performance, or first place when spectating.
void RankedResults(const Ctx& c, const mp::State& s, bool fr)
{
    const char* labels[] = {"#",fr ? "Joueur" : "Player","Grade","Score","%","Combo"};
    const float x[] = {753,911,1150,1360,1536,1683};
    ResultRow(c,0,381,52);
    for (int j=0; j<6; ++j) ResultText(c,labels[j],x[j],407,148,30);
    const auto* detail = &s.results.front();
    float h = std::min(100.f,448.f/s.results.size()), y = 433;
    int i = 0;
    for (const auto& r : s.results) {
        ResultRow(c,++i,y,h);
        const bool self = r.id == s.myId;
        if (self) detail = &r;
        const float cy = y+h/2;
        ResultText(c,std::to_string(r.place),x[0],cy,58,33);
        ResultText(c,ResultName(r),x[1],cy,250,33,self ? TealDark : ResultInk);
        ResultGrade(c,r,x[2],cy,204,44,fr);
        ResultText(c,std::to_string(r.score),x[3],cy-(r.scoreRecord ? 10 : 0),178,31);
        Completion(c,r.completion,x[4],cy-(r.completionRecord ? 10 : 0),.40f);
        if (r.scoreRecord) RecordBadge(c,x[3],cy+14,138);
        if (r.completionRecord) RecordBadge(c,x[4],cy+14,138);
        ResultText(c,std::to_string(r.maxCombo),x[5],cy,106,30);
        y += h;
    }
    ResultRow(c,i+1,y,60);
    ResultText(c,"#"+std::to_string(detail->place),767,y+30,78,32);
    const int hits[] = {detail->cool,detail->fine,detail->safe,detail->sad,detail->worst};
    for (int j=0; j<5; ++j) {
        float l = 820+182.f*j;
        if (!ResultSprite(c,Judgments[j],l,y+17,95,26))
            ResultText(c,JudgmentText[j],l+47,y+30,99,26);
        ResultText(c,std::to_string(hits[j]),l+135,y+30,76,27);
    }
}
} // namespace

bool DrawRoundResults(const mp::State& s, bool french)
{
    Ctx c = BeginScreen("##md_results",true);
    c.dl->PushClipRect(c.P(0,0),c.P(1920,1080),true);
    ResultSong(c,s.resultPick ? &*s.resultPick : nullptr,french,s.resultAccuracy);
    if (s.results.empty()) {
        ResultText(c,french ? "Aucun résultat" : "No results",1220,540,1000,54,White,true);
    } else {
        const auto& first = s.results.front(); // server order includes accuracy mode and tie breaks
        const char* belt = first.failed ? "MIX_NCBELT_EFF_S" : "MIX_RAINBELT_EFF_S";
        if (!ResultSprite(c,belt,-48,130,2016,298))
            c.dl->AddRectFilled(c.P(0,215),c.P(1920,340),Alpha(TealDark,.85f));
        ResultText(c,"#1  "+first.name,509,272,597,66,White,true);
        ResultGrade(c,first,1077,271,482,86,french);
        if (!Spr(c,set::Result,"TXT_AHV01",1427,261,.6f))
            ResultText(c,french ? "Terminé" : "Completion",1488,278,192,32,White,true);
        Completion(c,first.completion,1689,274,.6f);
        if (s.results.size() <= 2) CompareResults(c,s,french);
        else RankedResults(c,s,french);
    }
    if (!Spr(c,set::Result,"HEADER",0,0))
        MenuText(c,GetFonts().menuLabel,50,59,french ? "RÉSULTATS" : "RESULTS",50,Align::Left,White);
    Spr(c,set::Result,"FOOTER",1526,680);
    c.dl->PopClipRect();
    bool close = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    ImGui::End();
    return close;
}

unsigned int DifficultyColor(int d)
{
    switch (d) {
    case 0: return IM_COL32(90, 200, 255, 255);  // easy: blue
    case 1: return IM_COL32(110, 225, 90, 255);  // normal: green
    case 2: return IM_COL32(255, 190, 60, 255);  // hard: orange
    case 3: return IM_COL32(255, 85, 100, 255);  // extreme: red
    case 4: return IM_COL32(205, 120, 255, 255); // extra extreme: purple
    }
    return IM_COL32(255, 255, 255, 255);
}

static void DrawCover(const Ctx& c, int pv, float x, float y, float side)
{
    Spr(c,set::SongSelect,"SONG_JK_SDW",x+10,y+10,side/502,Alpha(White,.8f));
    if (const auto* art = sprites::Jacket(pv))
        sprites::Draw(c.dl,*art,c.P(x,y),c.P(x+side,y+side));
    else if (!Spr(c,set::SongSelect,"SONG_JK_DUMMY",x,y,side/502)
             && !Spr(c,set::Common,"SONG_JK_DUMMY",x,y,side/502))
        c.dl->AddRectFilled(c.P(x,y),c.P(x+side,y+side),IM_COL32(92,105,125,255));
}

static void DrawWinnerArrow(const Ctx& c, const char* name, float cx, float cy, float fade)
{
    const auto* arrow = sprites::Find(set::SongSelect,name);
    if (!arrow || arrow->size.x <= 0 || fade <= 0) return;
    const float w = 52, h = w*arrow->size.y/arrow->size.x;
    auto draw = [&](float dx, float dy, ImU32 color) {
        sprites::Draw(c.dl,*arrow,c.P(cx+dx-w/2,cy+dy-h/2),c.P(cx+dx+w/2,cy+dy+h/2),Alpha(color,fade));
    };
    // A teal edge keeps the white sprite visible over light artwork.
    for (int i = 0; i < 8; ++i) {
        const float a = i * IM_PI/4;
        draw(3*std::cos(a),3*std::sin(a),TealDark);
    }
    draw(0,0,White);
}

static void SelectionBar(const Ctx& c, const std::string& count)
{
    if (!Spr(c,set::SongSelect,"HEADER",0,970))
        c.dl->AddRectFilled(c.P(0,970),c.P(1920,1080),IM_COL32(10,52,73,218));
    Style players{Font::Thin,34,White};
    Text(c,1860-TextW(players,count.c_str()),1006,count.c_str(),players);
}

SelectionAction DrawSelection(const mp::Selection& v, SelectionView& view)
{
    const bool fr = view.french, prepare = v.phase=="prepare", songs = v.phase=="songs";
    const bool spin = v.phase=="spin";
    const int ms = view.remaining;
    const auto timer = std::to_string((ms+999)/1000)+" s";
    const auto count = (fr ? "Joueurs  " : "Players  ")+std::to_string(v.count)+" / "+std::to_string(v.total);
    const Style heading{Font::Bold,44,White};
    SelectionAction action{};
    auto* label = GetFonts().menuLabel;
    if (prepare || songs) {
        Ctx c = MenuCanvas();
        ImGui::SetNextWindowPos(c.P(0,970));
        ImGui::SetNextWindowSize({1920*c.s,110*c.s});
        ImGui::Begin("##md_ballot",nullptr,ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
        c.dl = ImGui::GetWindowDrawList();
        c.dl->PushClipRect(c.P(0,970),c.P(1920,1080),false);
        // Composite the translucent header directly over the live selector.
        SelectionBar(c,count);
        Text(c,60,1000,timer.c_str(),heading);
        if (prepare) {
            const char* text = !view.inSelector
                ? (fr ? "Confirmez Jeu de rythme pour rejoindre la sélection." : "Confirm Rhythm Game to enter song select.")
                : (fr ? "En attente des autres joueurs..." : "Waiting for the other players...");
            ResultText(c,text,920,1022,1300,44,White);
        } else {
            // Start belongs to the game's song settings panel. This strip
            // only offers a mouse action for players who want to abstain.
            ResultText(c,view.title,650,1022,910,44,White);
            Controls controls{};
            if (MenuButton(c,{},controls,Controls::Leave,{1160,994,405,60},
                    fr ? "Sans préférence" : "No preference",39,!v.submitted))
                action.kind = SelectionAction::Pass;
        }
        c.dl->PopClipRect();
        ImGui::End();
        return action;
    }
    if (unsigned(v.winner)>=v.tickets.size()) return action;
    const auto& chosen = v.tickets[v.winner];
    Ctx c = BeginScreen("##md_draw");
    c.dl->PushClipRect(c.P(0,0),c.P(1920,1080),true);
    Text(c,60,30,spin ? (fr ? "Tirage au sort" : "Song draw")
        : (fr ? "Difficulté" : "Difficulty"),heading);
    if (spin) {
        // Every client uses the same server ticket order and finish position.
        // Decelerate for four seconds, then hold the winner for one.
        const int n = int(v.tickets.size());
        const float t = std::clamp((5000-ms)/4000.f,0.f,1.f);
        const float pos = 24 - 24*(1-t)*(1-t)*(1-t);
        const int center = int(std::floor(pos+.5f));
        const int current = (v.winner + center - 24 + 24*n) % n;
        constexpr float pitch = 526, sideCover = 344, centerCover = 502;
        for (int j=-3;j<=3;++j) {
            const auto& ticket = v.tickets[(current+j+n*4)%n];
            const float dist = center+j-pos, x = 960+dist*pitch;
            const float k = std::max(0.f,1-std::abs(dist)), side = sideCover+(centerCover-sideCover)*k;
            if (x+side/2 < 0 || x-side/2 > 1920) continue;
            const float l = x-side/2, y = 536-side/2;
            // With a single nomination the game's own Random jackets fill
            // the reel, so it doesn't show five copies of the same player.
            if (n==1 && center+j!=24) {
                char random[40];
                snprintf(random,sizeof(random),"SONG_JK_RAND_DUMMY%02d",1+(center+j+6)%6);
                if (Spr(c,set::SongSelect,random,l,y,side/502)) continue;
            }
            DrawCover(c,ticket.pv,l,y,side);
            // Follow the winning jacket into place. A fixed pair of arrows
            // would overlap the other jackets as they scroll past.
            if (center+j == 24 && dist < .25f) {
                const float fade = 1 - dist*4;
                const float gap = pitch - (centerCover+sideCover)/2;
                DrawWinnerArrow(c,"STARTSETTING_ARROW_RIGHT_SEL",l-gap/2,536,fade);
                DrawWinnerArrow(c,"STARTSETTING_ARROW_LEFT_SEL",l+side+gap/2,536,fade);
            }
        }
        ResultText(c,v.tickets[current].title,960,205,1490,54,White,true);
        ResultText(c,v.tickets[current].player,960,864,910,44,White,true);
        action.tick = center;
    } else {
        Text(c,1860-TextW(heading,timer.c_str()),30,timer.c_str(),heading);
        DrawCover(c,chosen.pv,163,208,552);
        Controls controls{};
        ActionPlate(c,{},controls,Controls::Song,{46,790,790,91},false);
        ResultText(c,chosen.title,441,830,704,45);
        int& cursor = view.cursor;
        if (unsigned(cursor)>=5 || !v.levels[cursor]) cursor = v.fallback;
        int step = MenuStep();
        if (!step) step = view.step;
        if (!v.submitted && step)
            for (int n=0;n<5;++n) {
                cursor = (cursor+step+5)%5;
                if (v.levels[cursor]) break;
            }
        const char* chips[] = {"LV_ESY","LV_NML","LV_HRD","LV_EXT","LV_EXEX"};
        const char* names[] = {"EASY","NORMAL","HARD","EXTREME","EX EXTREME"};
        const auto& io = ImGui::GetIO();
        for (int i=0;i<5;++i) {
            const float y = 199 + i*143.f;
            const bool enabled = v.levels[i]!=0;
            if (enabled && !v.submitted) {
                auto hit = HitTest(c,1700+i,916,y,862,102);
                if (hit.clicked || (hit.hovered && (io.MouseDelta.x || io.MouseDelta.y))) cursor = i;
                if (hit.clicked) action.kind = SelectionAction::Lock;
            }
            const bool lit = cursor==i;
            ActionPlate(c,{},controls,Controls::Play,{916,y,862,102},lit);
            if (!Spr(c,set::SongSelect,chips[i],990,y+17,1.15f,Alpha(White,enabled ? 1.f : .42f)))
                MenuText(c,label,1096,y+43,names[i],36,Align::Center,lit ? White : MenuIdle);
            char stars[24];
            if (v.levels[i]>0) snprintf(stars,sizeof(stars),"Lv. %.1f",v.levels[i]);
            else snprintf(stars,sizeof(stars),"%s",enabled ? "Lv. ?" : "--");
            MenuText(c,label,1610,y+43,stars,47,Align::Center,lit ? White : MenuIdle,0,lit ? TealDark : 0);
            if (i==v.fallback)
                ResultText(c,fr ? "Par défaut" : "Default",1352,y+46,212,31,lit ? White : MenuIdle);
        }
        if (!v.submitted && view.confirm) action.kind = SelectionAction::Lock;
        SelectionBar(c,count);
    }
    c.dl->PopClipRect();
    ImGui::End();
    return action;
}

static void LobbySettings(const Ctx& c, RoomView& view, RoomAction& action)
{
    const bool fr = view.french;
    const auto* vp = ImGui::GetMainViewport();
    c.dl->AddRectFilled(vp->Pos, {vp->Pos.x+vp->Size.x, vp->Pos.y+vp->Size.y}, IM_COL32(0,0,0,165));

    // The pause menu's five slots are 146 pixels apart. Guests don't
    // have a win condition control, so centre the remaining four as a group.
    const int count = view.host ? 5 : 4;
    const float top = 540 - (count-1)*73.f - 52;
    static int selected = 0, lastFrame = -1;
    const bool opening = lastFrame != ImGui::GetFrameCount()-1;
    lastFrame = ImGui::GetFrameCount();
    if (opening || selected >= count) selected = 0;
    const int previous = selected;
    const auto& io = ImGui::GetIO();
    if (!opening) {
        selected = (selected+count+MenuStep())%count;
        if (io.MouseDelta.x || io.MouseDelta.y || ImGui::IsMouseClicked(0)) {
            for (int i = 0; i < count; ++i) {
                float y = top + 146*i;
                if (ImGui::IsMouseHoveringRect(c.P(520,y), c.P(1400,y+104))) selected = i;
            }
        }
    }
    view.optionMoved = selected != previous;
    const bool accept = !opening && (ImGui::IsKeyPressed(VK_RETURN,false) ||
        ImGui::IsNavInputTest(ImGuiNavInput_Activate,ImGuiInputReadMode_Pressed));
    int row = 0;
    auto toggle = [&](Controls::Slot slot, RoomAction::Kind kind, const char* text) {
        const float y = top + 146*row;
        bool lit = selected == row++;
        ImGui::SetCursorScreenPos(c.P(520,y));
        ImGui::PushID(slot);
        if (ImGui::InvisibleButton("##option", {880*c.s,104*c.s}) || (lit && accept))
            action = {kind};
        ImGui::PopID();
        const Card bounds = lit ? Card{520,y,880,104} : Card{522,y+3,876,98};
        ActionPlate(c,view.layout,view.actions,slot,bounds,lit);
        auto* font = GetFonts().pauseLabel;
        const ImU32 shade = lit ? IM_COL32(0,116,124,100) : IM_COL32(40,40,44,50);
        MenuText(c,font,962,y+47,text,64,Align::Center,shade);
        MenuText(c,font,960,y+44,text,64,Align::Center,lit ? White : MenuIdle);
    };
    if (view.host)
        toggle(Controls::Rules, RoomAction::ToggleMode, view.accuracyMode
            ? (fr ? "Précision" : "Win by accuracy") : (fr ? "Score" : "Win by score"));
    toggle(Controls::Outfits, RoomAction::ToggleOutfits, view.ownOutfits
        ? (fr ? "Mes tenues" : "My outfits") : (fr ? "Tenues de l'hôte" : "Host's outfits"));
    toggle(Controls::Ranking, RoomAction::ToggleLeaderboard, view.showLeaderboard
        ? (fr ? "Classement activé" : "Live leaderboard on") : (fr ? "Classement désactivé" : "Live leaderboard off"));
    toggle(Controls::Gaps, RoomAction::ToggleGaps, view.showGaps
        ? (fr ? "Écarts affichés" : "Score gaps shown") : (fr ? "Écarts masqués" : "Score gaps hidden"));
    toggle(Controls::Sounds, RoomAction::ToggleBrowseSounds, view.browseSounds
        ? (fr ? "Sons activés" : "Browse sounds on") : (fr ? "Sons désactivés" : "Browse sounds off"));
}

static void LobbyPlayers(const Ctx& c, const mp::State& s, RoomView& view, int& menuPlayer)
{
    // Leave five full rows above the chat, including cursor clearance.
    constexpr float scale = .9f;
    const float step = 122*scale, first = 150, top = 130, bottom = first+step*5+12;
    Ctx list{c.dl, c.o, c.s*scale};
    static float scroll = 0, target = 0;
    if (ImGui::IsWindowAppearing()) scroll = target = 0;
    constexpr int visible = 5;
    const float height = bottom-first;
    const float maxScroll = std::max(0,int(s.players.size())-visible) * step;
    const float content = height + maxScroll;
    const bool over = !view.options && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(c.P(38,top), c.P(1022,bottom));
    if (over && ImGui::GetIO().MouseWheel != 0) {
        float wheel = ImGui::GetIO().MouseWheel;
        target -= std::copysign(std::max(1.f,std::round(std::abs(wheel))), wheel)*step;
    }
    target = std::clamp(target,0.f,maxScroll);
    scroll = std::min(maxScroll, Lerp(scroll,target,std::min(1.f,ImGui::GetIO().DeltaTime*14)));
    c.dl->PushClipRect(c.P(0,top),c.P(1022,bottom),true);
    float y = first-scroll;
    for (const auto& p : s.players) {
        // Include partial rows during motion, but leave the cursor margin
        // clear once a complete set of five bars has settled.
        if (y > first-step+1 && y < first+visible*step-1) {
            float x = 48 + (y-first)/step*28;
            Hit hit = PlayerRow(list,s,p,x/scale,y/scale,over,view.french);
            if (hit.rightClicked && s.hostId == s.myId && p.id != s.myId) {
                menuPlayer = p.id;
                ImGui::OpenPopup("##playermenu");
            }
        }
        y += step;
    }
    c.dl->PopClipRect();
    const auto* track = sprites::Find(set::SongSelect,"SCRL_BASE");
    const auto* thumb = sprites::Find(set::SongSelect,"SCRL_BAR_MASK");
    if (maxScroll > 0 && track && thumb) {
        const float k = height/track->size.y, x = 936;
        sprites::Draw(c.dl,*track,c.P(x,first),c.P(x+track->size.x*k,bottom),Alpha(White,.8f));
        const float f0 = scroll/content, f1 = (scroll+height)/content;
        auto part = *thumb;
        part.uv0.y = Lerp(thumb->uv0.y, thumb->uv1.y, f0);
        part.uv1.y = Lerp(thumb->uv0.y, thumb->uv1.y, f1);
        const float left = x+(track->size.x-thumb->size.x)*k/2;
        sprites::Draw(c.dl,part,c.P(left,first+height*f0),c.P(left+thumb->size.x*k,first+height*f1));
    }
}

// Measure with the same font and spacing as Text. Prefer a space, but
// split a long token at a complete UTF-8 character when it fills a row.
static std::vector<std::string> ChatRows(const mp::ChatLine& message, const Style& st, float width)
{
    std::string text = message.kind == mp::ChatLine::System ? "* " : message.name + ":  ";
    const size_t prefix = text.size();
    text += message.text;
    std::vector<std::string> rows;
    for (size_t start = 0; start < text.size();) {
        const char* remaining = nullptr;
        TextW(st,text.c_str()+start,width,&remaining);
        size_t end = remaining - text.c_str();
        if (end < text.size()) {
            size_t space = text.rfind(' ',end);
            if (space != std::string::npos && space > start && space >= prefix)
                end = space;
        }
        if (end == start) break; // No glyph fits in the available width.
        rows.push_back(text.substr(start,end-start));
        start = text.find_first_not_of(' ',end);
    }
    return rows;
}

static void LobbyChat(const Ctx& c, const mp::State& s, RoomView& view, RoomAction& action)
{
    auto* dl = c.dl;
    constexpr float bottom = 908.f;
    dl->AddRectFilled(c.P(40, bottom - 176), c.P(1080, bottom), IM_COL32(20, 30, 50, 150), 14 * c.s);
    Style st;
    st.font = Font::Thin;
    st.px = 28;
    st.spacing = 1;
    st.color = White;
    // Count visible rows, since a single message may occupy several.
    // The input keeps its own line below the four history rows.
    constexpr int visible = 4;
    constexpr float left = 64, right = 1056;
    static int scroll = 0;
    if (ImGui::IsWindowAppearing()) scroll = 0;
    if (!view.options && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(c.P(40,bottom-176),c.P(1080,bottom)))
        scroll = std::max(0,scroll + (int)std::round(ImGui::GetIO().MouseWheel));

    struct Row { std::string text; ImU32 color; };
    std::vector<Row> history;
    for (auto it = s.chat.rbegin(); it != s.chat.rend() && (int)history.size() < scroll+visible; ++it) {
        ImU32 color = it->kind == mp::ChatLine::System ? IM_COL32(170, 210, 230, 255)
            : it->kind == mp::ChatLine::Error ? IM_COL32(255, 150, 150, 255) : White;
        auto rows = ChatRows(*it,st,right-left);
        for (auto row = rows.rbegin(); row != rows.rend(); ++row)
            history.push_back({std::move(*row),color});
    }
    scroll = std::min(scroll,std::max(0,(int)history.size()-visible));
    dl->PushClipRect(c.P(left,bottom-176),c.P(right,bottom-46),true);
    for (int i = 0; i < visible && i+scroll < (int)history.size(); ++i) {
        const Row& row = history[i+scroll];
        st.color = row.color;
        Text(c,left,bottom-75-i*31,row.text.c_str(),st);
    }
    dl->PopClipRect();
    // T starts typing; Enter again sends (an empty line just stops typing).
    static std::string s_chat;
    static bool s_keepTyping = false; // a line was just sent: the box stays open for the next one
    if (!view.options && !ImGui::IsPopupOpen("##playermenu") && (s_keepTyping || (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed('T', false))))
        ImGui::SetKeyboardFocusHere();
    s_keepTyping = false;
    ImGui::SetCursorScreenPos(c.P(56, bottom - 50));
    ImGui::PushID(305);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, 0);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, 0);
    ImGui::PushStyleColor(ImGuiCol_Text, 0);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, 0);
    ImGui::SetNextItemWidth(1000 * c.s);
    char buf[256];
    strncpy_s(buf, s_chat.c_str(), _TRUNCATE);
    bool sent = ImGui::InputText("##chat", buf, 200, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways,
        CaretCallback);
    bool active = ImGui::IsItemActive();
    ImGui::PopStyleColor(5);
    ImGui::PopID();
    s_chat = buf;
    Style in = st;
    in.color = active ? White : IM_COL32(150, 165, 185, 255);
    std::string line = active ? "> " + s_chat : s_chat.empty() ? (view.french ? "T pour discuter" : "Press T to chat") : "> " + s_chat;
    float caret = 0;
    if (active) {
        std::string before = "> " + s_chat.substr(0, std::min<size_t>(s_chat.size(), (size_t)std::max(0, s_caret)));
        caret = TextW(in, before.c_str()) + 3;
    }
    const float origin = 64 - std::max(0.f, caret - 984);
    dl->PushClipRect(c.P(60, bottom - 50), c.P(1056, bottom), true);
    Text(c, origin, bottom - 44, line.c_str(), in);
    if (active && std::fmod(ImGui::GetTime(), 1.0) < 0.55)
        dl->AddRectFilled(c.P(origin + caret, bottom - 44), c.P(origin + caret + 2, bottom - 16), White);
    dl->PopClipRect();
    if (sent) {
        if (!s_chat.empty()) {
            action = { RoomAction::Chat, -1, s_chat };
            scroll = 0;
            s_keepTyping = true;
        }
        s_chat.clear();
    }
}

// After a round the game keeps song select active. Reuse the cached menu
// sheets in their authored order without reviving the old main-menu actors.
static void LobbyFooter(const Ctx& c, bool fr)
{
    Spr(c,set::MainMenu,"FOOTER_BACK",0,1000);
    Spr(c,set::MainMenu,"FOOTER_LEFT",0,900);
    // The main menu's help_text layer supplies this translucent band.
    // The pink diagonal on FOOTER_RIGHT masks its trailing edge.
    c.dl->AddRectFilled(c.P(0,922),c.P(1335,1000),IM_COL32(73,24,60,128));
    const char* help = menu::LobbyHelp(fr);
    const Style line{Font::Thin,36,White};
    static double start = 0;
    if (ImGui::IsWindowAppearing()) start = ImGui::GetTime();
    float offset = std::fmod(float(ImGui::GetTime()-start)*150,1250+TextW(line,help));
    c.dl->PushClipRect(c.P(0,922),c.P(1335,1000),true);
    Text(c,1250-offset,942,help,line);
    c.dl->PopClipRect();
    // The right sheet starts its divider at row 79, the left at row 100.
    // Align both at y=1000, matching the menu's settled animation.
    Spr(c,set::MainMenu,"FOOTER_RIGHT",1142,921);
    DrawPageTitle(fr ? "Salon" : "Lobby",c);
    Footer(c,fr,{{"Esc",fr ? "Retour" : "Back"},{"Enter","OK"}},true);
}

RoomAction DrawRoomScene(const mp::State& s, RoomView& view)
{
    view.actions = {};
    RoomAction action;
    const bool fr = view.french, host = s.hostId == s.myId;
    if (view.layout.native) DrawPageTitle(fr ? "Salon" : "Lobby");
    if (view.layout.opacity <= 0) return action;
    Ctx c = BeginScreen("##md_room",true);
    DrawBackdrop(c,&view.layout);
    int first = c.dl->VtxBuffer.Size;
    ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.f);
    ImGui::BeginDisabled(view.options);
    auto button = [&](Controls::Slot slot, Card bounds, const char* caption, float size, bool enabled = true) {
        return MenuButton(c, view.layout, view.actions, slot, bounds, caption, size, enabled && !view.options);
    };

    Style st;
    st.px = 44;
    st.color = White;
    const char* room = s.roomName.empty() ? (fr ? "Salon" : "Room") : s.roomName.c_str();
    char count[40];
    snprintf(count,sizeof(count),fr ? "Joueurs  %d / 8" : "Players  %d / 8",(int)s.players.size());
    Style counter;
    counter.font = Font::Thin;
    counter.px = 34;
    counter.color = White;
    float countX = (view.inviteUrl.empty() ? 1477 : 1050) - 40 - TextW(counter,count);
    while (st.px > 28 && TextW(st,room) > countX-96) --st.px;
    c.dl->PushClipRect(c.P(42,8),c.P(countX-24,104),true);
    Text(c,60,52-st.px/2,room,st);
    c.dl->PopClipRect();
    Text(c,countX,36,count,counter);
    if (!view.inviteUrl.empty()) {
        const char* label = view.inviteCopied ? (fr ? "Copié !" : "Copied!") : (fr ? "Copier le lien" : "Copy invite");
        if (button(Controls::Invite,{1050,24,405,60},label,39))
            action = {RoomAction::CopyInvite};
    }
    if (button(Controls::Leave,{1477,24,405,60},fr ? "Quitter" : "Leave",39))
        action = {RoomAction::Leave};

    static int menuPlayer = -1;
    if (ImGui::IsWindowAppearing()) menuPlayer = -1;
    LobbyPlayers(c,s,view,menuPlayer);
    SongCard(c,view);
    if (host) {
        const char* bot = view.botRunning ? (fr ? "Retirer le bot" : "Remove Miku Bot") : (fr ? "Ajouter un bot" : "Add Miku Bot");
        if (button(Controls::Bot,{1107,581,718,82},bot,50))
            action = {RoomAction::ToggleBot};
    }
    static int optionsFrame = -1;
    if (view.options) optionsFrame = ImGui::GetFrameCount();
    else if (optionsFrame == ImGui::GetFrameCount()-1) ImGui::SetKeyboardFocusHere();
    if (button(Controls::Settings,{1107,677,718,82},fr ? "Options" : "Settings",50))
        action = {RoomAction::Options};
    const mp::Player* me = nullptr;
    for (const auto& p : s.players)
        if (p.id == s.myId) me = &p;
    bool ready = me && me->ready;
    const char* play = s.voteEnabled && host ? (fr ? "Lancer la session" : "Start session")
        : view.mainMenu ? (fr ? "Jeu de rythme" : "Rhythm Game")
        : host ? (fr ? "Choisir un titre" : "Pick a song")
        : ready ? (fr ? "Annuler" : "Not ready") : (fr ? "Prêt !" : "Ready!");
    if (s.voteEnabled && !host && !view.mainMenu) play = fr ? "En attente de l'hôte" : "Waiting for host";
    if (button(Controls::Play,{1107,773,718,82},play,56,
        !s.voteEnabled || (s.roomState=="lobby" && (host || view.mainMenu))))
        action = {host || view.mainMenu ? RoomAction::PickSong : RoomAction::ToggleReady};
    if (!view.options) ImGui::SetItemDefaultFocus();
    LobbyChat(c,s,view,action);
    if (!view.options) PlayerMenu(c,s,menuPlayer,action,view);
    ImGui::EndDisabled();
    ImGui::PopStyleVar();
    if (!view.layout.native)
        LobbyFooter(c,fr);
    if (view.options) {
        action = {};
        LobbySettings(c,view,action);
    }
    EndConnection(c, first, view.layout.opacity);
    return action;
}

ConnectAction DrawConnectScene(const mp::State& s, ConnectView& v)
{
    v.actions = {};
    ConnectAction action = ConnectAction::None;
    const bool fr = v.french;
    const bool online = s.conn == mp::Conn::Online, connecting = s.conn == mp::Conn::Connecting;
    if (v.layout.native) DrawPageTitle(online ? (fr ? "Salons" : "Rooms") : v.local ? "Local" : fr ? "En ligne" : "Online");
    if (v.layout.opacity <= 0) return action;
    Ctx c = BeginScreen("##md_connect", v.layout.native);
    const bool header = !v.layout.native || Spr(c, set::SongSelect, "HEADER", 0, 0);

    // ---- header: you (picture + name), connection state on the right ----
    {
        mp::Player me;
        me.name = *v.name;
        me.steamId = v.steamId;
        c.dl->AddRectFilled(c.P(57, 17), c.P(57 + 76 + 6, 17 + 76 + 6), White);
        Picture(c, me, 60, 20, 76, 1);
        Style st;
        st.px = 44;
        st.color = White;
        if (!header) st.outline = Shadow;
        c.dl->PushClipRect(c.P(150,0),c.P(930,120),true);
        Text(c, 160, 32, v.name->empty() ? (fr ? "Votre nom" : "Your name") : v.name->c_str(), st);
        c.dl->PopClipRect();
        c.dl->PushClipRect(c.P(940,0),c.P(1920,128),true);
        st.font = Font::Thin;
        st.px = 30;
        st.spacing = 1;
        std::string state = s.reconnecting ? (fr ? "Reconnexion..." : "Connection lost, reconnecting...")
            : online ? (fr ? "Connecté à  " : "Connected to  ") + v.serverShown
            : connecting ? (fr ? "Connexion..." : "Connecting...") : (fr ? "Hors ligne" : "Not connected");
        st.color = s.reconnecting ? IM_COL32(255, 190, 90, 255)
            : online ? IM_COL32(150, 240, 230, 255) : IM_COL32(220, 225, 235, 255);
        Text(c, 1880 - TextW(st, state.c_str()), 40, state.c_str(), st);

        // Both releases, so a mismatch is easy to spot when something doesn't work.
        std::string ver = std::string("Client ") + MULTIDIVA_VERSION;
        if (online)
            ver += (fr ? "   Serveur " : "   Server ") + (s.serverVersion.empty() ? std::string("unknown (older)") : s.serverVersion);
        st.px = 24;
        st.color = IM_COL32(190, 198, 212, 255);
        Text(c, 1880 - TextW(st, ver.c_str()), 86, ver.c_str(), st);
        c.dl->PopClipRect();
    }

    int firstVertex = c.dl->VtxBuffer.Size;
    const float top = menu::JoinPanel.y, cardH = menu::JoinPanel.h;
    constexpr float shortcut = 365, primary = 470, upper = 395, lower = 500;
    auto button = [&](Controls::Slot slot, Card panel, float y, const char* caption, bool enabled = true) {
        return ConnectionButton(c, v.layout, v.actions, slot, panel, y, caption, enabled);
    };
    if (!online) {
        // ---- join: name + server, one button ----
        const Card card = menu::JoinPanel;
        const char* mode = v.local ? (fr ? "Réseau local" : "Local network") : (fr ? "En ligne" : "Online");
        ConnectionCard(c, v.layout, card, false, v.layout.native ? (fr ? "Rejoindre une partie" : "Join a game") : mode);
        FieldResult name = Field(c, card.x + 40, card.y + 150, 780, fr ? "Nom" : "Name", connecting ? nullptr : v.name, v.name->c_str(),
            fr ? "Votre nom" : "type a name", 25, 101);
        FieldResult server = Field(c, card.x + 40, card.y + 260, 780, fr ? "Serveur" : "Server", connecting ? nullptr : v.server,
            v.server->c_str(), v.local ? "192.168.1.10" : (fr ? "Adresse du serveur" : "address from the host"), 128, 102);
        if (name.edited || server.edited)
            action = ConnectAction::Save;
        if (!connecting && !v.rejoinRoom.empty()) {
            std::string label = (fr ? "Rejoindre " : "Rejoin ") + v.rejoinRoom;
            if (button(Controls::Rejoin, card, shortcut, label.c_str()))
                action = ConnectAction::Rejoin;
        }
        bool join = button(Controls::Join, card, primary, connecting ? "..." : (fr ? "Rejoindre" : "Join"), !connecting);
        if (!connecting && (join || name.enter || server.enter))
            action = ConnectAction::Connect;
    } else {
        // ---- the server's rooms: click one to join, or make a new one ----
        const Card card = menu::JoinPanel;
        ConnectionCard(c, v.layout, card, false, fr ? "Salons" : "Rooms");
        Style count;
        count.font = Font::Thin;
        count.px = 28;
        count.spacing = 1;
        count.color = InkSoft;
        char n[32];
        snprintf(n, sizeof(n), fr ? "%d" : "%d open", (int)s.rooms.size());
        Text(c, card.x + card.w - 44 - TextW(count, n), card.y + 70, n, count);
        float ry = card.y + 122;
        if (s.rooms.empty()) {
            Style st;
            st.font = Font::Thin;
            st.px = 30;
            st.spacing = 1;
            st.color = InkSoft;
            Text(c, card.x + 50, ry + 20, fr ? "Créez un salon pour inviter vos amis." : "Create a room and invite your friends.", st);
        }
        static int first = 0;
        int last = std::max(0, (int)s.rooms.size()-3);
        if (ImGui::IsMouseHoveringRect(c.P(card.x,ry),c.P(card.x+card.w,ry+270)))
            first -= (int)ImGui::GetIO().MouseWheel;
        if (last && SmallButton(c,card.x+300,card.y+50,"<",115)) first -= 3;
        if (last && SmallButton(c,card.x+440,card.y+50,">",116)) first += 3;
        first = std::clamp(first,0,last);
        int key = 120;
        for (int i=first; i<std::min(first+3,(int)s.rooms.size()); ++i) {
            const auto& r = s.rooms[i];
            if (RoomRow(c, r, card.x + 40, ry, 780, key++, fr)) {
                v.joinRoom = r.name;
                action = ConnectAction::JoinRoom;
            }
            ry += 88;
        }
        if (button(Controls::CreateRoom, card, upper, fr ? "Créer un salon" : "Create room"))
            action = ConnectAction::CreateRoom;
        if (button(Controls::Disconnect, card, lower, fr ? "Quitter" : "Disconnect"))
            action = ConnectAction::Disconnect;
    }

    // ---- host: one button, then the address to share while it runs ----
    {
        const Card card = menu::HostPanel;
        ConnectionCard(c, v.layout, card, true, fr ? "Héberger une partie" : "Host a game");
        Style st;
        st.font = Font::Thin;
        st.px = 30;
        st.spacing = 1;
        st.color = InkSoft;
        if (v.hostPhase == ConnectView::HostPhase::Ready) {
            Text(c, card.x + 50, card.y + 150, fr ? "Adresse à partager avec vos amis" : "Share this address with friends", st);
            Field(c, card.x + 40, card.y + 200, 780, fr ? "Adresse" : "Address", nullptr, v.hostUrl.c_str(), "", 0, 105);
            if (button(Controls::Copy, card, upper, v.copied ? (fr ? "Copié !" : "Copied!") : (fr ? "Copier" : "Copy")))
                action = ConnectAction::CopyAddress;
            if (button(Controls::Stop, card, lower, fr ? "Arrêter le serveur" : "Stop hosting"))
                action = ConnectAction::StopHosting;
        } else {
            if (v.hostPhase == ConnectView::HostPhase::Busy) {
                Text(c, card.x + 50, card.y + 150, v.hostMessage.c_str(), st);
            } else {
                Text(c, card.x + 50, card.y + 150, v.local
                    ? (fr ? "Créez une partie sur ce réseau." : "Host on this Wi-Fi or Ethernet network.")
                    : (fr ? "Créez un serveur avec un tunnel Cloudflare." : "Host a server with a free Cloudflare tunnel."), st);
                Text(c, card.x + 50, card.y + 192, v.local
                    ? (fr ? "Partagez votre adresse avec les autres PC." : "Share your address with the other PCs.")
                    : (fr ? "Invitez vos amis à vous rejoindre en ligne." : "Invite friends to join from anywhere."), st);
            }
            if (v.hostPhase == ConnectView::HostPhase::Failed)
                StatusLine(c, card.x + 50, card.y + 260, v.hostMessage, IM_COL32(255, 120, 120, 255));
            const char* label = v.hostPhase == ConnectView::HostPhase::Busy ? (fr ? "Démarrage..." : "Starting...")
                : fr ? "Héberger" : v.permanent ? "Host (my address)" : "Host a server";
            bool busy = v.hostPhase == ConnectView::HostPhase::Busy;
            if (!v.local && !busy && button(Controls::AddressSetup, card, shortcut,
                    fr ? "Adresse permanente..." : "Permanent address..."))
                action = ConnectAction::AddressSetup;
            if (!online && !connecting && button(Controls::Host, card, primary, label, !busy) && !busy)
                action = ConnectAction::Host;
        }
    }

    // ---- what went wrong / why we're here ----
    if (!s.connError.empty())
        StatusLine(c, 110, top + cardH + 40, s.connError, IM_COL32(255, 120, 120, 255));
    else if (!s.roomNotice.empty())
        StatusLine(c, 110, top + cardH + 40, s.roomNotice, IM_COL32(255, 200, 120, 255));
    else if (!v.notice.empty())
        StatusLine(c, 110, top + cardH + 40, v.notice, IM_COL32(255, 200, 120, 255));

    if (!v.layout.native) {
        if (online)
            Footer(c, fr, { { "Esc", fr ? "Retour" : "Back" }, { fr ? "Entrée" : "Enter", fr ? "Valider" : "Select" } });
        else
            Footer(c, fr, { { "Esc", fr ? "Retour" : "Back" }, { "Tab", fr ? "Champ suivant" : "Next field" },
                { fr ? "Entrée" : "Enter", fr ? "Valider" : "Select" } });
    }
    EndConnection(c, firstVertex, v.layout.opacity);
    return action;
}

} // namespace md::ui
