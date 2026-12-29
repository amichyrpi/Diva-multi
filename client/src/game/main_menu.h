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
void SetModal(bool open, int mode = -1);
void ReturnToRhythm();
bool Tapped(int button); // game's mapped buttons, including controller
} // namespace md::menu
