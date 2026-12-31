// libScePad: the player's one controller. Its state comes from the app (console::controller).
#include "../core/call.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "system.h"

#include <atomic>
#include <cstring>

namespace console {
std::function<Controller()> controller;
std::function<void(uint8_t, uint8_t)> rumble;
} // namespace console

using console::Controller;

namespace {

constexpr int32_t kInvalidArgument = int32_t(0x80920001), kInvalidHandle = int32_t(0x80920003);
constexpr int32_t kHandle = 1;
std::atomic<bool> opened{false};
const core::Reset reset([] { opened = false; });

struct Finger {
    uint16_t x, y;
    uint8_t id, reserved[3];
};
struct PadData {
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y, l2, r2;
    uint16_t padding;
    float orientation[4], acceleration[3], angular_velocity[3];
    struct {
        uint8_t fingers, reserved[3];
        uint32_t reserved_more;
        Finger finger[2];
    } touch;
    uint8_t connected, padding_more[3];
    uint64_t time; // microseconds
    uint8_t extension[16], connections, reserved[15];
};
static_assert(sizeof(PadData) == 120 && offsetof(PadData, touch) == 0x34 && offsetof(PadData, time) == 0x50);

PadData Now() {
    const Controller now = console::controller ? console::controller() : Controller{};
    PadData data{};
    data.connected = now.connected;
    data.connections = now.connected;
    data.time = host::Now() / 1000;
    data.orientation[3] = 1;
    data.acceleration[1] = 1; // lies still
    data.left_x = data.left_y = data.right_x = data.right_y = 128;
    if (!now.connected) return data;
    data.buttons = now.buttons;
    data.left_x = now.left_x, data.left_y = now.left_y, data.right_x = now.right_x, data.right_y = now.right_y;
    data.l2 = now.l2, data.r2 = now.r2;
    if (now.buttons & Controller::kTouchPad) { // nobody presses it without touching it
        data.touch.fingers = 1;
        data.touch.finger[0] = {960, 471, 1, {}};
    }
    return data;
}

} // namespace

PS4(int32_t, scePadInit) { return 0; }
PS4(int32_t, scePadOpen, int32_t, int32_t type, int32_t) {
    if (type) return kInvalidArgument; // wheels and the like
    if (opened.exchange(true)) return int32_t(0x80920004);
    return kHandle;
}
PS4(int32_t, scePadClose, int32_t handle) {
    if (handle != kHandle) return kInvalidHandle;
    opened = false;
    if (console::rumble) console::rumble(0, 0);
    return 0;
}
PS4(int32_t, scePadReadState, int32_t handle, PadData *data) {
    if (handle != kHandle) return kInvalidHandle;
    if (!data) return kInvalidArgument;
    *data = Now();
    return 0;
}
PS4(int32_t, scePadRead, int32_t handle, PadData *data, int32_t most) {
    if (handle != kHandle) return kInvalidHandle;
    if (!data || most < 1 || most > 64) return kInvalidArgument;
    *data = Now();
    return 1;
}

PS4(int32_t, scePadGetControllerInformation, int32_t handle, void *information) {
    if (handle != kHandle) return kInvalidHandle;
    if (!information) return kInvalidArgument;
    const uint8_t connected = console::controller && console::controller().connected;
    const struct {
        float touch_density = 44.86f;
        uint16_t touch_width = 1920, touch_height = 943;
        uint8_t dead_left = 13, dead_right = 13, connection = 0, count, connected, padding[3] = {};
        int32_t kind = 0;
        uint8_t reserved[8] = {};
    } answer = {.count = connected, .connected = connected};
    static_assert(sizeof answer == 28);
    memcpy(information, &answer, sizeof answer);
    return 0;
}

PS4(int32_t, scePadSetVibration, int32_t handle, const uint8_t *motors) {
    if (handle != kHandle) return kInvalidHandle;
    if (!motors) return kInvalidArgument;
    if (console::rumble) console::rumble(motors[0], motors[1]);
    return 0;
}
