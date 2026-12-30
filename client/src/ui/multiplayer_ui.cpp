#include "multiplayer_ui.h"
#include "avatars.h"
#include "bug_report.h"
#include "game_sprites.h"
#include "glyphs.h"
#include "input_block.h"
#include "leaderboard.h"
#include "pause_hint.h"
#include "room_scene.h"
#include "overlay.h"
#include "../core/config.h"
#include "../core/log.h"
#include "../core/version.h"
#include "../game/launch.h"
#include "../game/main_menu.h"
#include "../game/memory.h"
#include "../game/pause_guard.h"
#include "../game/session.h"
#include "../game/songs.h"
#include "../game/steam.h"
#include "../game/sync_start.h"
#include "../game/titles.h"
#include "../mp/multiplayer.h"
#include "../net/host.h"
#include "../net/report.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <windows.h>
#include <cstring>
#include <imgui.h>
#include <imgui_internal.h>
#include <array>
#include <map>
#include <utility>

namespace md::ui {

static const ImVec4 Accent(0.22f, 0.77f, 0.73f, 1.0f); // Miku teal
static const ImVec4 Dim(0.62f, 0.62f, 0.66f, 1.0f);
static const ImVec4 Bad(1.0f, 0.42f, 0.42f, 1.0f);
static const ImVec4 Gold(1.0f, 0.82f, 0.30f, 1.0f);

static const char* DifficultyName(int d)
{
    static const char* names[] = { "Easy", "Normal", "Hard", "Extreme", "Ex Extreme" };
    return d >= 0 && d < 5 ? names[d] : "?";
}

static const char* GradeName(int g)
{
    static const char* names[] = { "Not Clear", "Cheap", "Standard", "Great", "Excellent", "Perfect" };
    return g >= 0 && g < 6 ? names[g] : "?";
}

// The game truncates percentages to 2 decimals instead of rounding (98.949 shows as 98.94).
static double TruncatePercent(double p)
{
    return std::floor(p * 100.0 + 1e-6) / 100.0;
}

// "Roshin Yukai (Extreme)": the server's title, else our own cache, else the PV id.
static std::string PickName(const mp::Pick& p)
{
    std::string title = !p.title.empty() ? p.title : titles::Describe(p.pv);
    return title + " (" + (p.edition ? "Extra " : "") + DifficultyName(p.difficulty) + ")";
}

// "Extreme  9.5   BPM 160" for the pick, with the difficulty's colour; the level and tempo only when the game's
// database gave a sane value (songs::Level / songs::Bpm).
static std::string PickDetail(const mp::Pick& p, ImVec4& color)
{
    int d = p.edition ? 4 : p.difficulty;
    color = ImGui::ColorConvertU32ToFloat4(DifficultyColor(d));
    std::string text = DifficultyName(d);
    float level = songs::Level(p.pv, p.difficulty, p.edition);
    if (level > 0) {
        char lv[24];
        snprintf(lv, sizeof(lv), "  %.1f", level);
        text += lv;
    }
    int bpm = songs::Bpm(p.pv);
    if (bpm > 0)
        text += "   BPM " + std::to_string(bpm);
    return text;
}

// The charts a song has, by difficulty 0..3 and the extra chart (4): -1 = none, 0 = exists (level unknown), else stars.
// Which charts exist comes from the game's song database like the "missing song" check does; levels need songs::Level.
static std::array<float, 5> SongCharts(int32_t pv)
{
    static std::map<int32_t, std::array<float, 5>> cache; // the song database doesn't change while the game runs
    auto it = cache.find(pv);
    if (it != cache.end())
        return it->second;
    std::array<float, 5> out = { -1, -1, -1, -1, -1 };
    for (int i = 0; i < 5; i++) {
        int diff = i < 4 ? i : 3, edition = i < 4 ? 0 : 1;
        if (!songs::Has(pv, diff, edition))
            continue;
        float level = songs::Level(pv, diff, edition);
        if (level == 0)
            continue; // an empty slot (the game greys it out): the song doesn't have this chart
        out[i] = level > 0 ? level : 0;
    }
    return cache[pv] = out;
}

// The song's cover (the game's own jacket, loaded on demand) as a square of `size` pixels at the cursor, or a plain
// grey square while it isn't loaded or the song isn't installed. Takes the square's place in the layout.
static void DrawJacket(int32_t pv, float size)
{
    ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + size, a.y + size);
    ImGui::Dummy(ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (const sprites::Sprite* jacket = pv >= 0 ? sprites::Jacket(pv) : nullptr)
        sprites::Draw(dl, *jacket, a, b);
    else
        dl->AddRectFilled(a, b, IM_COL32(60, 62, 70, 255), 4);
}

static void InputString(const char* label, std::string& value, size_t max)
{
    char buf[128];
    strncpy_s(buf, value.c_str(), _TRUNCATE);
    if (ImGui::InputText(label, buf, max < sizeof(buf) ? max : sizeof(buf)))
        value = buf;
}

static void DrawHostingBar();

// ---- lobby auto-fit ----
// The lobby sizes itself to its content. Items that stretch to the window's width (tables, the chat, -1
// widths) would make the measured content as wide as the window, so they are drawn inside a Stretchy scope
// that leaves them out and states what they really need instead.
namespace fit {

// Restores the window's content extent after stretching items, then adds what they need at minimum.
struct Stretchy {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImVec2 savedMax = window->DC.CursorMaxPos;
    float startY = window->DC.CursorPos.y;
    float needWidth, needHeight; // < 0: measure that axis normally
    Stretchy(float width, float height = -1) : needWidth(width), needHeight(height) {}
    ~Stretchy()
    {
        ImVec2& max = window->DC.CursorMaxPos;
        float left = window->DC.CursorStartPos.x;
        max.x = needWidth < 0 ? max.x : ImMax(savedMax.x, left + needWidth);
        max.y = needHeight < 0 ? max.y : ImMax(savedMax.y, startY + needHeight);
    }
};

// Outer size the content wants, measured at the end of the window.
ImVec2 Measure()
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    ImVec2 content(window->DC.CursorMaxPos.x - window->DC.CursorStartPos.x, window->DC.CursorMaxPos.y - window->DC.CursorStartPos.y);
    ImVec2 pad = ImGui::GetStyle().WindowPadding;
    return ImVec2(std::ceil(content.x + pad.x * 2), std::ceil(content.y + pad.y * 2 + window->TitleBarHeight()));
}

} // namespace fit

static void DrawConnect(const mp::State& s)
{
    Config& cfg = GetConfig();
    bool connecting = s.conn == mp::Conn::Connecting;
    if (connecting)
        ImGui::BeginDisabled();

    ImGui::SetNextItemWidth(320);
    InputString("Name", cfg.name, 25);
    ImGui::SetNextItemWidth(320);
    InputString("Server", cfg.server, 128);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("An IP or host name, or a full address like wss://name.trycloudflare.com");
    // A ws:// or wss:// address carries its own port.
    bool url = cfg.server.rfind("ws://", 0) == 0 || cfg.server.rfind("wss://", 0) == 0;
    if (!url) {
        ImGui::SetNextItemWidth(320);
        ImGui::InputInt("Port", &cfg.port, 0);
    }
    ImGui::SetNextItemWidth(320);
    InputString("Room", cfg.room, 33);

    if (ImGui::Button(connecting ? "Connecting..." : "Connect", ImVec2(320, 0)) && !cfg.name.empty()) {
        SaveConfig();
        mp::Connect();
    }
    if (connecting)
        ImGui::EndDisabled();

    if (!s.connError.empty())
        ImGui::TextColored(Bad, "%s", s.connError.c_str());

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(Accent, "Host a game");
    host::Status hs = host::GetStatus();
    if (hs.phase == host::Phase::Off || hs.phase == host::Phase::Failed) {
        ImGui::TextColored(Dim, "Runs a server on this PC with a free Cloudflare tunnel, so friends\n"
                                "can join from anywhere. The first time it downloads cloudflared (~60 MB).");
        if (hs.phase == host::Phase::Failed)
            ImGui::TextColored(Bad, "%s", hs.message.c_str());
        bool permanent = !cfg.tunnelToken.empty() && !cfg.tunnelUrl.empty();
        if (ImGui::Button(permanent ? "Host on my permanent address" : "Host a server", ImVec2(320, 0)) && !cfg.name.empty()) {
            SaveConfig();
            mp::HostAndConnect();
        }

        // Optional fixed address through the user's own Cloudflare tunnel.
        if (ImGui::TreeNode("Permanent address (optional, needs a Cloudflare tunnel)")) {
            ImGui::TextColored(Dim, "Without these, every hosting session gets a new random address.");
            ImGui::SetNextItemWidth(320);
            char url[256];
            strncpy_s(url, cfg.tunnelUrl.c_str(), _TRUNCATE);
            if (ImGui::InputTextWithHint("Address", "wss://multidiva.example.com", url, sizeof(url)))
                cfg.tunnelUrl = url;
            if (ImGui::IsItemDeactivatedAfterEdit())
                SaveConfig();
            ImGui::SetNextItemWidth(320);
            char token[512];
            strncpy_s(token, cfg.tunnelToken.c_str(), _TRUNCATE);
            if (ImGui::InputTextWithHint("Tunnel token", "paste from the Cloudflare dashboard", token, sizeof(token),
                    ImGuiInputTextFlags_Password))
                cfg.tunnelToken = token;
            if (ImGui::IsItemDeactivatedAfterEdit())
                SaveConfig();
            ImGui::TextColored(Dim, "The token stays on this PC (multidiva.ini). Don't share it.");
            ImGui::TreePop();
        }
    } else {
        DrawHostingBar();
    }
}

// Status of our hosted server; the public address with a Copy button once the tunnel is up.
static void DrawHostingBar()
{
    host::Status hs = host::GetStatus();
    if (hs.phase == host::Phase::Off)
        return;
    if (hs.phase == host::Phase::Ready) {
        // The address is long and only needs copying: shown on hover, so it never stretches the window.
        ImGui::TextColored(Dim, "Hosting: friends join with your invite address.");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", hs.publicUrl.c_str());
        ImGui::SameLine();
        static DWORD s_copiedAt = 0;
        if (ImGui::SmallButton(GetTickCount() - s_copiedAt < 1500 ? "Copied!" : "Copy invite")) {
            ImGui::SetClipboardText(hs.publicUrl.c_str());
            s_copiedAt = GetTickCount();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Stop hosting"))
            host::Stop();
    } else if (hs.phase == host::Phase::Failed) {
        ImGui::TextColored(Bad, "%s", hs.message.c_str());
    } else {
        ImGui::TextColored(Dim, "%s", hs.message.c_str());
        if (hs.phase == host::Phase::Downloading) {
            fit::Stretchy stretchy(240);
            ImGui::ProgressBar(hs.progress, ImVec2(-1, 0));
        }
    }
}

// A player's picture at `size`, or their initial on a colored square when they have none.
static void DrawAvatar(const mp::Player* p, const std::string& name, float size)
{
    ImVec2 a = ImGui::GetCursorScreenPos();
    ImVec2 b(a.x + size, a.y + size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (ID3D11ShaderResourceView* tex = p ? PlayerAvatar(*p) : nullptr) {
        dl->AddImageRounded((ImTextureID)tex, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, size * 0.18f);
    } else {
        dl->AddRectFilled(a, b, IM_COL32(70, 90, 110, 255), size * 0.18f);
        char initial[2] = { name.empty() ? '?' : (char)toupper((unsigned char)name[0]), 0 };
        ImVec2 sz = ImGui::CalcTextSize(initial);
        dl->AddText(ImVec2(a.x + (size - sz.x) * 0.5f, a.y + (size - sz.y) * 0.5f), IM_COL32_WHITE, initial);
    }
    ImGui::Dummy(ImVec2(size, size));
}

static const mp::Player* FindPlayer(const mp::State& s, int id)
{
    for (const mp::Player& p : s.players)
        if (p.id == id)
            return &p;
    return nullptr;
}

static void DrawPlayers(const mp::State& s)
{
    const bool roundRunning = s.roomState == "playing";
    const float avatar = ImGui::GetFrameHeight();
    const ImGuiStyle& style = ImGui::GetStyle();
    // The table stretches to the window: it needs its widest name plus the two fixed columns.
    float widest = ImGui::CalcTextSize("song in progress").x;
    for (const mp::Player& p : s.players)
        widest = ImMax(widest, ImGui::CalcTextSize((p.name + " (you)").c_str()).x);
    fit::Stretchy stretchy(avatar + style.ItemSpacing.x + widest + 100 + 120 + style.CellPadding.x * 6);
    if (!ImGui::BeginTable("players", 3, ImGuiTableFlags_RowBg))
        return;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("role", ImGuiTableColumnFlags_WidthFixed, 100);
    ImGui::TableSetupColumn("status", ImGuiTableColumnFlags_WidthFixed, 120);
    for (const mp::Player& p : s.players) {
        ImGui::PushID(p.id);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        DrawAvatar(&p, p.name, avatar);
        ImGui::SameLine();
        // The whole row is a selectable so the host can right-click anyone else.
        std::string label = p.id == s.myId ? p.name + " (you)" : p.name;
        ImGui::PushStyleColor(ImGuiCol_Text, p.id == s.myId ? Accent : ImVec4(1, 1, 1, 1));
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, 0.5f));
        ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns, ImVec2(0, avatar));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (mp::IsHost() && p.id != s.myId && ImGui::BeginPopupContextItem("player")) {
            ImGui::TextColored(Dim, "%s", p.name.c_str());
            ImGui::Separator();
            if (ImGui::MenuItem("Give host", nullptr, false, !p.away))
                mp::GiveHost(p.id);
            if (ImGui::MenuItem("Kick"))
                mp::Kick(p.id);
            ImGui::EndPopup();
        }
        if (mp::IsHost() && p.id != s.myId && ImGui::IsItemHovered() && !ImGui::IsPopupOpen("player"))
            ImGui::SetTooltip("Right-click: give host, kick");
        ImGui::TableSetColumnIndex(1);
        ImGui::AlignTextToFramePadding();
        if (p.id == s.hostId)
            ImGui::TextColored(Gold, "host");
        if (p.wins > 0) {
            if (p.id == s.hostId)
                ImGui::SameLine();
            ImGui::TextColored(Gold, p.wins == 1 ? "%d win" : "%d wins", p.wins); // rounds won in this room
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%d of %d rounds won in this room", p.wins, s.rounds);
        }
        ImGui::TableSetColumnIndex(2);
        ImGui::AlignTextToFramePadding();
        if (p.away)
            ImGui::TextColored(Gold, "reconnecting");
        else if (p.missing && !p.playing)
            ImGui::TextColored(Bad, "no song");
        else if (p.playing)
            ImGui::TextColored(Accent, "playing");
        else if (roundRunning)
            ImGui::TextColored(Dim, "song in progress"); // joined mid-round: plays the next one
        else if (p.id == s.hostId || p.ready)
            ImGui::TextColored(Accent, "ready");
        else
            ImGui::TextColored(Dim, "not ready");
        ImGui::PopID();
    }
    ImGui::EndTable();
}

static void DrawRoundStatus(const mp::State& s)
{
    if (s.startPending) {
        ImGui::TextColored(Gold, "Round starting! Go to the song select screen.");
        return;
    }
    if (s.roomState == "playing") {
        const mp::Player* me = mp::Me();
        std::string song = s.pick ? PickName(*s.pick) : "a song";
        if (me && me->playing)
            ImGui::TextColored(Accent, "Round in progress: %s", song.c_str());
        else if (me && me->missing)
            ImGui::TextColored(Bad, "The others are playing %s, which you don't have. You'll join the next round.", song.c_str());
        else
            ImGui::TextColored(Dim, "The others are playing %s: you'll join the next round.", song.c_str());
        return;
    }

    if (s.voteEnabled) {
        if (mp::IsHost()) {
            if (ImGui::Button("Start session")) mp::StartSession();
        } else ImGui::TextUnformatted("Waiting for the host to start a session.");
        return;
    }
    // What the host is looking at in song select, and who doesn't have it.
    if (s.hover >= 0) {
        // Our own song list's name, else the host's (when we don't have the song), else "PV n".
        std::string title = titles::Find(s.hover);
        if (title.empty())
            title = !s.hoverTitle.empty() ? s.hoverTitle : titles::Describe(s.hover);
        // The cover on the left, the song's lines to its right.
        DrawJacket(s.hover, ImGui::GetFrameHeightWithSpacing() * 1.5f); // half the height of its three lines
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextColored(Dim, "%s", mp::IsHost() ? "Highlighted:" : "The host is looking at:");
        ImGui::SameLine();
        ImGui::TextUnformatted(title.c_str()); // the song's title in white
        if (int bpm = songs::Bpm(s.hover); bpm > 0) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.45f, 0.45f, 0.49f, 1.0f), "  BPM %d", bpm); // greyer than the chart names
        }
        // Its charts as chips in its difficulty's colour, muted (with the level when the game's database gives it).
        // The chart the host has selected is filled; the others are faint grey (all tinted while the selection is unknown).
        static const char* names[] = { "Easy", "Normal", "Hard", "Extreme", "Extra" };
        std::array<float, 5> charts = SongCharts(s.hover);
        int selected = s.hoverDifficulty < 0 ? -1 : s.hoverEdition == 1 ? 4 : s.hoverDifficulty;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float chipH = ImGui::GetFrameHeight(), padX = style.FramePadding.x * 0.9f, round = chipH * 0.3f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < 5; i++) {
            if (charts[i] < 0)
                continue;
            char label[48];
            if (charts[i] > 0)
                snprintf(label, sizeof(label), "%s %.1f", names[i], charts[i]);
            else
                snprintf(label, sizeof(label), "%s", names[i]);
            const bool on = i == selected, unknown = selected < 0;
            ImVec4 base = ImGui::ColorConvertU32ToFloat4(DifficultyColor(i));
            const ImVec4 grey(0.55f, 0.56f, 0.60f, 1.0f);
            ImVec4 muted(base.x + (grey.x - base.x) * 0.40f, base.y + (grey.y - base.y) * 0.40f,
                base.z + (grey.z - base.z) * 0.40f, 1.0f); // pulled toward grey so the chips stay calm
            ImVec2 textSize = ImGui::CalcTextSize(label);
            ImVec2 size(textSize.x + padX * 2, chipH);
            ImVec2 at = ImGui::GetCursorScreenPos();
            ImU32 fill = on ? ImGui::GetColorU32(ImVec4(muted.x, muted.y, muted.z, 0.55f))
                : unknown ? ImGui::GetColorU32(ImVec4(muted.x, muted.y, muted.z, 0.30f))
                          : ImGui::GetColorU32(ImVec4(1, 1, 1, 0.06f));
            ImU32 ink = on ? ImGui::GetColorU32(ImVec4(1, 1, 1, 0.95f))
                : unknown ? ImGui::GetColorU32(ImVec4(muted.x * 0.4f + 0.6f, muted.y * 0.4f + 0.6f, muted.z * 0.4f + 0.6f, 1.0f))
                          : ImGui::GetColorU32(Dim);
            dl->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y), fill, round);
            if (on)
                dl->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), ImGui::GetColorU32(ImVec4(muted.x, muted.y, muted.z, 0.9f)), round, 0, 1.0f);
            dl->AddText(ImVec2(at.x + padX, at.y + (chipH - textSize.y) * 0.5f), ink, label);
            ImGui::Dummy(size);
            ImGui::SameLine(0, style.ItemSpacing.x * 0.6f);
        }
        ImGui::NewLine(); // ends the chip row
        ImGui::EndGroup();
    }
    std::string missing;
    int missingCount = 0;
    for (const mp::Player& p : s.players)
        if (p.missing) {
            missing += (missingCount++ ? ", " : "") + p.name;
        }
    if (missingCount)
        ImGui::TextColored(Bad, "%s %s this song and would sit it out.", missing.c_str(),
            missingCount == 1 ? "doesn't have" : "don't have");

    int notReady = 0;
    for (const mp::Player& p : s.players)
        if (p.BlocksStart(s.hostId))
            notReady++;

    if (mp::IsHost()) {
        if (notReady == 0)
            ImGui::TextColored(Accent, "Everyone is ready: start any song in song select to start the round.");
        else
            ImGui::TextColored(Dim, "Waiting for %d player%s to get ready.", notReady, notReady == 1 ? "" : "s");
    } else {
        const mp::Player* me = mp::Me();
        bool ready = me && me->ready;
        if (ImGui::Checkbox("Ready", &ready))
            mp::SetReady(ready);
        ImGui::SameLine();
        ImGui::TextColored(Dim, ready ? "Stay on song select: the song starts by itself." : "Tick when you're on song select; leaving it unreadies you.");
    }

    if (s.pick) {
        DrawJacket(s.pick->pv, ImGui::GetFrameHeight());
        ImGui::SameLine();
        ImGui::TextColored(Dim, "Last song: %s", PickName(*s.pick).c_str());
    }
}

static void DrawChat(const mp::State& s)
{
    // The chat takes whatever the window has left; it asks for a readable minimum.
    float inputHeight = ImGui::GetFrameHeightWithSpacing();
    fit::Stretchy stretchy(360, 140 + inputHeight);
    if (ImGui::BeginChild("chat", ImVec2(0, -inputHeight), true)) {
        for (const mp::ChatLine& line : s.chat) {
            switch (line.kind) {
            case mp::ChatLine::System: ImGui::TextColored(Dim, "* %s", line.text.c_str()); break;
            case mp::ChatLine::Error: ImGui::TextColored(Bad, "! %s", line.text.c_str()); break;
            default:
                ImGui::TextColored(Accent, "%s:", line.name.c_str());
                ImGui::SameLine();
                ImGui::TextWrapped("%s", line.text.c_str());
            }
        }
        // Stick to the bottom unless the user scrolled up.
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4)
            ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndChild();

    static char input[301];
    ImGui::SetNextItemWidth(-60);
    bool entered = ImGui::InputText("##chat", input, sizeof(input), ImGuiInputTextFlags_EnterReturnsTrue);
    // Enter closes the field; take focus back right away so several messages can be typed in a row.
    if (entered)
        ImGui::SetKeyboardFocusHere(-1);
    ImGui::SameLine();
    bool clicked = ImGui::Button("Send", ImVec2(-1, 0));
    if ((entered || clicked) && input[0]) {
        mp::SendChat(input);
        input[0] = '\0';
    }
}

// ---- the full-screen screens (F8): connect / room list, then the room (ui/room_scene) ----

static bool s_classic = false;
static bool s_modes = false, s_local = false, s_songSelectRequested = false;
static int s_choice = 0;
static std::string s_lanAddress, s_notice;
static bool s_rejoinLocal = false;
int ModeChoice() { return s_choice; }
bool ChoosingMode() { return s_modes && !s_classic; }
bool TakeSongSelectRequest() { return std::exchange(s_songSelectRequested, false); }
static bool s_fullScreen = false; // the last DrawLobby drew a full-screen screen
static int s_screenFrame = -1;    // ImGui frame it was last drawn in
static bool s_addressSetup = false, s_roomOptions = false;

menu::ConnectionPage CurrentConnectionPage()
{
    using Page = menu::ConnectionPage;
    if (s_classic || s_modes) return Page::None;
    if (s_addressSetup) return Page::Address;
    const auto& s = mp::Get();
    if (s.inRoom) return s_roomOptions ? Page::LobbyOptions : Page::Lobby;
    if (s.conn == mp::Conn::Online) return Page::Rooms;
    return s_local ? Page::Local : Page::Online;
}

void OpenMultiplayer()
{
    s_classic = s_addressSetup = s_roomOptions = false;
    s_modes = mp::Get().conn == mp::Conn::Offline && !mp::Get().reconnecting && !host::IsActive();
    s_notice.clear();
}
void SetClassicLobby(bool classic) { s_classic = classic; s_modes = false; }
bool ClassicLobby() { return s_classic; }
bool LobbyIsFullScreen() { return s_fullScreen; }

// The round's state in one line for the room screen (what the old window's DrawRoundStatus says).
static std::string RoomStatus(const mp::State& s, RoomView::Tone& tone)
{
    const bool fr = steam::French();
    tone = RoomView::Tone::Normal;
    if (s.startPending) {
        tone = RoomView::Tone::Good;
        return fr ? "Début de partie ! Passez au choix de la chanson." : "Round starting! Go to song select.";
    }
    if (s.voteEnabled && s.roomState=="lobby")
        return mp::IsHost() ? (fr ? "Chaque joueur peut proposer une chanson." : "Everyone can nominate a song.")
                            : (fr ? "La session commencera au signal de l'hôte." : "The host starts the session.");
    std::string song = s.pick ? PickName(*s.pick) : (fr ? "une chanson" : "a song");
    if (s.roomState == "playing") {
        const mp::Player* me = mp::Me();
        if (me && me->playing)
            return (fr ? "Partie en cours  " : "Round in progress  ") + song;
        tone = me && me->missing ? RoomView::Tone::Bad : RoomView::Tone::Normal;
        if (fr) return me && me->missing ? "Ce titre vous manque  " + song : "Vous rejoindrez la prochaine partie.";
        return me && me->missing ? "The others are playing " + song + ", which you don't have." :
                                   "The others are playing " + song + ": you'll join the next round.";
    }
    std::string missing;
    int missingCount = 0;
    for (const mp::Player& p : s.players)
        if (p.missing)
            missing += (missingCount++ ? ", " : "") + p.name;
    std::string title;
    if (s.hover >= 0) {
        title = titles::Find(s.hover);
        if (title.empty())
            title = !s.hoverTitle.empty() ? s.hoverTitle : titles::Describe(s.hover);
    }
    if (missingCount) {
        tone = RoomView::Tone::Bad;
        if (fr) return "Titre manquant pour " + missing;
        return missing + (missingCount == 1 ? " doesn't have " : " don't have ") + (title.empty() ? "this song" : title)
            + " and would sit it out.";
    }
    int notReady = 0;
    for (const mp::Player& p : s.players)
        if (p.BlocksStart(s.hostId))
            notReady++;
    if (mp::IsHost()) {
        if (notReady) {
            char line[96];
            snprintf(line, sizeof(line), fr ? "En attente de %d joueur%s." : "Waiting for %d player%s to get ready.", notReady, notReady == 1 ? "" : "s");
            return line;
        }
        tone = RoomView::Tone::Good;
        return fr ? "Tout le monde est prêt ! Lancez une chanson." : "Everyone is ready. Pick a song to start.";
    }
    const mp::Player* me = mp::Me();
    if (fr) return me && me->ready ? "Prêt ! Restez sur la sélection musicale." : "Sélectionnez Prêt pour participer.";
    return me && me->ready ? "Ready! Stay on song select: the song starts by itself." : "Click Ready when you're on song select.";
}

// "wss://name.example.com:443/ws" -> "name.example.com".
static std::string ShortServer(std::string url)
{
    if (size_t p = url.find("://"); p != std::string::npos)
        url.erase(0, p + 3);
    if (size_t p = url.find_first_of(":/"); p != std::string::npos)
        url.erase(p);
    return url;
}

static std::string s_tunnelUrl, s_tunnelToken;

static void DrawScreens(bool* open)
{
    const mp::State& s = mp::Get();
    Config& cfg = GetConfig();
    WantEscape();
    auto pressed = [](ImGuiNavInput key) { return ImGui::IsNavInputTest(key, ImGuiInputReadMode_Pressed); };
    bool back = EscapePressed() || menu::Tapped(9) || pressed(ImGuiNavInput_Cancel) || (ImGui::IsMouseClicked(1) && (!s.inRoom || s_roomOptions));
    bool fr = steam::French();
    if (s_modes) {
        int before = s_choice;
        bool move = menu::Tapped(3) || menu::Tapped(4) || ImGui::IsKeyPressed(VK_UP)
            || ImGui::IsKeyPressed(VK_DOWN) || ImGui::GetIO().MouseWheel != 0
            || pressed(ImGuiNavInput_DpadUp) || pressed(ImGuiNavInput_DpadDown);
        bool confirm = menu::Tapped(10) || pressed(ImGuiNavInput_Activate) || ImGui::IsKeyPressed(VK_RETURN, false);
        // The footer is visible even on the first transparent button frame.
        if (menu::ModePageVisible()) DrawModeTitle(fr);
        ModeLayout layout;
        auto first = menu::ModeRow(0), second = menu::ModeRow(1);
        // The entry can start with fully transparent AET layers. Do not
        // flash the standalone F8 screen before the first visible frame.
        if ((!first.visible || !second.visible) && menu::EnteringModes()) {
            if (back) {
                launch::PlayGameSound("se_ft_sys_cansel_01");
                *open = false;
            }
            return;
        }
        if (first.visible && second.visible) {
            layout.native = true;
            layout.x[0] = first.x;
            layout.y[0] = first.y;
            layout.x[1] = second.x;
            layout.y[1] = second.y;
            layout.opacity[0] = first.opacity;
            layout.opacity[1] = second.opacity;
            layout.highlight[0] = first.highlight;
            layout.highlight[1] = second.highlight;
            layout.focused = first.selected ? 0 : 1;
        }
        auto action = DrawModeChoice(fr, s_choice, move, confirm, back, layout);
        if (action == ModeAction::Back) {
            launch::PlayGameSound("se_ft_sys_cansel_01");
            *open = false;
        } else if (action != ModeAction::None) {
            launch::PlayGameSound("se_ft_sys_enter_01");
            s_local = action == ModeAction::Local;
            s_notice.clear();
            s_modes = false;
        } else if (before != s_choice) {
            launch::PlayGameSound("se_ft_sys_select_01");
        }
        return;
    }
    // Finish drawing this frame before changing pages. The game's window
    // and footer are already submitted, including on the Back input frame.
    bool cancel = back && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (cancel) launch::PlayGameSound("se_ft_sys_cansel_01");
    const auto layout = menu::GetConnectionLayout(CurrentConnectionPage());
    if (s_addressSetup) {
        menu::ConnectionActions actions;
        bool save = DrawAddressSetup(fr, s_tunnelUrl, s_tunnelToken, layout, actions);
        menu::SetConnectionActions(actions);
        if (cancel) {
            s_addressSetup = false;
        } else if (save) {
            cfg.tunnelUrl = s_tunnelUrl;
            cfg.tunnelToken = s_tunnelToken;
            SaveConfig();
            s_addressSetup = false;
        }
        return;
    }
    if (s.inRoom) {
        RoomView view;
        view.layout = layout;
        view.options = s_roomOptions;
        view.back = back;
        view.french = fr;
        view.mainMenu = menu::Active();
        if (!view.mainMenu) view.status = RoomStatus(s, view.statusTone);
        view.botRunning = host::BotRunning();
        view.ownOutfits = cfg.ownOutfits;
        view.showLeaderboard = cfg.showLeaderboard;
        view.showGaps = cfg.showGaps;
        view.browseSounds = cfg.browseSounds;
        view.host = mp::IsHost() && s.roomState == "lobby";
        view.accuracyMode = s.mode == "accuracy";
        // The plate follows the host's highlight in song select, else shows the last song played.
        view.songPv = s.hover >= 0 ? s.hover : s.pick ? s.pick->pv : -1;
        if (s.hover >= 0) {
            view.songTitle = titles::Find(s.hover);
            if (view.songTitle.empty())
                view.songTitle = !s.hoverTitle.empty() ? s.hoverTitle : titles::Describe(s.hover);
            view.songBpm = songs::Bpm(s.hover);
            view.charts = SongCharts(s.hover);
            if (s.hoverDifficulty >= 0) { // the chart the host has selected with left/right
                view.selectedChart = s.hoverEdition == 1 ? 4 : s.hoverDifficulty;
                view.songDifficulty = view.selectedChart; // the plate's difficulty chip follows it
                view.songLevel = std::max(view.charts[view.selectedChart], -1.0f);
            }
        } else if (s.pick) {
            view.songTitle = !s.pick->title.empty() ? s.pick->title : titles::Describe(s.pick->pv);
            view.songDifficulty = s.pick->edition ? 4 : s.pick->difficulty;
            view.songLevel = songs::Level(s.pick->pv, s.pick->difficulty, s.pick->edition);
            view.songBpm = songs::Bpm(s.pick->pv);
        } else {
            view.songHint = s.voteEnabled ? (fr ? "Choix collectif" : "Group song selection")
                : mp::IsHost() ? (fr ? "Choisissez une chanson" : "Open song select to pick a song")
                : (fr ? "Choix de la chanson en cours..." : "The host is picking a song...");
        }
        static DWORD s_inviteCopiedAt = 0;
        host::Status hs = host::GetStatus();
        if (hs.phase == host::Phase::Ready)
            view.inviteUrl = hs.publicUrl;
        view.inviteCopied = GetTickCount() - s_inviteCopiedAt < 1500;
        RoomAction a = DrawRoomScene(s, view);
        menu::SetConnectionActions(view.actions);
        if (a.kind == RoomAction::DismissPlayerMenu) {
            if (!cancel) launch::PlayGameSound("se_ft_sys_cansel_01");
            return;
        }
        if (cancel) {
            if (s_roomOptions) s_roomOptions = false;
            else *open = false;
            return;
        }
        if (a.kind != RoomAction::None && a.kind != RoomAction::Chat)
            launch::PlayGameSound("se_ft_sys_enter_01");
        else if (view.optionMoved)
            launch::PlayGameSound("se_ft_sys_select_01");
        switch (a.kind) {
        case RoomAction::Options:
            s_roomOptions = !s_roomOptions;
            break;
        case RoomAction::ToggleReady:
            if (const mp::Player* me = mp::Me())
                mp::SetReady(!me->ready);
            break;
        case RoomAction::PickSong:
            if (s.voteEnabled && mp::IsHost()) {
                mp::StartSession();
                break;
            }
            if (view.mainMenu) {
                menu::ReturnToRhythm();
                s_songSelectRequested = !mp::IsHost();
            }
            *open = false;
            break;
        case RoomAction::Leave:
            mp::LeaveRoom();
            break;
        case RoomAction::GiveHost:
            mp::GiveHost(a.player);
            break;
        case RoomAction::Kick:
            mp::Kick(a.player);
            break;
        case RoomAction::Chat:
            mp::SendChat(a.text);
            break;
        case RoomAction::ToggleBot:
            if (host::BotRunning())
                host::StopBot();
            else
                host::StartBot(mp::ServerUrl(), s.roomName);
            break;
        case RoomAction::CopyInvite:
            ImGui::SetClipboardText(view.inviteUrl.c_str());
            s_inviteCopiedAt = GetTickCount();
            break;
        case RoomAction::ToggleLeaderboard:
            cfg.showLeaderboard = !cfg.showLeaderboard;
            SaveConfig();
            break;
        case RoomAction::ToggleGaps:
            cfg.showGaps = !cfg.showGaps;
            SaveConfig();
            break;
        case RoomAction::ToggleMode:
            mp::SetMode(s.mode == "accuracy" ? "score" : "accuracy");
            break;
        case RoomAction::ToggleBrowseSounds:
            cfg.browseSounds = !cfg.browseSounds;
            SaveConfig();
            break;
        case RoomAction::ToggleOutfits:
            cfg.ownOutfits = !cfg.ownOutfits;
            SaveConfig();
            break;
        case RoomAction::None:
            break;
        }
        return;
    }

    s_roomOptions = false;
    static DWORD s_copiedAt = 0;
    ConnectView v;
    v.layout = layout;
    v.name = &cfg.name;
    v.local = s_local;
    v.french = fr;
    v.server = s_local ? &s_lanAddress : &cfg.server;
    v.steamId = steam::MySteamId();
    host::Status hs = host::GetStatus();
    // Hosting, we're connected to our own server locally: show the address friends use instead.
    v.serverShown = ShortServer(hs.phase == host::Phase::Ready ? hs.publicUrl : mp::ServerUrl());
    v.hostPhase = hs.phase == host::Phase::Off ? ConnectView::HostPhase::Off
        : hs.phase == host::Phase::Ready     ? ConnectView::HostPhase::Ready
        : hs.phase == host::Phase::Failed    ? ConnectView::HostPhase::Failed
                                             : ConnectView::HostPhase::Busy;
    v.hostMessage = hs.message;
    if (hs.phase == host::Phase::Downloading) {
        char pct[48];
        snprintf(pct, sizeof(pct), "  (%d%%)", (int)(hs.progress * 100));
        v.hostMessage += pct;
    }
    v.hostUrl = hs.publicUrl;
    v.permanent = !s_local && !cfg.tunnelToken.empty() && !cfg.tunnelUrl.empty();
    v.copied = GetTickCount() - s_copiedAt < 1500;
    v.notice = s_notice;
    if (s_local == s_rejoinLocal) v.rejoinRoom = s.rejoinRoom;

    auto action = DrawConnectScene(s, v);
    menu::SetConnectionActions(v.actions);
    if (cancel) {
        if (s.conn == mp::Conn::Offline && !s.reconnecting && !host::IsActive())
            s_modes = true;
        else
            *open = false;
        return;
    }
    if (action != ConnectAction::None && action != ConnectAction::Save)
        launch::PlayGameSound("se_ft_sys_enter_01");
    switch (action) {
    case ConnectAction::Save:
        SaveConfig();
        break;
    case ConnectAction::Connect:
        if (cfg.name.empty() || v.server->empty()) {
            s_notice = cfg.name.empty() ? (fr ? "Entrez votre nom." : "Type a name first.")
                : (fr ? "Entrez l'adresse du serveur." : "Type the server address the host gave you.");
            break;
        }
        s_notice.clear();
        SaveConfig();
        if (s_local && !mp::ConnectLocal(*v.server)) {
            s_notice = fr ? "Entrez une adresse IPv4 privée." : "Enter a private IPv4 address or LAN invite.";
            break;
        }
        if (!s_local) mp::Connect("");
        s_rejoinLocal = s_local;
        break;
    case ConnectAction::JoinRoom:
        mp::JoinRoom(v.joinRoom);
        break;
    case ConnectAction::CreateRoom: {
        // "<name>'s room", numbered if that's taken.
        std::string base = fr ? "Salon de " + cfg.name : cfg.name + "'s room", name = base;
        auto taken = [&](const std::string& n) {
            for (const mp::RoomInfo& r : s.rooms)
                if (_stricmp(r.name.c_str(), n.c_str()) == 0)
                    return true;
            return false;
        };
        for (int i = 2; taken(name); i++)
            name = base + " " + std::to_string(i);
        mp::JoinRoom(name);
        break;
    }
    case ConnectAction::Disconnect:
        mp::Disconnect();
        break;
    case ConnectAction::Host:
        if (cfg.name.empty()) {
            s_notice = fr ? "Entrez votre nom." : "Type a name first.";
            break;
        }
        s_notice.clear();
        SaveConfig();
        s_rejoinLocal = s_local;
        mp::HostAndConnect("", s_local);
        break;
    case ConnectAction::StopHosting:
        mp::Disconnect();
        host::Stop();
        break;
    case ConnectAction::CopyAddress:
        ImGui::SetClipboardText(hs.publicUrl.c_str());
        s_copiedAt = GetTickCount();
        break;
    case ConnectAction::Rejoin:
        s_notice.clear();
        mp::Rejoin();
        break;
    case ConnectAction::AddressSetup:
        s_tunnelUrl = cfg.tunnelUrl;
        s_tunnelToken = cfg.tunnelToken;
        s_addressSetup = true;
        break;
    case ConnectAction::None:
        break;
    }
}

void DrawLobby(bool* open)
{
    s_fullScreen = !s_classic;
    if (!s_classic) {
        s_screenFrame = ImGui::GetFrameCount();
        DrawScreens(open);
        return;
    }
    const mp::State& s = mp::Get();
    ImGui::SetNextWindowSize(ImVec2(460, 560), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60, 120), ImGuiCond_FirstUseEver);

    // Fit to the content whenever what it needs changes (a new screen, hosting started, a long name...).
    // In between, a size the user dragged to stays. In a room the chat soaks up extra height, so the
    // window only grows taller there, never shrinks.
    // While the game is minimized (alt-tab) the screen size reads tiny: never fit to that, and fit again
    // once the screen is back to its real size.
    static ImVec2 s_wanted(0, 0), s_applied(0, 0), s_appliedScreen(0, 0);
    const ImVec2 screen = ImGui::GetMainViewport()->Size;
    bool screenOk = screen.x >= 640 && screen.y >= 480;
    bool changed = std::fabs(s_wanted.x - s_applied.x) > 2 || std::fabs(s_wanted.y - s_applied.y) > 2
        || screen.x != s_appliedScreen.x || screen.y != s_appliedScreen.y;
    if (const ImGuiWindow* w = ImGui::FindWindowByName("MultiDiva2 (F8)"); w && screenOk && changed && s_wanted.x > 0) {
        float height = s.inRoom ? ImMax(w->Size.y, s_wanted.y) : s_wanted.y;
        ImGui::SetNextWindowSize(ImVec2(ImMin(s_wanted.x, screen.x - 20), ImMin(height, screen.y - 20)));
        s_applied = s_wanted;
        s_appliedScreen = screen;
    }
    if (!ImGui::Begin("MultiDiva2 (F8)", open)) {
        ImGui::End();
        return;
    }

    if (s.conn != mp::Conn::Online) {
        DrawConnect(s);
    } else if (!s.inRoom) {
        ImGui::Text("Connected as %s", GetConfig().name.c_str());
        ImGui::TextColored(Dim, "Client %s   Server %s", MULTIDIVA_VERSION,
            s.serverVersion.empty() ? "unknown (older)" : s.serverVersion.c_str());
        if (!s.roomNotice.empty())
            ImGui::TextColored(Bad, "%s", s.roomNotice.c_str());
        Config& cfg = GetConfig();
        ImGui::SetNextItemWidth(220);
        InputString("Room", cfg.room, 33);
        if (ImGui::Button("Join room") && !cfg.room.empty()) {
            SaveConfig();
            mp::JoinRoom(cfg.room);
        }
        ImGui::SameLine();
        if (ImGui::Button("Disconnect"))
            mp::Disconnect();
    } else {
        DrawHostingBar();
        std::string room = "Room: " + s.roomName;
        ImGui::TextColored(Accent, "%s", room.c_str());
        // Right-align the two buttons (they need the room name's width plus their own).
        const ImGuiStyle& style = ImGui::GetStyle();
        float buttons = ImGui::CalcTextSize("Leave").x + ImGui::CalcTextSize("Disconnect").x
            + style.FramePadding.x * 4 + style.ItemSpacing.x;
        float textW = ImGui::CalcTextSize(room.c_str()).x + style.ItemSpacing.x * 3;
        {
            fit::Stretchy stretchy(textW + buttons);
            ImGui::SameLine(ImMax(ImGui::GetWindowContentRegionMax().x - buttons, ImGui::GetCursorStartPos().x + textW));
            if (ImGui::SmallButton("Leave"))
                mp::LeaveRoom();
            ImGui::SameLine();
            if (ImGui::SmallButton("Disconnect"))
                mp::Disconnect();
        }
        if (s.reconnecting)
            ImGui::TextColored(Gold, "Connection lost, reconnecting...");
        ImGui::Separator();
        DrawPlayers(s);
        ImGui::Separator();
        DrawRoundStatus(s);
        ImGui::Separator(); // status above, options below
        Config& cfg = GetConfig();
        if (mp::IsHost() && s.roomState == "lobby") {
            // No one to play with: a bot player that joins this room and follows your score.
            if (host::BotRunning()) {
                if (ImGui::Button("Remove Miku Bot"))
                    host::StopBot();
            } else if (ImGui::Button("Add Miku Bot")) {
                host::StartBot(mp::ServerUrl(), s.roomName);
            }
            ImGui::SameLine();
            ImGui::TextColored(Dim, "A practice opponent that stays close to your score.");
        }
        // How the room ranks players: the host picks (in the lobby), everyone sees it.
        if (mp::IsHost() && s.roomState == "lobby") {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted("Win by");
            ImGui::SameLine();
            if (ImGui::RadioButton("Score", s.mode != "accuracy"))
                mp::SetMode("score");
            ImGui::SameLine();
            if (ImGui::RadioButton("Accuracy", s.mode == "accuracy"))
                mp::SetMode("accuracy");
            ImGui::SameLine();
            ImGui::TextColored(Dim, s.mode == "accuracy" ? "The highest completion %% wins; score breaks a tie."
                                                           : "The highest score wins.");
        } else if (s.mode == "accuracy") {
            ImGui::TextColored(Dim, "Ranked by accuracy: the highest completion %% wins.");
        }
        if (ImGui::Checkbox("Live leaderboard", &cfg.showLeaderboard))
            SaveConfig();
        ImGui::SameLine();
        if (ImGui::Checkbox("Score gaps", &cfg.showGaps))
            SaveConfig();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The other players' cards show how far ahead or behind you they are, not their whole score.");
        ImGui::SameLine();
        ImGui::TextColored(Dim, "(F9 hides everything)");
        if (ImGui::Checkbox("Browse sounds", &cfg.browseSounds))
            SaveConfig();
        ImGui::SameLine();
        ImGui::TextColored(Dim, "Hear the cursor and difficulty sounds when the host browses songs.");
        if (ImGui::Checkbox("My own outfits", &cfg.ownOutfits))
            SaveConfig();
        ImGui::SameLine();
        ImGui::TextColored(Dim, cfg.ownOutfits ? "Your Customize choices for each song." : "Same outfits as the host.");
        if (report::Enabled()) {
            const char* label = "Report a bug";
            float w = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2;
            fit::Stretchy stretchy(-1);
            ImGui::SameLine(ImMax(ImGui::GetWindowContentRegionMax().x - w, ImGui::GetCursorPosX()));
            if (ImGui::SmallButton(label))
                OpenBugReport();
        }
        ImGui::Separator();
        DrawChat(s);
    }
    if (!s.inRoom && report::Enabled()) {
        ImGui::Spacing();
        if (ImGui::SmallButton("Report a bug"))
            OpenBugReport();
    }
    s_wanted = fit::Measure();
    ImGui::End();
}

static void DrawResults(const mp::State& s)
{
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    bool open = true;
    if (!ImGui::Begin("Round results", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }
    if (s.resultPick) {
        ImGui::TextColored(Accent, "%s", PickName(*s.resultPick).c_str());
        ImVec4 detailColor;
        std::string detail = PickDetail(*s.resultPick, detailColor);
        ImGui::SameLine();
        ImGui::TextColored(detailColor, "%s", detail.c_str());
    }
    if (ImGui::BeginTable("results", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("#");
        ImGui::TableSetupColumn("Player");
        ImGui::TableSetupColumn("Score");
        ImGui::TableSetupColumn("Clear");
        ImGui::TableSetupColumn("Grade");
        ImGui::TableSetupColumn("Cool / Fine / Safe / Sad / Miss");
        ImGui::TableSetupColumn("Combo");
        ImGui::TableHeadersRow();
        for (const mp::FinalResult& r : s.results) {
            ImVec4 color = r.id == s.myId ? Accent : ImVec4(1, 1, 1, 1);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextColored(r.place == 1 ? Gold : Dim, "%d", r.place);
            ImGui::TableSetColumnIndex(1);
            // Players who already left the room have no picture any more: their initial instead.
            const float size = ImGui::GetTextLineHeight() * 1.4f;
            float rowY = ImGui::GetCursorPosY();
            DrawAvatar(FindPlayer(s, r.id), r.name, size);
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowY + (size - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::TextColored(color, "%s", r.name.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(color, "%07d", r.score);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.2f%%", TruncatePercent(r.completion));
            ImGui::TableSetColumnIndex(4);
            if (r.failed)
                ImGui::TextColored(Bad, "%s", r.grade == 0 && r.maxCombo == 0 ? "Quit" : GradeName(r.grade));
            else
                ImGui::Text("%s", GradeName(r.grade));
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%d / %d / %d / %d / %d", r.cool, r.fine, r.safe, r.sad, r.worst);
            ImGui::TableSetColumnIndex(6);
            ImGui::Text("%d", r.maxCombo);
        }
        ImGui::EndTable();
    }
    WantEscape();
    if (ImGui::Button("Close (Esc)", ImVec2(-1, 0)) || EscapePressed())
        open = false;
    ImGui::End();
    if (!open)
        mp::DismissResults();
}

// Shown over NOW LOADING while this player's song is held at the loading barrier.
// The host has waited on the loading screen for a while and somebody is still loading: offer to start without them.
static bool SkipOffered(const mp::State& s)
{
    if (!mp::IsHost() || !s.loadedAt || GetTickCount() - s.loadedAt < 6000 || s.countdown > 0)
        return false;
    for (const mp::Player& p : s.players)
        if (p.playing && !p.loaded)
            return true;
    return false;
}

// Enter while that offer is up (the game ignores it on the loading screen; only when the game window has focus).
static void PollSkipKey(const mp::State& s)
{
    static bool s_wasDown = false;
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    const bool down = pid == GetCurrentProcessId() && RealKeyDown(VK_RETURN);
    if (down && !s_wasDown && SkipOffered(s)) {
        Log("mp: host chose to start without the players still loading");
        mp::SkipSlowPlayers();
    }
    s_wasDown = down;
}

static void DrawWaitingBanner(const mp::State& s)
{
    int loaded = 0, total = 0;
    for (const mp::Player& p : s.players) {
        if (p.playing) {
            total++;
            loaded += p.loaded;
        }
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.72f), ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.75f);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##waiting", nullptr, flags)) {
        if (s.pick)
            ImGui::TextUnformatted(PickName(*s.pick).c_str());
        ImGui::TextColored(Accent, "Waiting for players...  %d / %d loaded", loaded, total);
        for (const mp::Player& p : s.players)
            if (p.playing && !p.loaded)
                ImGui::TextColored(Dim, p.away ? "  %s (reconnecting)" : "  %s", p.name.c_str());
        // The host can stop waiting: after a few seconds the card offers to start without the slow players (Enter).
        if (SkipOffered(s)) {
            std::string names;
            int count = 0;
            for (const mp::Player& p : s.players)
                if (p.playing && !p.loaded && count++ < 3)
                    names += (names.empty() ? "" : ", ") + p.name;
            if (count > 3)
                names += " +" + std::to_string(count - 3);
            ImGui::Separator();
            ImGui::TextColored(Gold, "%s %s taking time to load", names.c_str(), count == 1 ? "is" : "are");
            ImGui::TextColored(Gold, "Press Enter to start without them");
        }
    }
    ImGui::End();
}

// The 3-2-1 before the round is released (everyone has loaded): the number pops in large and fades out over its
// 0.5 s, centred above the middle of the screen.
static void DrawCountdown(const mp::State& s)
{
    constexpr float StepMs = 500.0f;
    float t = (float)(GetTickCount() - s.countdownAt) / StepMs;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float pop = t < 0.25f ? 1.0f + 0.12f * (1.0f - t / 0.25f) * (1.0f - t / 0.25f) : 1.0f; // eases down to size
    float alpha = t < 0.7f ? 1.0f : 1.0f - (t - 0.7f) / 0.3f;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImFont* font = GetFonts().countdown ? GetFonts().countdown : ImGui::GetFont();
    const float size = CountdownFontPx(vp->Size.y) * pop; // the font is baked at this size: sharp at 1.0, a touch soft in the pop
    char text[8];
    snprintf(text, sizeof(text), "%d", s.countdown);
    ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
    ImVec2 pos(vp->Pos.x + (vp->Size.x - box.x) * 0.5f, vp->Pos.y + vp->Size.y * 0.42f - box.y * 0.5f);
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float shadow = size * 0.03f;
    dl->AddText(font, size, ImVec2(pos.x + shadow, pos.y + shadow), ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.55f * alpha)), text);
    dl->AddText(font, size, pos, ImGui::GetColorU32(ImVec4(0.22f, 0.77f, 0.73f, alpha)), text);
}

// A short notice over the game (a song start that was refused, a new host): visible with a controller too, where the
// F8 window and its chat are not on screen.
static void DrawToast(const mp::State& s)
{
    constexpr DWORD ShowMs = 4000;
    if (s.toast.empty() || GetTickCount() - s.toastAt > ShowMs)
        return;
    const float age = (float)(GetTickCount() - s.toastAt);
    const float alpha = age < ShowMs - 600 ? 1.0f : (ShowMs - age) / 600.0f; // fades out
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.14f), ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.85f * alpha);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ImGui::GetFontSize() * 1.2f, ImGui::GetFontSize() * 0.7f));
    if (ImGui::Begin("##toast", nullptr, flags)) {
        ImFont* font = GetFonts().cardName ? GetFonts().cardName : ImGui::GetFont();
        ImGui::PushFont(font);
        ImGui::TextColored(Gold, "%s", s.toast.c_str());
        ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

// The connection dropped while the screens weren't open (in a song, or F8 hidden): say so for a few seconds.
static void DrawConnectionLost(const mp::State& s)
{
    if (s_screenFrame == ImGui::GetFrameCount())
        return;
    if (!s.reconnecting && (!s.connLostAt || GetTickCount() - s.connLostAt > 8000))
        return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, vp->Pos.y + vp->Size.y * 0.16f), ImGuiCond_Always,
        ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowBgAlpha(0.8f);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs
        | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
    if (ImGui::Begin("##connlost", nullptr, flags)) {
        ImGui::TextColored(Bad, "Connection to the multiplayer server lost.");
        if (s.reconnecting)
            ImGui::TextColored(Dim, "Reconnecting...");
        else
            ImGui::TextColored(Dim, g_session.inSong ? "The song goes on as a solo play. F8 after it to rejoin."
                                                     : "Press F8 to rejoin.");
    }
    ImGui::End();
}

void RequestGlyphs()
{
    const mp::State& s = mp::Get();
    glyphs::RequestText(GetConfig().name);
    glyphs::RequestText(GetConfig().room);
    glyphs::RequestText(s.roomName);
    for (const auto& t : s.vote.tickets) glyphs::RequestText(t.title);
    if (s.pick)
        glyphs::RequestText(PickName(*s.pick));
    glyphs::RequestText(s.toast);
    for (const mp::Player& p : s.players)
        glyphs::RequestText(p.name);
    for (const mp::LiveScore& p : s.scores)
        glyphs::RequestText(p.name);
    for (const mp::FinalResult& r : s.results)
        glyphs::RequestText(r.name);
    for (const mp::ChatLine& c : s.chat) {
        glyphs::RequestText(c.name);
        glyphs::RequestText(c.text);
    }
}

static void DrawBallot(const mp::Selection& v)
{
    static int cursor = -1, lastTick = -1;
    s_roomOptions = false;
    SelectionView view;
    view.french = steam::French();
    view.inSelector = launch::InSongSelect();
    const auto now = GetTickCount64();
    view.remaining = v.deadline > now ? int(v.deadline-now) : 0;
    if (v.phase != "difficulty") cursor = -1;
    if (v.phase != "spin") lastTick = -1;
    view.cursor = cursor;
    view.title = v.submittedTitle;
    if (v.phase == "songs" && !v.submitted) {
        const int pv = songs::Hovered();
        if (pv >= 0) {
            view.title = songs::Title(pv);
            if (view.title.empty()) view.title = titles::Describe(pv);
            glyphs::RequestText(view.title);
        }
    }
    if (v.phase == "difficulty") view.step = menu::Tapped(3) ? -1 : menu::Tapped(4) ? 1 : 0;
    if (v.phase == "difficulty")
        view.confirm = menu::Tapped(10) || ImGui::IsKeyPressed(VK_RETURN,false)
            || ImGui::IsNavInputTest(ImGuiNavInput_Activate,ImGuiInputReadMode_Pressed);
    auto action = DrawSelection(v,view);
    if ((cursor >= 0 && view.cursor != cursor) || action.tick != lastTick)
        launch::PlayGameSound("se_ft_music_selector_select_01");
    cursor = view.cursor;
    lastTick = action.tick;
    if (action.kind == SelectionAction::Pass) mp::PassSong();
    if (action.kind == SelectionAction::Lock) mp::ChooseDifficulty(cursor);
}

void DrawRoundOverlays()
{
    if (mp::Get().vote.serial) {
        DrawBallot(mp::Get().vote);
        return;
    }
    DrawPauseHint();
    const mp::State& s = mp::Get();
    if (s.inRound && sync::IsHolding()) {
        PollSkipKey(s);
        if (s.countdown > 0)
            DrawCountdown(s);
        else
            DrawWaitingBanner(s);
    }
    if (!s.inRound)
        ResetLeaderboard();
    else if (GetConfig().showLeaderboard && (g_session.inSong || s.finishedSelf || sync::IsHolding()) && !s.showResults && !s.scores.empty())
        DrawLeaderboard(s); // also after we failed or quit: the others are still playing
    if (s.showResults && !g_session.inSong) {
        if (s_classic) DrawResults(s);
        else {
            WantEscape();
            if (DrawRoundResults(s, steam::French()) || EscapePressed() || ImGui::IsKeyPressed(VK_RETURN, false)
                || menu::Tapped(9) || menu::Tapped(10)
                || ImGui::IsNavInputTest(ImGuiNavInput_Activate, ImGuiInputReadMode_Pressed)
                || ImGui::IsNavInputTest(ImGuiNavInput_Cancel, ImGuiInputReadMode_Pressed)) {
                mp::DismissResults();
                launch::PlayGameSound("se_ft_sys_enter_01");
            }
        }
    }
    DrawConnectionLost(s);
    DrawToast(s);
}

} // namespace md::ui
