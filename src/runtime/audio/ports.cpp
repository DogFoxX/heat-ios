// libSceAudioOut. The game writes grains of 256 frames and each call waits until there is room. Up to
// 107 ms may wait (ring.h), because Heat's mixing thread is sometimes late by that much, and it gets the
// scheduling of an audio thread, because the renderer keeps the processor busy.
#include "ports.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../kernel/thread.h"
#include "ring.h"

#include <atomic>
#include <cstring>
#include <mutex>

namespace audio {
namespace {

enum AudioError : int32_t {
    kNotOpened = int32_t(0x80260001), kInvalidPort = int32_t(0x80260003), kInvalidPointer = int32_t(0x80260004), kPortFull = int32_t(0x80260005),
    kInvalidSize = int32_t(0x80260006), kInvalidFormat = int32_t(0x80260007),
};
constexpr int32_t kPorts = 25;
constexpr uint32_t kMostFrames = 2048;

struct Port {
    Ring ring;
    std::atomic<bool> open{false};
    std::atomic<uint32_t> taken{0};      // counts up when the device has taken something
    std::atomic<bool> waiting{false};    // the game's thread sleeps until then
    PortType type = kMain;
    uint32_t frames = 0;                 // per grain
    Format format;
    float gain = 1;
    // For the log, the game's thread only.
    uint64_t returned = 0, worked_most = 0, grains = 0, late = 0, logged_missing = 0, log_at = 0;
    uint32_t logged_gaps = 0;
};

std::atomic<Port *> ports[kPorts]; // handle - 1; never freed, so the audio thread can always look
std::mutex opening;
bool device_runs = false;
std::atomic<uint64_t> last_taken{0}; // when the device last took sound

Port *PortOf(int32_t handle) {
    Port *port = handle >= 1 && handle <= kPorts ? ports[handle - 1].load() : nullptr;
    return port && port->open ? port : nullptr;
}

// Waits for room; false when nothing plays (a phone call): then the grain is dropped, in its own time.
bool WaitForRoom(Port &port) {
    kernel::Waiting waiting("sound output");
    while (!port.ring.HasRoom(port.frames)) {
        if (!port.open) return false;
        const uint32_t before = port.taken;
        port.waiting = true;
        if (port.ring.HasRoom(port.frames)) break; // taken just before that
        if (host::Now() - last_taken > 300000000) {
            host::Sleep(port.frames * 1000000000ull / kRate);
            return false;
        }
        host::Wait(&port.taken, before, 100000000);
    }
    return true;
}

void Log(Port &port, int32_t handle, uint64_t now) {
    if (now < port.log_at) return;
    const bool first = !port.log_at;
    port.log_at = now + 5000000000;
    const uint32_t gaps = port.ring.gaps(), lowest = port.ring.TakeLowest();
    const uint64_t missing = port.ring.missing();
    if (!first)
        HeatLogDebug("audio", "port %d (type %d): %llu grains, %u gaps, %.0f ms silent, at least %d of %u frames waiting, game needed up to %.1f ms, "
                     "%llu times over 20 ms", handle, port.type, (unsigned long long)port.grains, gaps - port.logged_gaps,
                     double(missing - port.logged_missing) * 1000 / kRate, lowest == UINT32_MAX ? -1 : int(lowest), port.ring.ahead(),
                     double(port.worked_most) / 1e6, (unsigned long long)port.late);
    port.logged_gaps = gaps, port.logged_missing = missing;
    port.grains = port.late = port.worked_most = 0;
}

} // namespace

void Mix(float (*out)[2], uint32_t frames) {
    static float gain = 1;
    memset(out, 0, frames * sizeof out[0]);
    for (std::atomic<Port *> &each : ports) {
        Port *port = each.load(std::memory_order_acquire);
        if (!port || !port->open) continue;
        port->ring.Mix(out, frames);
        port->taken++;
        if (port->waiting.exchange(false)) host::WakeAll(&port->taken);
    }
    Limit(out, frames, &gain);
    last_taken = host::Now();
}

int32_t OpenPort(PortType type, uint32_t frames, uint32_t number) {
    Format format;
    if (!FormatOf(number & 0xFF, &format)) return kInvalidFormat;
    if (!frames || frames > kMostFrames) return kInvalidSize;
    std::lock_guard hold(opening);
    if (!std::exchange(device_runs, true)) StartDevice();
    for (int32_t i = 0; i < kPorts; i++) {
        Port *port = ports[i];
        if (port && port->open) continue;
        if (!port) port = new Port;
        port->ring.Reset();
        port->type = type, port->frames = frames, port->format = format;
        // The phone has no controller speaker: its sound joins the rest at the PS4's default level.
        port->gain = type == kController ? 11626 / 32768.0f : type == kAuxiliary ? 0 : 1;
        port->returned = port->worked_most = port->grains = port->late = port->logged_missing = port->log_at = 0;
        port->logged_gaps = 0;
        ports[i] = port;
        port->open = true;
        HeatLog("audio", "port %d: type %d, %u frames, %u channels, %s", i + 1, type, frames, format.channels, format.is_float ? "float" : "16-bit");
        return i + 1;
    }
    return kPortFull;
}

static const core::Reset reset([] {
    if (std::exchange(device_runs, false)) StopDevice();
    for (std::atomic<Port *> &each : ports)
        if (Port *port = each) port->open = port->waiting = false;
});

int32_t PlayGrain(int32_t handle, const void *samples) {
    Port *port = PortOf(handle);
    if (!port) return kInvalidPort;
    const uint64_t called = host::Now();
    if (port->type == kMain || port->type == kSpatial) {
        static thread_local bool done;
        if (!std::exchange(done, true)) BecomeAudioThread(port->frames);
    }
    if (port->returned) {
        const uint64_t worked = called - port->returned;
        port->worked_most = std::max(port->worked_most, worked);
        port->late += worked > 20000000;
    }
    const bool room = WaitForRoom(*port);
    if (!port->open) return kNotOpened;
    if (samples && room) {
        float stereo[kMostFrames][2];
        ToStereo(samples, port->format, port->gain, stereo, port->frames);
        port->ring.Write(stereo, port->frames);
        port->grains++;
    }
    port->returned = host::Now();
    Log(*port, handle, port->returned);
    return samples ? int32_t(port->frames) : 0;
}

int32_t GrainsThatFit(int32_t handle) {
    Port *port = PortOf(handle);
    if (!port) return kInvalidPort;
    const uint32_t limit = port->ring.Limit(port->frames), waiting = port->ring.waiting();
    return waiting < limit ? int32_t((limit - waiting) / port->frames) : 0;
}

int32_t ClosePort(int32_t handle) {
    std::lock_guard hold(opening);
    Port *port = PortOf(handle);
    if (!port) return kInvalidPort;
    port->open = false;
    port->taken++;
    host::WakeAll(&port->taken);
    return 0;
}

} // namespace audio

using namespace audio;

PS4(int32_t, sceAudioOutInit) { return 0; }
PS4(int32_t, sceAudioOutOpen, int32_t, int32_t type, int32_t, uint32_t frames, uint32_t rate, uint32_t format) {
    return rate == kRate ? OpenPort(PortType(type), frames, format) : int32_t(0x80260008);
}
PS4(int32_t, sceAudioOutOutput, int32_t port, const void *samples) { return PlayGrain(port, samples); }
PS4(int32_t, sceAudioOutClose, int32_t port) { return ClosePort(port); }

struct Output {
    int32_t port, unused;
    uint64_t samples;
};
PS4(int32_t, sceAudioOutOutputs, const Output *each, uint32_t count) {
    if (!each) return kInvalidPointer;
    if (!count || count > uint32_t(kPorts)) return kPortFull;
    for (uint32_t i = 0; i < count; i++)
        if (!PortOf(each[i].port)) return kInvalidPort;
    int32_t result = 0;
    for (uint32_t i = 0; i < count; i++) {
        const int32_t played = PlayGrain(each[i].port, guest::At(each[i].samples));
        if (played < 0) return played;
        if (!i) result = played;
    }
    return result;
}

struct PortState {
    uint16_t output;
    uint8_t channels, unused;
    int16_t volume;
    uint16_t reroutes;
    uint64_t flags, more[2];
};
PS4(int32_t, sceAudioOutGetPortState, int32_t handle, PortState *state) {
    if (!state) return kInvalidPointer;
    const Port *port = PortOf(handle);
    if (!port) return kInvalidPort;
    *state = {};
    state->volume = -1;
    switch (port->type) {
    case kVoice: case kPersonal: // headphones
        state->output = 0x40;
        state->channels = 1;
        break;
    case kController:
        state->output = 4;
        state->channels = 1;
        state->volume = 127;
        break;
    case kAuxiliary: state->output = 0x80; break;
    default: // television
        state->output = 1;
        state->channels = std::min<uint8_t>(port->format.channels, 2);
    }
    return 0;
}
