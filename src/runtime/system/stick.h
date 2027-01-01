// How far a stick is pushed, after the player's own deadzone.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace console {

constexpr float kGameDeadzone = 0.22f; // the game's own: nothing closer to the middle than this, the rest stretched

inline void Deadzone(float &x, float &y, float zone) {
    const float far = std::hypot(x, y);
    const float scale = far <= zone || far == 0 ? 0 : std::min(1.f, (far - zone) / (1 - zone)) / far;
    x *= scale, y *= scale;
}

// `zone`: 0 to 0.5; below 0: the game's own. Any other is undone by the game's, so what it then gives is put outside
// of that. Gives the PS4 controller's two numbers; `y`: up is above 0, and 0 in the number.
inline void ReadStick(float x, float y, float zone, uint8_t *to_x, uint8_t *to_y) {
    if (zone >= 0) {
        Deadzone(x, y, zone);
        if (const float far = std::hypot(x, y); far > 0) {
            const float scale = (kGameDeadzone + far * (1 - kGameDeadzone)) / far;
            x *= scale, y *= scale;
        }
    }
    const auto number = [](float value) { return uint8_t(std::clamp(std::lround((value + 1) / 2 * 255), 0l, 255l)); };
    *to_x = number(x), *to_y = number(-y);
}

} // namespace console
