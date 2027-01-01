// What the driving controls do to the game's lists, apart from finding them (controls.cpp).
#include "controls.h"

namespace game {
namespace {

// The game's numbers for buttons and for axes of sticks.
constexpr int32_t kNoButton = 60, kNoAxis = 24;
constexpr int32_t kButtons[] = {kNoButton, 5, 7, 6, 4, 16, 17, 14, 15, 10, 11, 0, 1, 2, 3, 13};
enum : int32_t { kStickX = 6, kStickY = 7, kRightHalf = 8, kUpHalf = 9, kLeftHalf = 10, kDownHalf = 11 };

struct Place {
    int32_t button = kNoButton, axis = kNoAxis;
};
Place Of(Control control) {
    switch (control) {
    case Control::kStickUp: return {kNoButton, kUpHalf};
    case Control::kStickDown: return {kNoButton, kDownHalf};
    case Control::kStickLeft: return {kNoButton, kLeftHalf};
    case Control::kStickRight: return {kNoButton, kRightHalf};
    default: return {size_t(control) < std::size(kButtons) ? kButtons[size_t(control)] : kNoButton, kNoAxis};
    }
}

} // namespace

Binding ReadBinding(const std::string &text) {
    const auto read = [](const std::string &name) {
        for (size_t i = 1; i < std::size(kControlNames); i++)
            if (name == kControlNames[i]) return Control(i);
        return Control::kNone;
    };
    const size_t plus = text.find('+');
    if (plus == text.npos) return {read(text)};
    return {read(text.substr(0, plus)), read(text.substr(plus + 1))};
}

std::string Text(const Binding &binding) {
    std::string text = kControlNames[size_t(binding.first)];
    return binding.second == Control::kNone ? text : text + "+" + kControlNames[size_t(binding.second)];
}

bool Bind(PadInput *input, Control own, Control wanted, uint32_t *known) {
    const uint32_t ours = *known | 1u << int(own);
    bool found = false;
    for (int i = 0; i < int(Control::kCount) && !found; i++) {
        const Place place = Of(Control(i));
        found = ours >> i & 1 && place.button == input->button && place.axis == input->axis;
    }
    const Place to = Of(wanted);
    if (!found || (to.button == input->button && to.axis == input->axis)) return false;
    *known |= 1u << int(wanted);
    input->button = to.button, input->axis = to.axis;
    return true;
}

bool BindCamera(PadInput *input, bool vertical, bool first_taken, bool second_taken) {
    const int32_t whole = vertical ? kStickY : kStickX, first = vertical ? kUpHalf : kLeftHalf, second = vertical ? kDownHalf : kRightHalf;
    if (input->button != kNoButton) return false;
    if (input->axis != whole && input->axis != first && input->axis != second && input->axis != kNoAxis) return false;
    const int32_t wanted = first_taken && second_taken ? kNoAxis : first_taken ? second : second_taken ? first : whole;
    if (wanted == input->axis) return false;
    // A half of an axis is never below 0, so the lower one turns the sign around.
    const auto lower = [](int32_t axis) { return axis == kLeftHalf || axis == kDownHalf; };
    if (lower(wanted) != lower(input->axis)) input->negate = !input->negate;
    input->axis = wanted;
    return true;
}

} // namespace game
