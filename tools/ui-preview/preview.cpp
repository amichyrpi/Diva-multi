// Renders the in-game leaderboard offscreen (D3D11 WARP) over a game screenshot and saves PNGs,
// so the overlay's look can be checked without launching the game.
//
//   ui-preview.exe <background.png> <avatars dir> <out dir> [leaderboard|technical|vote|draw|room|room-guest|native-room|native-guest|test|menu|modes|fade|footer|lan|results|address|native-connect|native-host|native-address] [sprite pack dir]
//
// The sprite pack (the game's decoded UI sheets + font tables) is made locally by a research script and never
// committed or shipped; without it, game sprites and the game font are simply missing from the render.
// Avatars dir: 1.png, 2.png, ... used as fake Steam avatars for steam ids 1, 2, ...
#include <d3d11.h>
#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>

#include <imgui.h>
#include <algorithm>
#include <vector>
#include <imgui_impl_dx11.h>

#include "core/config.h"
#include "ui/avatars.h"
#include "ui/game_sprites.h"
#include "ui/glyphs.h"
#include "game/pause_guard.h"
#include "ui/leaderboard.h"
#include "ui/pause_hint.h"
#include "ui/room_scene.h"
#include "game/titles.h"
#include "ui/overlay.h"
#include "ui/texture.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <stb_image.h>

// ---- stand-ins for the parts of the mod that need the game ----

static ID3D11Device* g_device = nullptr;
static md::ui::Fonts g_fonts;
static md::Config g_config;
static std::string g_avatarDir;

namespace md {
void Log(const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
}
Config& GetConfig() { return g_config; }
namespace ui {
const Fonts& GetFonts() { return g_fonts; }
ID3D11Device* GetDevice() { return g_device; }
ID3D11ShaderResourceView* Avatar(uint64_t steamId)
{
    static std::map<uint64_t, Texture> cache;
    if (!steamId)
        return nullptr;
    auto it = cache.find(steamId);
    if (it == cache.end()) {
        Texture t;
        LoadTextureFromFile(g_device, (g_avatarDir + "\\" + std::to_string(steamId) + ".png").c_str(), t);
        it = cache.emplace(steamId, t).first;
    }
    return it->second.srv;
}
// Players flagged hasAvatar get the bot's built-in picture (what the server would serve).
ID3D11ShaderResourceView* PlayerAvatar(const mp::Player& p)
{
    static Texture bot;
    if (ID3D11ShaderResourceView* tex = Avatar(p.steamId))
        return tex;
    if (p.hasAvatar && !bot.srv)
        LoadTextureFromFile(g_device, "server\\cmd\\bot\\miku.png", bot);
    return p.hasAvatar ? bot.srv : nullptr;
}
} // namespace ui
} // namespace md

// A pause was blocked 1.5 s ago: the hint shows with its second line already "armed".
namespace md::pause {
State GetState()
{
    State st;
    st.hint = Hint::Blocked;
    st.hintTick = GetTickCount() - 1500;
    return st;
}
} // namespace md::pause

namespace md::titles {
std::string Find(int32_t pv) { return pv == 54 ? "Roshin Yukai" : std::string(); }
std::string Describe(int32_t pv) { std::string t = Find(pv); return t.empty() ? "PV " + std::to_string(pv) : t; }
} // namespace md::titles

// A room between rounds: we host, Miku Bot is ready, one player lacks the highlighted song, one isn't ready.
static md::mp::State FakeRoom()
{
    md::mp::State s;
    s.myId = 1;
    s.hostId = 1;
    s.inRoom = true;
    s.roomName = "miku";
    s.roomState = "lobby";
    s.players = { { 1, "littl", true, false, false, 1 }, { 2, "Miku Bot", true, false, false, 0, true },
        { 3, "salamander77", false, false, false, 2, false, true }, { 4, "TimboPVP", false, false, false, 3 },
        { 5, "初音ミク", true, false, false, 0 }, { 6, "Rin & Len", false, true, false, 0 }, { 7, "Luka", true, false, false, 0 } };
    s.pick = md::mp::Pick{ 54, 2, 0, "Roshin Yukai" };
    md::mp::FinalResult a, b;
    a.id = 1, a.score = 477550, a.completion = 81.40;
    b.id = 2, b.score = 512300, b.completion = 88.12;
    s.results = { a, b };
    s.hover = 54;
    s.chat = { { "", "Miku Bot joined", md::mp::ChatLine::System }, { "littl", "ready when you are!" },
        { "salamander77", "i don't have that one :(" }, { "", "salamander77 joined", md::mp::ChatLine::System },
        { "Miku Bot", "let's go!" } };
    return s;
}

static md::mp::State FakeState(bool swapped)
{
    md::mp::State s;
    s.myId = 1;
    s.inRound = true;
    s.players = { { 1, "littl", true, true, true, 1 }, { 2, "MikuBot", true, true, true, 0, true },
        { 3, "双重音律", true, true, true, 2 }, { 4, "初音ミク", true, true, true, 3 } };
    // Second capture: littl overtakes salamander77, MikuBot breaks a long combo.
    if (!swapped)
        s.scores = { { 3, "双重音律", 3415988, 341, 62.48, false }, { 1, "littl", 3399660, 408, 61.93, false },
            { 4, "初音ミク", 3392708, 365, 61.70, false }, { 2, "MikuBot", 2684916, 325, 48.05, false } };
    else
        s.scores = { { 1, "littl", 3421130, 410, 62.71, false }, { 3, "双重音律", 3418020, 342, 62.55, false },
            { 4, "初音ミク", 3395580, 366, 61.77, false }, { 2, "MikuBot", 2684916, 0, 48.05, false } };
    s.scores.back().lag = true; // MikuBot's updates stopped: the card dims and shows the LAG chip
    s.players[0].wins = 2;
    s.rounds = 3;
    return s;
}

int main(int argc, char** argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: ui-preview <background.png> <avatars dir> <out dir>\n");
        return 1;
    }
    g_avatarDir = argv[2];
    const std::string mode = argc > 4 ? argv[4] : "";
    const bool nativeRoom = mode == "native-room" || mode == "native-guest";
    const bool guest = mode == "native-guest" || mode == "room-guest";
    const bool roomMode = nativeRoom || mode == "room" || guest, testMode = mode == "test";
    const bool native = nativeRoom || mode == "native-connect" || mode == "native-host" || mode == "native-address";
    const bool hosting = mode == "connect2" || mode == "native-host";
    const bool connectMode = mode == "lan" || mode == "connect" || hosting || mode == "native-connect";
    std::string outDir = argv[3];

    int bgW = 0, bgH = 0;
    unsigned char* bg = stbi_load(argv[1], &bgW, &bgH, nullptr, 4);
    if (!bg) {
        fprintf(stderr, "can't load %s\n", argv[1]);
        return 1;
    }

    ID3D11DeviceContext* ctx = nullptr;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g_device, nullptr, &ctx)))
        return 1;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = bgW;
    td.Height = bgH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* rt = nullptr;
    g_device->CreateTexture2D(&td, nullptr, &rt);
    ID3D11RenderTargetView* rtv = nullptr;
    g_device->CreateRenderTargetView(rt, nullptr, &rtv);
    td.BindFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    g_device->CreateTexture2D(&td, nullptr, &staging);

    md::ui::Texture bgTex;
    md::ui::CreateTextureRGBA(g_device, bg, bgW, bgH, bgTex);

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.KeyMap[ImGuiKey_Enter] = VK_RETURN;
    io.DisplaySize = ImVec2((float)bgW, (float)bgH);
    float h = (float)bgH;
    g_fonts.regular = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 15.0f * h / 720.0f);
    g_fonts.cardSmall = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", md::ui::CardSmallFontPx(h));
    // Card names with the CJK fallback fonts merged in, as the overlay does.
    for (const md::mp::LiveScore& p : FakeState(false).scores)
        md::ui::glyphs::RequestText(p.name);
    md::ui::glyphs::BuildRanges();
    g_fonts.cardName = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", md::ui::CardNameFontPx(h), nullptr,
        md::ui::glyphs::PrimaryRanges());
    for (int i = 0; i < md::ui::glyphs::FallbackCount(); i++) {
        md::ui::glyphs::Fallback f = md::ui::glyphs::GetFallback(i);
        if (!f.data)
            continue;
        ImFontConfig cfg;
        cfg.MergeMode = true;
        cfg.FontDataOwnedByAtlas = false;
        io.Fonts->AddFontFromMemoryTTF((void*)f.data, f.size, md::ui::CardNameFontPx(h), &cfg, f.ranges);
    }
    const char* rounded = "C:\\Windows\\Fonts\\ARLRDBD.TTF";
    if (GetFileAttributesA(rounded) == INVALID_FILE_ATTRIBUTES) rounded = "C:\\Windows\\Fonts\\segoeuib.ttf";
    g_fonts.sceneTitle = io.Fonts->AddFontFromFileTTF(rounded, md::ui::SceneTitlePx(h));
    g_fonts.sceneButton = io.Fonts->AddFontFromFileTTF(rounded, md::ui::SceneButtonPx(h));
    g_fonts.sceneText = io.Fonts->AddFontFromFileTTF(rounded, md::ui::SceneTextPx(h));
    g_fonts.sceneSmall = io.Fonts->AddFontFromFileTTF(rounded, md::ui::SceneSmallPx(h));
    g_fonts.hintTitle = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", md::ui::HintTitleFontPx(h));
    g_fonts.hintLine = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", md::ui::HintLineFontPx(h));
    md::ui::LoadMenuFonts(g_fonts, h);
    ImGui_ImplDX11_Init(g_device, ctx);
    if (argc > 5 && !md::ui::sprites::LoadPack(argv[5]))
        fprintf(stderr, "can't load the sprite pack in %s\n", argv[5]);

    // Frame 0..59 settled, then swap; capture settled (frame 59) and ~0.15 s into the swap (frame 69).
    for (int frame = 0; frame < (roomMode ? 160 : 70); frame++) {
        io.DeltaTime = 1.0f / 60.0f;
        // Room: the mouse rests on the second player (hover look), then on the start button.
        float k = (float)bgH / 1080.0f, ox = (bgW - 1920 * k) / 2;
        // Second capture: Settings clicked (its menu open).
        io.MousePos = frame < 60 ? ImVec2(ox + 400 * k, 330 * k) : ImVec2(ox + 1580 * k, 780 * k);
        if (mode == "menu" && frame >= 60) io.MousePos = ImVec2(ox + 554*k, 586*k);
        io.MouseDown[0] = mode == "results" && ((frame >= 16 && frame <= 18) || frame == 67);
        if (mode=="vote" && frame>=20 && frame<=23) {
            io.MousePos = ImVec2(ox+(frame<22 ? 1100 : 1400)*k,1024*k);
            io.MouseDown[0] = frame==20 || frame==22;
        }
        if (mode=="draw" && (frame==62 || frame==63)) {
            io.MousePos = ImVec2(ox+1250*k,395*k);
            io.MouseDown[0] = frame==62;
        }
        if (roomMode) {
            // Validate typing, invite, leave, bot, song and the pause-style options.
            io.KeysDown['T'] = frame == 3 || frame == 63;
            if (frame == 8) io.AddInputCharactersUTF8(std::string(180,'a').c_str());
            io.KeysDown[VK_RETURN] = frame == 12;
            auto click = [&](int down, int x, int y) {
                if (frame == down || frame == down+1) {
                    io.MousePos = ImVec2(ox+x*k,y*k);
                    io.MouseDown[0] = frame == down;
                }
            };
            click(16,1230,54);
            click(23,1600,54);
            click(30,1450,620);
            click(37,1450,812);
            if (nativeRoom) {
                // Leave the pointer on Play and use the D-pad to select
                // Options, then move the mouse to the first setting.
                io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
                io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
                if (frame >= 39 && frame < 65) io.MousePos = ImVec2(ox+1450*k,812*k);
                if (frame == 49) io.NavInputs[ImGuiNavInput_DpadUp] = 1;
                if (frame == 61) io.NavInputs[ImGuiNavInput_Activate] = 1;
            } else {
                click(60,1450,715);
            }
            // Neither clicking Leave nor typing should reach the dimmed lobby.
            click(63,1600,54);
            click(65,960,guest ? 316 : 244);
            io.KeysDown[VK_DOWN] = frame == 67;
            if (frame == 68) io.KeysDown[VK_RETURN] = true;
            if (nativeRoom) {
                if (frame == 70) io.NavInputs[ImGuiNavInput_DpadUp] = 1;
                if (frame == 72 || frame == 79) io.NavInputs[ImGuiNavInput_Activate] = 1;
            }
            // After one notch of scrolling, the bot is the first visible player.
            if (frame >= 81) {
                io.MousePos = ImVec2(ox+400*k,(frame >= 135 && frame <= 140 ? 645 : 200)*k);
                io.MouseDown[1] = frame == 83 || frame == 92 || frame == 100 || frame == 108 ||
                    frame == 115 || frame == 127 || frame == 135 || frame == 144 || frame == 152;
                if (!guest) {
                    // Hover a row, cross a gap and leave the pointer on a
                    // non-interactive area. The highlight must stay put.
                    if (frame == 85 || frame == 146) io.MousePos = ImVec2(ox+700*k,263*k);
                    if (frame == 86 || frame == 87 || frame == 147) io.MousePos = ImVec2(ox+700*k,293*k);
                    if (frame == 154) io.MousePos = ImVec2(ox+700*k,323*k);
                    if (frame == 155) io.MousePos = ImVec2(ox+700*k,200*k);
                    if (frame == 149 || frame == 157) {
                        if (nativeRoom) io.NavInputs[ImGuiNavInput_Activate] = 1;
                        else io.KeysDown[VK_RETURN] = true;
                    }
                    click(88,700,263); // transfer
                    click(96,700,323); // kick
                    click(104,700,400); // back
                    click(118,700,263); // disabled while reconnecting
                    io.KeysDown['T'] = frame == 121;
                    if (frame == 140 && nativeRoom) io.NavInputs[ImGuiNavInput_Activate] = 1;
                    if (!nativeRoom) click(139,700,802); // bottom row, clamped above footer
                }
            }
        }
        if (connectMode)
            io.MousePos = hosting ? ImVec2(ox + 500 * k, 437 * k) : ImVec2(ox + 500 * k, 700 * k); // a room / Join
        if (mode == "native-connect") {
            io.MousePos = ImVec2(ox + (frame < 60 || frame >= 68 ? 500 : 1400)*k,
                (frame < 60 || (frame >= 64 && frame < 68) ? 680 : 580)*k);
            io.MouseDown[0] = frame == 56 || frame == 61 || frame == 66 || frame == 68;
        } else if (mode == "native-host") {
            io.MousePos = ImVec2(ox + (frame < 42 ? 510 : 1410)*k,
                (frame < 30 || (frame >= 42 && frame < 60) ? 610 : 715)*k);
            io.MouseDown[0] = frame == 23 || frame == 35 || frame == 47 || frame == 63;
        } else if (mode == "native-address") {
            io.MousePos = ImVec2(ox + 960*k, 725*k);
            io.MouseDown[0] = frame == 56;
        }
        io.MouseWheel = roomMode && frame == 20 ? -1.0f : 0.0f; // one notch down: the list scrolls a row
        if (roomMode && (frame == 40 || frame == 41)) {
            io.MousePos = ImVec2(ox+500*k,850*k);
            io.MouseWheel = frame == 40 ? 1.f : -1.f;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        ImGui::GetBackgroundDrawList()->AddImage((ImTextureID)bgTex.srv, ImVec2(0, 0), io.DisplaySize);
        if (mode == "vote") {
            // Change the menu under a blank part of the translucent voting bar.
            ImGui::GetBackgroundDrawList()->AddRectFilled({ox+20*k,1000*k},{ox+40*k,1050*k},
                frame < 60 ? IM_COL32_BLACK : IM_COL32_WHITE);
        }
        if (native) {
            // Simulate an existing engine frame. Only form content and
            // the small localized title region should change its pixels.
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0,0),io.DisplaySize,
                frame < 60 ? IM_COL32_BLACK : IM_COL32_WHITE);
        }
        if (mode == "fade") {
            // Two native menu transitions, one over white and one over black.
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0,0),io.DisplaySize,
                frame < 7 ? IM_COL32_WHITE : IM_COL32_BLACK);
            md::menu::Row row{true,false,564,586};
            row.opacity = 1.f - float(frame % 7)/6.f;
            md::ui::DrawMultiplayerRow(row, true, true);
        } else if (mode == "footer") {
            // Only the baked title field may change on the game footer.
            ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0,0),io.DisplaySize,
                frame < 60 ? IM_COL32_BLACK : IM_COL32_WHITE);
            int choice = frame < 60 ? 0 : 1;
            md::ui::ModeLayout layout;
            layout.native = true;
            layout.x[0] = layout.x[1] = 960;
            layout.y[0] = 388;
            layout.y[1] = 536;
            layout.focused = choice;
            md::ui::DrawModeTitle(frame < 60);
            md::ui::DrawModeChoice(frame < 60, choice, false, false, false, layout);
            md::menu::Row frozen{true,false,564,586};
            frozen.dim = 1;
            frozen.answers[0] = {520,468,572};
            frozen.answers[1] = {520,616,720};
            md::ui::DrawMultiplayerRow(frozen, true, true);
        } else if (mode == "menu") {
            md::ui::DrawMultiplayerRow({true,true,517,406}, true);
            md::ui::DrawMultiplayerRow({true,false,564,586}, false);
        } else if (mode == "modes") {
            using md::ui::ModeAction;
            static int choice = 0;
            auto action = md::ui::DrawModeChoice(true, choice, frame == 60, frame == 59 || frame == 61, frame == 68);
            auto expected = frame == 59 ? ModeAction::Local : frame == 61 ? ModeAction::Online
                : frame == 68 ? ModeAction::Back : ModeAction::None;
            if (action != expected) {
                fprintf(stderr, "mode selection failed on frame %d\n", frame);
                return 3;
            }
        } else if (mode == "address" || mode == "native-address") {
            static std::string url = "wss://example.test", token = "preview-only";
            md::menu::ConnectionActions actions;
            bool save = md::ui::DrawAddressSetup(true, url, token, {native,1,native}, actions);
            const auto& plate = actions.plates[md::menu::ConnectionActions::Save];
            if (native && (save != (frame == 57) || plate.width != 780 || plate.x != 570 || (frame > 1 && !plate.focused))) {
                fprintf(stderr, "address save failed at frame %d\n", frame);
                return 11;
            }
        } else if (mode == "vote" || mode == "draw") {
            md::mp::Selection v;
            v.phase = mode=="vote" ? "songs" : frame<60 ? "spin" : "difficulty";
            v.tickets = {{1,1,"Tell me (FRNK Remix)","amichy"},{2,54,"Roshin Yukai","Luka"}};
            v.count = 1;
            v.total = 2;
            v.winner = 1;
            v.fallback = 2;
            v.levels[1] = 4;
            v.levels[2] = 6.5f;
            v.levels[3] = 8;
            v.levels[4] = 9.5f;
            md::ui::SelectionView view;
            view.french = frame<60;
            view.remaining = v.phase=="spin" ? 5000-75*frame : 12000;
            view.title = v.tickets[0].title;
            view.confirm = frame==55 || frame==66;
            view.step = frame==66 ? 1 : 0;
            auto action = md::ui::DrawSelection(v,view);
            using A = md::ui::SelectionAction;
            if (mode=="vote" && action.kind != (frame==23 ? A::Pass : A::None)) return 21;
            if (mode=="draw" && frame==63 && (action.kind!=A::Lock || view.cursor!=1)) return 24;
            if (mode=="draw" && frame==59 && action.tick!=24) return 22;
            if (mode=="draw" && frame==66 && (action.kind!=A::Lock || view.cursor!=3)) return 23;
        } else if (mode == "results") {
            auto state = FakeRoom();
            state.resultPick = state.pick;
            state.pick = md::mp::Pick{1,1,0,"Next song"};
            state.results = {
                {2,1,"Miku Bot",512300,4,511,543,32,1,1,0,98.849,false,false,frame>=42},
                {1,2,"amichy",361900,3,91,204,57,13,2,12,86.46,false,frame>=44,false}
            };
            if (frame >= 60) {
                state.resultAccuracy = true;
                for (int i=2; i<8; ++i) {
                    const char* name = i==7 ? "A very long player name" : state.players[i].name.c_str();
                    state.results.push_back({i+1,i+1,name,400000-i*1043,2,88,102,40,6,9,12,84.2-i,false,i==4,i==4});
                }
                state.results.back() = {8,8,"Disconnected player",0,0,0,0,0,0,0,0,0,true};
            }
            if (md::ui::DrawRoundResults(state,frame<60) != (frame==16 || frame==67)) {
                fprintf(stderr,"unexpected results click at frame %d\n",frame);
                return 24;
            }
        } else if (connectMode) {
            // connect: offline, typing a room name, mouse on Join. connect2: connected, hosting on a tunnel.
            md::mp::State st;
            st.conn = hosting ? md::mp::Conn::Online : md::mp::Conn::Offline;
            md::ui::ConnectView v;
            static std::string name = "littl", server;
            server = hosting ? "wss://multidiva.cachee.win" : "wss://wiggly-miku.trycloudflare.com";
            v.layout = {native, 1, native};
            v.french = mode == "native-connect";
            if (mode == "lan" || (mode == "native-connect" && frame < 60)) {
                v.local = v.french = true;
                server = "192.168.1.12";
            }
            v.name = &name;
            v.server = &server;
            v.steamId = 1;
            v.serverShown = "multidiva.cachee.win";
            if (!hosting && !v.local) { // after a drop
                st.connError = "Connection to the server was lost.";
                v.rejoinRoom = native ? "Salon de la deuxième équipe de joueurs" : "kat's room";
            }
            if (hosting) {
                v.french = native;
                v.copied = native && frame > 48;
                v.hostPhase = md::ui::ConnectView::HostPhase::Ready;
                v.hostUrl = "wss://multidiva.cachee.win";
                st.rooms = { { "littl's room", "littl", 3, false }, { "miku", "Miku Bot", 1, false },
                    { "late night EXEX", "salamander77", 4, true } };
            }
            auto action = md::ui::DrawConnectScene(st, v);
            using md::menu::ConnectionActions;
            using md::ui::ConnectAction;
            const auto& plates = v.actions.plates;
            if (mode == "native-host") {
                auto expected = frame == 24 ? ConnectAction::CreateRoom : frame == 36 ? ConnectAction::Disconnect
                    : frame == 48 ? ConnectAction::CopyAddress : frame == 64 ? ConnectAction::StopHosting : ConnectAction::None;
                const auto& create = plates[ConnectionActions::CreateRoom];
                const auto& quit = plates[ConnectionActions::Disconnect];
                const auto& copy = plates[ConnectionActions::Copy];
                const auto& stop = plates[ConnectionActions::Stop];
                if (action != expected || create.width != 780 || quit.width != 780 || copy.width != 780 || stop.width != 780
                    || create.y + 90 >= quit.y || create.y != copy.y || quit.y != stop.y || create.y <= 542
                    || quit.y + 90 >= 781 || (frame == 59 && !copy.focused) || (frame == 69 && !stop.focused)) {
                    fprintf(stderr, "host controls failed at frame %d\n", frame);
                    return 12;
                }
            } else if (mode == "native-connect") {
                auto expected = frame == 57 ? ConnectAction::Connect : frame == 62 ? ConnectAction::AddressSetup
                    : frame == 67 ? ConnectAction::Host : frame == 69 ? ConnectAction::Rejoin : ConnectAction::None;
                const auto& address = plates[ConnectionActions::AddressSetup];
                const auto& rejoin = plates[ConnectionActions::Rejoin];
                const auto& host = plates[ConnectionActions::Host];
                const auto& join = plates[ConnectionActions::Join];
                bool shortcuts = v.local ? address.width == 0 && rejoin.width == 0
                    : address.width == host.width && address.x == host.x && address.y + 90 < host.y
                    && rejoin.width == join.width && rejoin.x == join.x && rejoin.y == address.y
                    && (frame != 62 || address.focused) && (frame != 69 || rejoin.focused);
                if (action != expected || join.width != 780 || host.width != 780 || !shortcuts) {
                    fprintf(stderr, "connection action failed at frame %d\n", frame);
                    return 9;
                }
            }
        } else if (testMode) {
            md::ui::sprites::DrawTest();
        } else if (roomMode) {
            using A = md::ui::RoomAction;
            using C = md::menu::ConnectionActions;
            auto state = FakeRoom();
            state.players.push_back({8,"Player Eight"});
            if (frame == 40 || frame == 41) {
                state.chat.front() = {"", "Older message", md::mp::ChatLine::Error};
            } else if (frame == 59) {
                // Reproduce the clipped host message and exercise a word without spaces.
                state.chat = {{"Miku Bot", guest ? std::string(180,'W') :
                    "I'm the host! I don't know any song yet: host one round with me first, then give me host again."}};
            }
            if (guest) state.myId = 4;
            state.roomName = guest ? "amichy's room" : "Salon de amichy";
            md::ui::RoomView view;
            view.mainMenu = native;
            view.layout = {native,1,false};
            view.layout.lobbyBackdrop = nativeRoom;
            view.french = !guest;
            view.host = !guest;
            view.options = frame >= 62 && frame < 74;
            view.botRunning = frame >= 32;
            if (!native) {
                view.status = "salamander77 doesn't have Roshin Yukai and would sit it out.";
                view.statusTone = md::ui::RoomView::Tone::Bad;
            }
            if (guest) {
                view.songTitle = "Roshin Yukai";
                view.songDifficulty = 2;
                view.charts = {2,4,6,8,9};
                view.songBpm = 165;
            } else {
                view.songHint = "Choisissez une chanson";
                view.inviteUrl = "wss://example.test";
            }
            view.back = frame == 112;
            if (frame >= 115 && frame <= 123) state.players[1].away = true;
            if (frame == 124) state.players.erase(state.players.begin()+1);
            if (frame == 131) state.hostId = 3;
            auto a = md::ui::DrawRoomScene(state, view);
            auto expected = frame == 12 ? A::Chat : frame == 17 && !guest ? A::CopyInvite
                : frame == 24 ? A::Leave : frame == 31 && !guest ? A::ToggleBot
                : frame == 38 ? (guest && !native ? A::ToggleReady : A::PickSong)
                : frame == 61 ? A::Options : frame == 66 ? (guest ? A::ToggleOutfits : A::ToggleMode)
                : frame == 68 ? (guest ? A::ToggleLeaderboard : A::ToggleOutfits)
                : nativeRoom && frame == 72 ? (guest ? A::ToggleOutfits : A::ToggleMode)
                : nativeRoom && frame == 79 ? A::Options
                : guest ? A::None : frame == 89 || frame == 149 ? A::GiveHost : frame == 97 || frame == 157 ? A::Kick
                : frame == 105 || frame == 112 || frame == 124 || frame == 131 || frame == 140 ? A::DismissPlayerMenu : A::None;
            if (frame >= 81) {
                bool popup = !guest && ((frame >= 83 && frame < 89) || (frame >= 92 && frame < 97)
                    || (frame >= 100 && frame < 105) || (frame >= 108 && frame < 112)
                    || (frame >= 115 && frame < 124) || (frame >= 127 && frame < 131)
                    || (frame >= 135 && frame < 140) || (frame >= 144 && frame < 149)
                    || (frame >= 152 && frame < 157));
                if (ImGui::IsPopupOpen(nullptr,ImGuiPopupFlags_AnyPopup) != popup || (popup && io.WantTextInput)
                    || (!guest && (frame == 86 || frame == 147 || frame == 155) && view.optionMoved)
                    || ((a.kind == A::GiveHost || a.kind == A::Kick) && a.player != 2)) {
                    fprintf(stderr, "player popup failed at %d, action %d player %d\n",frame,a.kind,a.player);
                    return 20;
                }
            }
            const auto& plates = view.actions.plates;
            if (a.kind != expected || (a.kind == A::Chat && a.text != std::string(180,'a'))
                || (nativeRoom && frame == 59 && !plates[C::Settings].focused)
                || (view.options && io.WantTextInput)
                || (frame == 62 && !plates[guest ? C::Outfits : C::Rules].focused)
                || !plates[C::Leave].width || !plates[C::Settings].width
                || bool(plates[C::Invite].width) != !guest || bool(plates[C::Bot].width) != (state.hostId == state.myId)
                || !plates[C::Song].width || bool(plates[C::Rules].width) != (view.options && !guest)) {
                fprintf(stderr, "lobby action failed at %d, got %d expected %d\n", frame, a.kind, expected);
                return 14;
            }
            int highlighted = 0;
            for (const auto& plate : plates) {
                if (!plate.width) continue;
                if (plate.focused && ++highlighted > 1) {
                    fprintf(stderr, "multiple focused lobby controls at %d\n", frame);
                    return 17;
                }
                if (plate.x < 0 || plate.x+plate.width > 1920 || plate.y+plate.height > 910) return 15;
                for (const auto& other : plates) {
                    if (!other.width || &other == &plate) continue;
                    if ((&plate >= &plates[C::Rules]) != (&other >= &plates[C::Rules])) continue;
                    if (plate.x < other.x+other.width && other.x < plate.x+plate.width
                        && plate.y < other.y+other.height && other.y < plate.y+plate.height) {
                        fprintf(stderr, "overlapping lobby controls at %d\n",frame);
                        return 16;
                    }
                }
            }
            if (view.options && highlighted != 1) return 18;
        } else {
            md::mp::State s = FakeState(frame >= 60);
            md::ui::DrawLeaderboard(s, mode == "technical");
            md::ui::DrawPauseHint();
        }
        ImGui::Render();

        const bool playerPopup = roomMode && !guest && frame == 87;
        const bool chatScroll = roomMode && (frame == 40 || frame == 41);
        const bool beforeRecords = mode == "results" && frame == 41;
        if (mode != "fade" && frame != 59 && frame != 69 && !playerPopup && !chatScroll && !beforeRecords)
            continue;
        float clear[4] = { 0, 0, 0, 1 };
        ctx->ClearRenderTargetView(rtv, clear);
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT viewport = { 0, 0, (float)bgW, (float)bgH, 0, 1 };
        ctx->RSSetViewports(1, &viewport);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        ctx->CopyResource(staging, rt);
        D3D11_MAPPED_SUBRESOURCE map;
        ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map);
        if ((mode == "leaderboard" || mode == "technical") && frame == 59) {
            // Each player needs a legible place digit inside their own avatar,
            // separate from the combo and percentage columns.
            const int height = int(md::ui::CardHeight(float(bgH)));
            const int badge = int(std::round(height*.45f));
            for (int i = 0; i < 4; ++i) {
                int bottom = (mode == "technical" ? int(275*k) : int(bgH*.097f)) + i*(height+int(std::round(height*.12f))) + height;
                int ink = 0;
                for (int y = bottom-badge+2; y < bottom-2; ++y) {
                    auto* row = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x = height-badge+2; x < height-2; ++x)
                        if (row[4*x] > 120 && row[4*x+1] > 100) ++ink;
                }
                if (ink < 6*k*k) {
                    fprintf(stderr,"missing place digit for row %d\n",i+1);
                    return 27;
                }
            }
        }
        if (mode == "vote" && ox >= 0) {
            static int dark;
            auto* row = static_cast<unsigned char*>(map.pData) + int(1025*k)*map.RowPitch;
            int value = row[4*int(ox+30*k)+1];
            if (frame == 59) dark = value;
            else if (value - dark < 20) {
                fprintf(stderr,"song menu hidden behind voting bar\n");
                return 26;
            }
        }
        if (mode == "results" && (beforeRecords || frame == 59) && ox >= 0) {
            // Compare both columns before and after the late record notifications.
            // Only first place's completion and second place's score should change.
            static std::vector<unsigned char> baseline[4];
            for (int i=0; i<4; ++i) {
                int cx = i%2 ? 1515 : 1165, cy = i<2 ? 511 : 928;
                std::vector<unsigned char> now;
                for (int y=int((cy-17)*k); y<int((cy+17)*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    now.insert(now.end(),pixels+4*int(ox+(cx-163)*k),pixels+4*int(ox+(cx+163)*k));
                }
                if (beforeRecords) baseline[i] = std::move(now);
                else if ((baseline[i] != now) != (i == 0 || i == 3)) {
                    fprintf(stderr,"unexpected record update in cell %d\n",i);
                    return 25;
                }
            }
        }
        if (beforeRecords) {
            ctx->Unmap(staging, 0);
            continue;
        }
        if (roomMode && !nativeRoom && frame == 59 && ox >= 0) {
            // The post-round marquee is half tinted. Even over pure white
            // its green channel cannot exceed 140. Sample outside the text.
            for (int y : {930,990}) {
                auto* row = static_cast<unsigned char*>(map.pData) + int(y*k)*map.RowPitch;
                for (int x : {60,650,1130,1220}) {
                    if (row[4*int(ox+x*k)+1] > 140) {
                        fprintf(stderr,"missing lobby help shading at %d,%d\n",x,y);
                        return 25;
                    }
                }
            }
        }
        if (roomMode && (frame == 59 || chatScroll) && ox >= 0) {
            const int bottom = 908;
            int lines = 0, red = 0;
            for (int i = 0; i < 4; ++i) {
                int top = bottom-75-i*31, ink = 0;
                for (int y = int((top+2)*k); y < int((top+27)*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x = int(ox+64*k); x < int(ox+420*k); ++x) {
                        auto* p = pixels + 4*x;
                        if (p[0] > 210 && p[1] > 210 && p[2] > 210) ++ink;
                        if (p[0] > 210 && p[0] > p[1]+65) ++red;
                    }
                }
                if (ink > 15*k*k) ++lines;
            }
            if (chatScroll ? (red > 15*k*k) != (frame == 40) : lines < (guest ? 4 : 2)) {
                fprintf(stderr,"chat wrapping or scroll failed at frame %d: %d lines, %d red pixels\n",frame,lines,red);
                return 23;
            }
        }
        if (chatScroll) {
            ctx->Unmap(staging, 0);
            continue;
        }
        if (mode == "fade") {
            static uint64_t previous;
            uint64_t contrast = 0;
            for (int y = 0; y < bgH; ++y) {
                auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                for (int x = 0; x < bgW; ++x)
                    contrast += frame < 7 ? 255 - pixels[4*x] : pixels[4*x];
            }
            ctx->Unmap(staging, 0);
            if ((frame % 7 && contrast >= previous) || (frame % 7 == 6 && contrast != 0)) {
                fprintf(stderr, "non-fading multiplayer artwork at frame %d\n", frame);
                return 8;
            }
            previous = contrast;
            if (frame == 13) break;
            continue;
        }
        if (mode == "menu") {
            // Moving the mouse alone must not independently resize the icon or text.
            static std::vector<unsigned char> baseline;
            for (int y = 0; y < bgH; ++y) {
                auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                if (frame == 59) baseline.insert(baseline.end(), pixels, pixels + 4*bgW);
                else if (memcmp(pixels, baseline.data() + y*4*bgW, 4*bgW)) {
                    fprintf(stderr, "independent hover animation on row %d\n", y);
                    return 5;
                }
            }
        }
        if (mode == "footer" || native) {
            unsigned char expected = frame < 60 ? 0 : nativeRoom && !playerPopup ? 90 : 255;
            if (nativeRoom) {
                // Both sides of the footer boundary must show the same engine
                // backdrop. Only the options dimmer may change these pixels.
                for (int y = int(875*k); y < int(924*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    int x = int(ox+1800*k);
                    for (int channel = 0; channel < 3; ++channel)
                        if (pixels[4*x+channel] != expected) {
                            fprintf(stderr, "lobby covered the engine backdrop at %d,%d\n",x,y);
                            return 19;
                        }
                }
            }
            // The frozen Multiplayer caption sits behind the native Yes plate.
            if (!native && bgW >= 1920*k) {
                int ink = 0;
                for (int y = int(556*k); y < int(570*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x = int(ox+350*k); x < int(ox+710*k); ++x) {
                        if (pixels[4*x] == expected) continue;
                        if (x >= int(ox+522*k)) {
                            fprintf(stderr, "artwork overlaps exit dialog\n");
                            return 6;
                        }
                        ++ink;
                    }
                }
                if (!ink) {
                    fprintf(stderr, "missing caption behind exit dialog\n");
                    return 7;
                }
            }
            if (native && !nativeRoom) {
                for (int y = int(185*k); y < int(805*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x : {int(ox+100*k), int(ox+(connectMode ? 960 : 335)*k), int(ox+1810*k)}) {
                        if (x >= 0 && x < bgW && pixels[4*x] != expected) {
                            fprintf(stderr, "connection UI painted over a native window or background\n");
                            return 10;
                        }
                    }
                }
            }
            if (mode == "native-host" && ox >= 0) {
                // Create Room is idle in both captures. Check the actual
                // rendered label against the stock menu's grey lettering.
                int grey = 0;
                for (int y = int(575*k); y < int(635*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x = int(ox+230*k); x < int(ox+790*k); ++x) {
                        auto* p = pixels + 4*x;
                        if (p[0] == 139 && p[1] == 141 && p[2] == 147) ++grey;
                    }
                }
                if (grey < 100*k*k) {
                    fprintf(stderr, "missing grey idle button label\n");
                    return 13;
                }
            }
            int titleInk = 0;
            for (int y = int(922*k); y < bgH; ++y) {
                auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                for (int x = 0; x < bgW; ++x) {
                    if (x >= int(ox+1339*k) && x < int(ox+1920*k) && y >= int(924*k) && y < int(1010*k)) {
                        if (pixels[4*x+1] > 245 && pixels[4*x+2] > 245) ++titleInk;
                        continue;
                    }
                    for (int channel = 0; channel < 3; ++channel) {
                        if (pixels[4*x+channel] != expected) {
                            fprintf(stderr, "mode selector painted the native footer at %d,%d\n", x, y);
                            return 4;
                        }
                    }
                }
            }
            if (frame == 59 && md::ui::sprites::Find(md::ui::sprites::set::MainMenu, "FOOTER_RIGHT")
                && titleInk < 1000*k*k) {
                fprintf(stderr, "missing multiplayer footer title\n");
                return 8;
            }
        }
        std::string out = outDir + (mode == "vote" || mode == "draw" || connectMode || native || mode == "room-guest" || mode == "footer" || mode == "menu" || mode == "modes" || mode == "results" || mode == "address" ? "\\" + mode + (frame == 59 ? ".png" : "_b.png")
                                   : testMode ? (frame == 59 ? "\\test.png" : "\\test_2.png")
                                   : roomMode ? (frame == 59 ? "\\room.png" : "\\room_2.png")
                                              : (frame == 59 ? "\\leaderboard.png" : "\\leaderboard_swap.png"));
        if (playerPopup) {
            // On the gap frame Give Host stays cyan and Kick stays white.
            // Both labels are centred and the right ends are clear of selectors.
            for (int row = 0; row < 2 && ox >= 0; ++row) {
                const int left = 346 + 76 + row*20, top = 136 + 102 + row*60;
                int ink = 0;
                for (int y = int((top+12)*k); y < int((top+32)*k); ++y) {
                    auto* pixels = static_cast<unsigned char*>(map.pData) + y*map.RowPitch;
                    for (int x = int(ox+(left+231)*k); x < int(ox+(left+301)*k); ++x) {
                        auto* p = pixels + 4*x;
                        if (row ? p[0] < 195 && p[2] < 200 : p[0] > 225 && p[1] > 225) ++ink;
                    }
                    for (int dx : {360,414,480,510}) {
                        auto* p = pixels + 4*int(ox+(left+dx)*k);
                        if (row ? p[0] < 212 : p[1] < p[0]+45) {
                            fprintf(stderr,"unexpected player menu selector or lost focus in row %d\n",row);
                            return 22;
                        }
                    }
                }
                if (ink < 20*k*k) {
                    fprintf(stderr,"missing centred player action in row %d\n",row);
                    return 21;
                }
            }
            out = outDir + "\\" + mode + "_player.png";
        }
        stbi_write_png(out.c_str(), bgW, bgH, 4, map.pData, (int)map.RowPitch);
        ctx->Unmap(staging, 0);
        printf("wrote %s\n", out.c_str());
    }
    return 0;
}
