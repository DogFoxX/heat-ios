// libSceVideoOut: a television with 1920x1080 at 60 Hz. The frames themselves go to the renderer,
// which shows them (gpu/game_renderer.h).
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../gpu/game_renderer.h"
#include "../host/host.h"
#include "../kernel/errors.h"
#include "../kernel/events.h"
#include "../kernel/memory.h"
#include "../video/screen.h"
#include "display.h"

#include <atomic>
#include <cstring>
#include <mutex>

using namespace console;

namespace {

enum VideoError : int32_t {
    kInvalidValue = int32_t(0x80290001), kInvalidAddress = int32_t(0x80290002), kInvalidPitch = int32_t(0x80290004),
    kInvalidTiling = int32_t(0x80290007), kInvalidAspect = int32_t(0x80290008), kBusy = int32_t(0x80290009),
    kInvalidIndex = int32_t(0x8029000A), kInvalidHandle = int32_t(0x8029000B), kInvalidQueue = int32_t(0x8029000C),
    kNoSlot = int32_t(0x8029000F), kSlotTaken = int32_t(0x80290010),
};

constexpr int32_t kDisplay = 1, kSets = 4;
constexpr uint64_t kFlipped = 6; // the event's number

struct Attribute {
    int32_t format, tiling, aspect;
    uint32_t width, height, pitch, option, reserved;
    uint64_t reserved_more;
};
static_assert(sizeof(Attribute) == 0x28);

struct FlipStatus {
    uint64_t count, time, ticks;
    int64_t argument;
    uint64_t submitted, reserved;
    int32_t in_chip, pending, buffer;
    uint32_t reserved_more;
};
static_assert(sizeof(FlipStatus) == 0x40);

struct Display {
    bool open = false;
    struct Buffer {
        uint64_t address = 0;
        int32_t set = -1;
    } buffers[kDisplayBuffers];
    struct Set {
        int32_t count = 0; // 0: free
        Attribute attribute;
    } sets[kSets];
    FlipStatus status{};
    uint64_t labels = 0; // one 64-bit word for each buffer
};

std::mutex lock;
Display display;
const core::Reset reset([] { display = {}; });

void SetLabel(int32_t buffer, uint64_t value) {
    if (display.labels && buffer >= 0) __atomic_store_n(guest::At<uint64_t>(display.labels) + buffer, value, __ATOMIC_RELEASE);
}

struct Pending {
    int32_t buffer;
    int64_t argument;
};

void Reached(void *argument) { SetLabel(static_cast<Pending *>(argument)->buffer, 1); }

void Shown(void *argument) {
    const Pending flip = *static_cast<Pending *>(argument);
    delete static_cast<Pending *>(argument);
    int64_t data;
    {
        std::lock_guard hold(lock);
        FlipStatus &status = display.status;
        const int32_t before = status.buffer;
        status.count++;
        status.argument = flip.argument;
        status.buffer = flip.buffer;
        status.in_chip--, status.pending--;
        status.ticks = host::Ticks();
        status.time = host::Now() / 1000;
        if (before != flip.buffer) SetLabel(before, 0);
        data = int64_t((status.ticks & 0xFFF) | (status.count & 0xF) << 12 | uint64_t(flip.argument) << 16);
    }
    kernel::TriggerEvent(kFlipped, kernel::kDisplayEvent, data);
    if (gpu::GameRenderer *renderer = gpu::GameRenderer::Running()) renderer->LookAgain();
}

int32_t Check(const Attribute &attribute) {
    if (attribute.reserved || attribute.reserved_more) return kInvalidValue;
    if (attribute.aspect) return kInvalidAspect;
    if (attribute.width > attribute.pitch) return kInvalidPitch;
    if (attribute.tiling < 0 || attribute.tiling > 1) return kInvalidTiling;
    return 0;
}

} // namespace

uint64_t console::FlipLabel(int32_t number, uint32_t buffer) {
    std::lock_guard hold(lock);
    if (number != kDisplay || !display.open || buffer >= uint32_t(kDisplayBuffers) || !display.labels) return 0;
    return display.labels + buffer * 8;
}

int32_t console::QueueFlip(int32_t number, int32_t buffer, uint32_t mode, int64_t argument) {
    gpu::Flip flip;
    {
        std::lock_guard hold(lock);
        if (number != kDisplay || !display.open) return kInvalidHandle;
        // -1 only counts as a flip; the picture stays.
        if (buffer < -1 || buffer >= kDisplayBuffers || (buffer >= 0 && display.buffers[buffer].set < 0)) return kInvalidIndex;
        if (buffer >= 0) {
            const Attribute &attribute = display.sets[display.buffers[buffer].set].attribute;
            flip = {display.buffers[buffer].address, attribute.width, attribute.height, uint32_t(attribute.format)};
        }
        display.status.in_chip++, display.status.pending++;
        display.status.submitted = host::Ticks();
    }
    flip.reached = Reached, flip.done = Shown;
    flip.argument = new Pending{buffer, argument};
    gpu::GameRenderer::Start().Present(flip);
    return 0;
}

PS4(int32_t, sceVideoOutOpen, int32_t, int32_t, int32_t, const void *) {
    std::lock_guard hold(lock);
    if (display.open) return kBusy;
    const uint64_t labels = display.labels ? display.labels : kernel::Memory::Get().Take(host::kPage, "video out labels");
    display = {};
    display.open = true;
    display.labels = labels;
    display.status.buffer = -1;
    if (labels) memset(guest::At(labels), 0, host::kPage);
    return kDisplay;
}
PS4(int32_t, sceVideoOutClose, int32_t number) {
    std::lock_guard hold(lock);
    if (number != kDisplay || !display.open) return kInvalidHandle;
    display.open = false;
    return 0;
}

PS4(void, sceVideoOutSetBufferAttribute, Attribute *attribute, int32_t format, int32_t tiling, int32_t aspect, uint32_t width, uint32_t height, uint32_t pitch) {
    if (attribute) *attribute = {format, tiling, aspect, width, height, pitch, 0, 0, 0};
}

PS4(int32_t, sceVideoOutRegisterBuffers, int32_t number, int32_t first, const uint64_t *addresses, int32_t count, const Attribute *attribute) {
    if (!addresses || !attribute) return kInvalidAddress;
    std::lock_guard hold(lock);
    if (number != kDisplay || !display.open) return kInvalidHandle;
    int32_t set = 0;
    while (set < kSets && display.sets[set].count) set++;
    if (set == kSets) return kNoSlot;
    if (first < 0 || count < 1 || first >= kDisplayBuffers || count > kDisplayBuffers - first) return kInvalidValue;
    for (int32_t i = first; i < first + count; i++)
        if (display.buffers[i].set >= 0) return kSlotTaken;
    if (const int32_t error = Check(*attribute)) return error;
    for (int32_t i = 0; i < count; i++) {
        display.buffers[first + i] = {addresses[i], set};
        SetLabel(first + i, 0);
    }
    display.sets[set] = {count, *attribute};
    HeatLog("video", "%d frame buffers of %ux%u, format %#x", count, attribute->width, attribute->height, uint32_t(attribute->format));
    return set;
}

PS4(int32_t, sceVideoOutSetFlipRate, int32_t number, int32_t rate) {
    if (number != kDisplay) return kInvalidHandle;
    if (rate < 0 || rate > 2) return kInvalidValue;
    HeatLogDebug("video", "the game shows a frame every %d refreshes", rate + 1);
    HeatScreenSetRefreshes(rate + 1);
    return 0;
}

PS4(int32_t, sceVideoOutAddFlipEvent, int32_t queue, int32_t number, uint64_t user_data) {
    if (number != kDisplay) return kInvalidHandle;
    return kernel::AddEvent(queue, kFlipped, kernel::kDisplayEvent, user_data) ? int32_t(kInvalidQueue) : 0;
}
PS4(int32_t, sceVideoOutGetEventData, const uint8_t *event, int64_t *argument) {
    if (!event || !argument) return kInvalidAddress;
    memcpy(argument, event + 16, 8);
    *argument >>= 16;
    return 0;
}
PS4(int32_t, sceVideoOutGetFlipStatus, int32_t number, FlipStatus *status) {
    if (!status) return kInvalidAddress;
    std::lock_guard hold(lock);
    if (number != kDisplay || !display.open) return kInvalidHandle;
    *status = display.status;
    return 0;
}

PS4(int32_t, sceVideoOutGetResolutionStatus, int32_t, void *status) {
    if (!status) return kInvalidAddress;
    const struct {
        uint32_t width = 1920, height = 1080, pane_width = 1920, pane_height = 1080;
        uint64_t refresh_rate = 3; // 59.94 Hz
        float inches = 55;
        uint16_t flags = 0, reserved[7] = {};
    } answer;
    static_assert(sizeof answer == 48);
    memcpy(status, &answer, sizeof answer);
    return 0;
}

// No HDR, no 4K, no 120 Hz.
PS4(int32_t, sceVideoOutGetDeviceCapabilityInfo, int32_t, uint64_t *capabilities) {
    if (!capabilities) return kInvalidAddress;
    *capabilities = 0;
    return 0;
}
PS4(void, sceVideoOutModeSetAny_, uint32_t *mode, uint32_t bytes) {
    if (!mode || bytes < 4) return;
    memset(mode, 0xFF, bytes);
    *mode = bytes;
}
PS4(int32_t, sceVideoOutConfigureOutputMode_, int32_t number, uint32_t reserved) {
    return number != kDisplay ? int32_t(kInvalidHandle) : reserved ? int32_t(kInvalidValue) : 0;
}
PS4(int32_t, sceVideoOutSetWindowModeMargins, int32_t number) { return number == kDisplay ? 0 : int32_t(kInvalidHandle); }
