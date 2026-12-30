#pragma once

namespace md::menu {

// The game displays six slots at a time. Multiplayer uses the rhythm game's
// native index while focused, so native actions always receive a valid index.
constexpr int ToVirtual(int native, bool multiplayer) {
    return multiplayer ? 1 : native == 0 ? 0 : native + 1;
}
constexpr int ToNative(int index) { return index == 0 ? 0 : index - 1; }
constexpr int Wrap(int i) { return (i + 7) % 7; }
constexpr int ItemAt(int focus, int relative) { return Wrap(focus + relative); }

struct Row {
    bool visible = false, selected = false;
    float x = 0, y = 0; // centre, 1920x1080 coordinates
    float scale = 1, highlight = 0, dim = 0;
    float opacity = 1;
    struct Occlusion { float left, top, bottom; };
    Occlusion answers[2]{}; // exit dialog's native yes/no plates
};

void Install();
Row TakeDrawnRow();
bool Active();
void SetEnabled(bool enabled);
bool Modal();
bool ModePageVisible();
bool EnteringModes();
Row ModeRow(int slot);
bool TakeOpen();
enum class ConnectionPage { None, Local, Online, Rooms, Address, Lobby, LobbyOptions };
inline const char* LobbyHelp(bool fr) {
    return fr
        ? "L’hôte lance la session. Chaque joueur peut proposer une chanson. Appuyez sur T pour discuter. L'hôte peut faire un clic droit sur un joueur."
        : "The host starts the session. Everyone can nominate a song. Press T to chat. Hosts can right-click a player for more options.";
}
constexpr bool IsLobby(ConnectionPage page) {
    return page == ConnectionPage::Lobby || page == ConnectionPage::LobbyOptions;
}
// Geometry shared by the game's common windows and their editable contents.
struct Panel { float x, y, w, h; };
constexpr Panel JoinPanel{80,170,860,640}, HostPanel{980,170,860,640}, AddressPanel{315,200,1290,620};
struct ActionPlate {
    float x = 0, y = 0, width = 0;
    bool focused = false;
    float height = 90;
    // The lobby composites the game cursor above its own background.
    Panel cursor{};
    float cursorAlpha = 0, glow = 0;
};
struct ConnectionActions {
    enum Slot {
        Join, Host, CreateRoom, Disconnect, Copy, Stop, Save, AddressSetup, Rejoin,
        Invite, Leave, Bot, Settings, Play, Song, Rules, Outfits, Ranking, Gaps, Sounds, Count
    };
    ActionPlate plates[Count]{};
};
void SetConnectionActions(const ConnectionActions& actions);
struct ConnectionLayout {
    bool native = false;
    float opacity = 1;
    bool windows = false;
    ConnectionActions drawn;
    bool lobbyBackdrop = false;
};
ConnectionLayout GetConnectionLayout(ConnectionPage requested);
void SetModal(bool open, int mode = -1, ConnectionPage connection = ConnectionPage::None);
void ReturnToRhythm();
bool Tapped(int button); // game's mapped buttons, including controller
} // namespace md::menu
