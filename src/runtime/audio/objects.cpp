// libSceAudio3d: sounds with a place around the listener ("objects") and ready-made mixes ("beds"),
// joined into one grain at a time. The console mixes for headphones or a television; here each object is
// shared among the seven speakers of a 7.1 system by its direction, and those are folded to stereo as
// ring.h does it with eight channels. Both steps are done at once: an object has a left and a right gain.
#include "ports.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/stop.h"
#include "ring.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

enum ObjectError : int32_t {
    kNoPort = int32_t(0x80EA0002), kNoObject = int32_t(0x80EA0003), kArgument = int32_t(0x80EA0004), kFull = int32_t(0x80EA0006),
    kNotReady = int32_t(0x80EA0007), kNotSupported = int32_t(0x80EA0008),
};
enum AttributeId : uint32_t {
    kSamples = 1, kPriority = 2, kPosition = 3, kSpread = 4, kGain = 5, kPassThrough = 6, kResetState = 7, kOwn = 8, kAmbisonics = 9, kRestricted = 10, kRoute = 11,
};
enum Mode : uint32_t { kNoAdvance = 0, kAdvance = 1, kAdvanceAndPush = 2 };
constexpr uint32_t kMostObjects = 512, kMostFrames = 2048;
constexpr float kShared = 0.70710678f, kPi = 3.14159265f; // -3 dB

using Stereo = float[2];

struct Attribute {
    uint32_t id, unused;
    uint64_t value, bytes;
};
struct Samples {
    uint32_t format, unused; // 0: 16-bit, 1: float
    uint64_t place;
    uint32_t count, unused2;
};

struct Queue { // of grains
    std::vector<float> data;
    uint32_t first = 0, count = 0;
};
struct Object {
    uint32_t id = 0; // 0: free
    float position[3] = {}, spread = 0, gain = 0;
    uint32_t pass_through = 0;
    Queue grains;

    void Reset() {
        memset(position, 0, sizeof position);
        spread = gain = 0;
        pass_through = 0;
        grains.first = grains.count = 0;
    }
};
struct Port {
    bool open = false;
    uint32_t frames = 0, depth = 0, users = 0, ids = 0; // users: threads that play a grain of it
    Mode mode = kNoAdvance;
    int32_t output = 0;
    std::vector<Object> objects;
    Queue beds, mixed;

    float *Place(Queue &queue, uint32_t index, uint32_t channels) { return queue.data.data() + size_t((queue.first + index) % depth) * frames * channels; }
    void Take(Queue &queue) { queue.first = (queue.first + 1) % depth, queue.count--; }
};

std::mutex lock;
std::condition_variable left;
bool started = false;
Port ports[4];
const core::Reset reset([] {
    started = false;
    for (Port &port : ports) port = {};
});

Port *PortOf(uint32_t id) { return started && id < std::size(ports) && ports[id].open ? &ports[id] : nullptr; }

// How much of the object goes left and right.
void Gains(const Object &object, float (&to)[2]) {
    if (object.pass_through) {
        to[0] = object.pass_through == 1 ? object.gain : 0;
        to[1] = object.pass_through == 2 ? object.gain : 0;
        return;
    }
    // The speakers by angle, 0 ahead and growing to the right, with their parts of left and right.
    static constexpr struct { float angle, left, right; } kSpeakers[] = {
        {0, kShared, kShared}, {30, 0, 1}, {90, 0, kShared}, {150, 0, kShared}, {210, kShared, 0}, {270, kShared, 0}, {330, 1, 0}, {360, kShared, kShared}};
    const float x = object.position[0], z = object.position[2];
    const bool here = std::fabs(x) < 1e-6f && std::fabs(z) < 1e-6f;
    const float wide = here ? 1 : std::clamp(object.spread / (2 * kPi), 0.0f, 1.0f); // 1: from everywhere
    float power[7] = {};
    if (!here) {
        float angle = std::atan2(x, z) * 180 / kPi;
        if (angle < 0) angle += 360;
        uint32_t i = 0;
        while (i < 6 && angle >= kSpeakers[i + 1].angle) i++;
        const float part = std::clamp((angle - kSpeakers[i].angle) / (kSpeakers[i + 1].angle - kSpeakers[i].angle), 0.0f, 1.0f) * kPi / 2;
        power[i] = std::cos(part) * std::cos(part);
        power[(i + 1) % 7] = std::sin(part) * std::sin(part);
    }
    to[0] = to[1] = 0;
    for (uint32_t i = 0; i < 7; i++) {
        const float gain = std::sqrt(power[i] * (1 - wide) + wide / 7) * object.gain;
        to[0] += gain * kSpeakers[i].left;
        to[1] += gain * kSpeakers[i].right;
    }
}

void MixGrain(Port &port) {
    Stereo *to = reinterpret_cast<Stereo *>(port.Place(port.mixed, port.mixed.count, 2));
    if (port.beds.count) {
        memcpy(to, port.Place(port.beds, 0, 2), port.frames * sizeof(Stereo));
        port.Take(port.beds);
    } else {
        memset(to, 0, port.frames * sizeof(Stereo));
    }
    for (Object &object : port.objects) {
        if (!object.id || !object.grains.count) continue;
        float gains[2];
        Gains(object, gains);
        const float *from = port.Place(object.grains, 0, 1);
        if (gains[0] != 0 || gains[1] != 0)
            for (uint32_t i = 0; i < port.frames; i++) to[i][0] += from[i] * gains[0], to[i][1] += from[i] * gains[1];
        port.Take(object.grains);
    }
    port.mixed.count++;
}

// Plays the mixed grains, or only as many as fit without waiting. The lock is not held meanwhile.
int32_t Play(Port &port, std::unique_lock<std::mutex> &hold, bool wait) {
    if (!port.output) {
        const int32_t output = audio::OpenPort(audio::kSpatial, port.frames, 4); // float, stereo
        if (output < 0) return output;
        port.output = output;
    }
    int32_t result = 0;
    port.users++;
    while (result >= 0 && port.open && port.mixed.count && (wait || audio::GrainsThatFit(port.output) > 0)) {
        Stereo grain[kMostFrames];
        memcpy(grain, port.Place(port.mixed, 0, 2), port.frames * sizeof(Stereo));
        port.Take(port.mixed);
        const int32_t output = port.output;
        hold.unlock();
        result = audio::PlayGrain(output, grain);
        hold.lock();
    }
    if (!port.open) result = kNoPort;
    if (!--port.users) left.notify_all();
    return std::min(result, 0);
}

void Close(Port &port, std::unique_lock<std::mutex> &hold) {
    port.open = false;
    if (port.output) audio::ClosePort(port.output); // also ends the waiting
    host::WaitUntil(left, hold, [&] { return !port.users; });
    port = {};
}

float Sample(const void *from, bool is_float, size_t index) {
    if (!is_float) return static_cast<const int16_t *>(from)[index] * (1.0f / 32768);
    const float value = static_cast<const float *>(from)[index];
    return std::isfinite(value) ? value : 0;
}

// Whether the attribute can be set; counts the grains it brings.
int32_t Check(const Port &port, const Attribute &attribute, uint32_t *grains) {
    const float *value = guest::At<float>(attribute.value);
    const auto number = [&] { return value && attribute.bytes == 4; };
    switch (attribute.id) {
    case kResetState: case kOwn: return 0;
    case kSamples: {
        const Samples *samples = guest::At<Samples>(attribute.value);
        if (!samples || attribute.bytes < sizeof(Samples) || samples->format > 1 || !samples->place || !samples->count || samples->count > port.depth * port.frames)
            return kArgument;
        *grains += (samples->count + port.frames - 1) / port.frames;
        return 0;
    }
    case kPosition: return value && attribute.bytes == 12 && std::isfinite(value[0] + value[1] + value[2]) ? 0 : kArgument;
    case kSpread: case kGain: return number() && std::isfinite(*value) && *value >= 0 ? 0 : kArgument;
    case kPassThrough: return number() && *guest::At<uint32_t>(attribute.value) <= 2 ? 0 : kArgument;
    case kAmbisonics: return !number() ? kArgument : *guest::At<uint32_t>(attribute.value) == UINT32_MAX ? 0 : kNotSupported;
    case kPriority: case kRestricted: case kRoute: return number() ? 0 : kArgument;
    default: return kArgument;
    }
}

void Set(Port &port, Object &object, const Attribute &attribute) {
    const void *value = guest::At(attribute.value);
    switch (attribute.id) {
    case kSamples: {
        const Samples samples = *static_cast<const Samples *>(value);
        const void *from = guest::At(samples.place);
        if (object.grains.data.empty()) object.grains.data.resize(size_t(port.depth) * port.frames);
        for (uint32_t at = 0; at < samples.count; at += port.frames) {
            float *to = port.Place(object.grains, object.grains.count++, 1);
            for (uint32_t i = 0; i < port.frames; i++) to[i] = at + i < samples.count ? Sample(from, samples.format, at + i) : 0;
        }
        break;
    }
    case kPosition: memcpy(object.position, value, 12); break;
    case kSpread: memcpy(&object.spread, value, 4); break;
    case kGain: memcpy(&object.gain, value, 4); break;
    case kPassThrough: memcpy(&object.pass_through, value, 4); break;
    default: break; // everything is played, so a priority changes nothing
    }
}

struct Setup {
    uint64_t bytes;
    uint32_t frames, rate, objects, depth, mode, unused, beds;
};

} // namespace

PS4(int32_t, sceAudio3dInitialize, int64_t reserved) {
    std::lock_guard hold(lock);
    if (reserved) return kArgument;
    return std::exchange(started, true) ? kNotReady : 0;
}
PS4(int32_t, sceAudio3dTerminate) {
    std::unique_lock hold(lock);
    if (!started) return kNotReady;
    for (Port &port : ports)
        if (port.open) Close(port, hold);
    started = false;
    return 0;
}
PS4(int32_t, sceAudio3dPortOpen, int32_t user, const Setup *setup, uint32_t *id) {
    if (!id) return kArgument;
    *id = UINT32_MAX;
    if (user != 0xFF || !setup) return kArgument;
    // Older games give a shorter form; what is missing has these values.
    uint32_t objects = kMostObjects, depth = 2;
    Mode mode = kNoAdvance;
    const uint64_t bytes = setup->bytes & ~7ull;
    if (bytes < 0x10 || bytes > 0x28) return kArgument;
    if (bytes >= 0x18) objects = std::min(setup->objects, kMostObjects), depth = setup->depth, mode = kAdvance;
    if (bytes >= 0x20) mode = Mode(setup->mode);
    if (setup->rate || setup->frames < 0x100 || setup->frames & 0xFF || setup->frames > kMostFrames || !objects || !depth || depth > 64 || mode > kAdvanceAndPush)
        return kArgument;
    std::lock_guard hold(lock);
    if (!started) return kNotReady;
    for (Port &port : ports) {
        if (port.open || port.users) continue;
        port = {};
        port.frames = setup->frames, port.depth = depth, port.mode = mode;
        port.objects.resize(objects);
        port.beds.data.resize(size_t(depth) * port.frames * 2);
        port.mixed.data.resize(size_t(depth) * port.frames * 2);
        port.open = true;
        *id = uint32_t(&port - ports);
        HeatLog("audio", "3D port %u: %u frames, %u objects, %u grains, mode %u", *id, port.frames, objects, depth, mode);
        return 0;
    }
    return kFull;
}
PS4(int32_t, sceAudio3dPortClose, uint32_t id) {
    std::unique_lock hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    Close(*port, hold);
    return 0;
}
PS4(int32_t, sceAudio3dPortGetAttributesSupported, uint32_t id, uint32_t *attributes, uint32_t *count) {
    static constexpr uint32_t kSupported[] = {kSamples, kPriority, kPosition, kSpread, kGain, kPassThrough, kResetState};
    if (!count) return kArgument;
    std::lock_guard hold(lock);
    if (!PortOf(id)) return kNoPort;
    *count = attributes ? std::min(*count, uint32_t(std::size(kSupported))) : uint32_t(std::size(kSupported));
    if (attributes) memcpy(attributes, kSupported, *count * 4);
    return 0;
}
PS4(int32_t, sceAudio3dPortAdvance, uint32_t id) {
    std::unique_lock hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    if (port->mode == kNoAdvance) return kNotSupported;
    if (port->mixed.count >= port->depth) return kNotReady;
    MixGrain(*port);
    return port->mode == kAdvance ? Play(*port, hold, true) : 0;
}
PS4(int32_t, sceAudio3dPortPush, uint32_t id, uint32_t wait) {
    if (wait > 1) return kArgument;
    std::unique_lock hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    return port->mode == kAdvanceAndPush ? Play(*port, hold, wait) : kNotSupported;
}
PS4(int32_t, sceAudio3dObjectReserve, uint32_t id, uint32_t *object) {
    if (!object) return kArgument;
    *object = UINT32_MAX;
    std::lock_guard hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    const auto free = std::find_if(port->objects.begin(), port->objects.end(), [](const Object &each) { return !each.id; });
    if (free == port->objects.end()) return kFull;
    port->ids = port->ids % 0x7FFFFE + 1;
    free->Reset();
    *object = free->id = port->ids << 9 | uint32_t(free - port->objects.begin());
    return 0;
}
PS4(int32_t, sceAudio3dObjectSetAttributes, uint32_t id, uint32_t number, uint64_t count, const Attribute *attributes) {
    std::lock_guard hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    if (!count || !attributes) return kArgument;
    const uint32_t slot = number & (kMostObjects - 1);
    if (slot >= port->objects.size() || port->objects[slot].id != number) return kNoObject;
    Object &object = port->objects[slot];
    // All or nothing.
    uint32_t grains = 0;
    bool reset = false;
    for (uint64_t i = 0; i < count; i++) {
        if (const int32_t error = Check(*port, attributes[i], &grains)) return error;
        reset |= attributes[i].id == kResetState;
    }
    if ((reset ? 0 : object.grains.count) + grains > port->depth) return kNotReady;
    if (reset) object.Reset();
    for (uint64_t i = 0; i < count; i++) Set(*port, object, attributes[i]);
    return 0;
}
PS4(int32_t, sceAudio3dBedWrite, uint32_t id, uint32_t channels, uint32_t format, const void *samples, uint32_t frames) {
    if (format > 1 || (channels != 2 && channels != 6 && channels != 8) || !samples || !frames) return kArgument;
    std::lock_guard hold(lock);
    Port *port = PortOf(id);
    if (!port) return kNoPort;
    if (frames > port->frames) return kArgument;
    if (port->beds.count >= port->depth) return kNotReady;
    Stereo *to = reinterpret_cast<Stereo *>(port->Place(port->beds, port->beds.count++, 2));
    memset(to + frames, 0, (port->frames - frames) * sizeof(Stereo));
    if (channels != 6) {
        audio::ToStereo(samples, {uint8_t(channels), format == 1}, 1, to, frames);
        return 0;
    }
    for (uint32_t i = 0; i < frames; i++) { // left, right, centre, bass, left and right behind
        const auto sample = [&](uint32_t channel) { return Sample(samples, format, size_t(i) * 6 + channel); };
        to[i][0] = sample(0) + kShared * (sample(2) + sample(4));
        to[i][1] = sample(1) + kShared * (sample(2) + sample(5));
    }
    return 0;
}
