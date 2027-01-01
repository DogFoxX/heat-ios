// The driving controls: which button of the controller does what. The game looks up each thing that the player can do
// by a number of its own ("ConceptSprint": nitrous) in a list that says the button. We change the buttons in that list,
// so that menus, which look up other things, stay as they are (docs/RUNTIME.md, "Controls").
#pragma once
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

namespace game {

// What an action can be bound to. The names are the PS4's; the app shows an Xbox controller its own.
enum class Control : uint8_t {
    kNone, kCross, kCircle, kSquare, kTriangle, kL1, kR1, kL2, kR2, kL3, kR3, kUp, kDown, kLeft, kRight, kTouchPad,
    kStickUp, kStickDown, kStickLeft, kStickRight, // of the right stick
    kCount,
};
constexpr const char *kControlNames[] = {"", "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "up", "down", "left", "right",
                                         "touchpad", "stick-up", "stick-down", "stick-left", "stick-right"};
static_assert(std::size(kControlNames) == size_t(Control::kCount));

// In the order the app lists them. `second`: an action that takes two at once.
struct Action {
    const char *name, *title;
    Control control, second = Control::kNone;
};
constexpr Action kActions[] = {
    {"accelerate", "Accelerate", Control::kR2},
    {"brake", "Brake/Reverse", Control::kL2},
    {"handbrake", "Handbrake", Control::kSquare},
    {"nitrous", "Nitrous", Control::kCross},
    {"shiftUp", "Shift Up", Control::kR1},
    {"shiftDown", "Shift Down", Control::kL1},
    {"special", "Activate Special Item", Control::kCircle},
    {"camera", "Switch Camera", Control::kTriangle},
    {"openMap", "Open Map", Control::kTouchPad},
    {"chat", "Chat Wheel", Control::kUp},
    {"phone", "Phone App", Control::kRight},
    {"objectives", "Objectives", Control::kLeft},
    {"nextSong", "Next Song", Control::kDown},
    {"horn", "Horn", Control::kL3},
    {"engineOff", "Engine Off", Control::kL1, Control::kSquare},
    {"snapshot", "Snapshot / Pro (Hold)", Control::kR3},
};

struct Binding {
    Control first = Control::kNone, second = Control::kNone;
    bool operator==(const Binding &) const = default;
};
// "l1+square", "cross", "": nothing.
Binding ReadBinding(const std::string &text);
std::string Text(const Binding &binding);
constexpr Binding Default(const Action &action) { return {action.control, action.second}; }

// The game's own description of one button for one action (PadInputActionData).
struct PadInput {
    uint64_t table, type, header;
    bool negate, analog;
    int32_t unused, axis;
    bool normalize;
    int32_t ps3, vita_other, button, vita;
};
static_assert(offsetof(PadInput, axis) == 0x20 && offsetof(PadInput, button) == 0x30);

// Gives `input`, of the action part that is on `own` in the game, the control `wanted`. `known` is what we have given
// it so far (bits by Control); any other button that it has is left as it is. Whether it changed.
bool Bind(PadInput *input, Control own, Control wanted, uint32_t *known);
// The camera's half of the right stick's axis that is still its own. `vertical`: up and down.
bool BindCamera(PadInput *input, bool vertical, bool first_taken, bool second_taken); // up or left, down or right

// Once, before the game runs.
void InstallControls();

} // namespace game
