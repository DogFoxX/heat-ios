// Voice chat and the microphone: there but silent, as on a console without a headset.
#include "../core/call.h"
#include "../core/reset.h"
#include "../host/host.h"

#include <cstring>
#include <mutex>

namespace {

constexpr int32_t kNotStarted = int32_t(0x804E0801), kStarted = int32_t(0x804E0802), kNoPort = int32_t(0x804E0804), kArgument = int32_t(0x804E0805),
                  kTopology = int32_t(0x804E0807), kFull = int32_t(0x804E0808);
constexpr uint32_t kPorts = 64;

std::mutex lock;
bool started = false;
int32_t ports[kPorts]; // type + 1, or 0

int32_t Check(uint32_t port) {
    if (!started) return kNotStarted;
    return port < kPorts && ports[port] ? 0 : kNoPort;
}

struct PortInfo {
    int32_t type, state;
    uint64_t edge;
    uint32_t bytes, frame;
    uint16_t edges, reserved;
};

} // namespace

PS4(int32_t, sceVoiceInit, const void *parameters) {
    std::lock_guard hold(lock);
    if (started) return kStarted;
    if (!parameters) return kArgument;
    memset(ports, 0, sizeof(ports));
    started = true;
    return 0;
}
PS4(int32_t, sceVoiceEnd) {
    std::lock_guard hold(lock);
    if (!started) return kNotStarted;
    started = false;
    return 0;
}
PS4(int32_t, sceVoiceStart, const uint64_t *parameters) { return !started ? kNotStarted : parameters && parameters[0] ? 0 : kArgument; }
PS4(int32_t, sceVoiceStop) { return started ? 0 : kNotStarted; }
PS4(int32_t, sceVoiceSetThreadsParams) { return started ? 0 : kNotStarted; }
PS4(int32_t, sceVoiceCreatePort, int32_t *port, const int32_t *parameters) {
    std::lock_guard hold(lock);
    if (!started) return kNotStarted;
    if (!port || !parameters || *parameters < 0 || *parameters > 5) return kArgument;
    for (uint32_t i = 0; i < kPorts; i++) {
        if (ports[i]) continue;
        ports[i] = *parameters + 1;
        *port = int32_t(i);
        return 0;
    }
    return kFull;
}
PS4(int32_t, sceVoiceDeletePort, uint32_t port) {
    std::lock_guard hold(lock);
    const int32_t error = Check(port);
    if (!error) ports[port] = 0;
    return error;
}
PS4(int32_t, sceVoiceConnectIPortToOPort, uint32_t in, uint32_t out) { return !started ? kNotStarted : Check(in) || Check(out) ? kTopology : 0; }
PS4(int32_t, sceVoiceDisconnectIPortFromOPort, uint32_t in, uint32_t out) { return !started ? kNotStarted : Check(in) || Check(out) ? kTopology : 0; }
PS4(int32_t, sceVoiceResetPort, uint32_t port) { return Check(port); }
PS4(int32_t, sceVoiceSetBitRate, uint32_t port) { return Check(port); }
PS4(int32_t, sceVoiceGetPortInfo, uint32_t port, PortInfo *info) {
    if (const int32_t error = Check(port)) return error == kNoPort ? kTopology : error;
    if (!info) return kArgument;
    info->type = ports[port] - 1;
    info->state = 0;
    info->bytes = 0;
    info->frame = 1;
    info->edges = info->reserved = 0;
    return 0;
}
PS4(int32_t, sceVoiceGetPortAttr, uint32_t port, int32_t what, void *value, uint32_t bytes) {
    if (const int32_t error = Check(port)) return error;
    if (!value || (bytes != 1 && bytes != 2 && bytes != 4)) return kArgument;
    memset(value, 0, bytes);
    if (what == 1002 && bytes == 4) *static_cast<uint32_t *>(value) = 1; // no microphone
    return 0;
}
PS4(int32_t, sceVoiceGetResourceInfo, uint64_t *info) {
    if (!started) return kNotStarted;
    if (!info) return kArgument;
    *info = 0;
    return 0;
}
PS4(int32_t, sceVoiceReadFromOPort, uint32_t port, const void *data, uint32_t *bytes) {
    if (const int32_t error = Check(port)) return error;
    if (!data || !bytes) return kArgument;
    *bytes = 0;
    return ports[port] == 4 || ports[port] == 5 ? 0 : kTopology;
}
PS4(int32_t, sceVoiceWriteToIPort, uint32_t port, const void *data, uint32_t *bytes) {
    if (const int32_t error = Check(port)) return error;
    return data && bytes ? 0 : kArgument;
}

// --- Microphone ---------------------------------------------------------------------------------

namespace {
struct Microphone {
    uint32_t frames = 0, rate = 0, channels = 0;
    uint64_t next = 0;
} microphones[7];
const core::Reset reset([] {
    started = false;
    memset(ports, 0, sizeof ports);
    for (Microphone &microphone : microphones) microphone = {};
});

Microphone *OfHandle(int32_t handle) {
    const uint32_t number = uint32_t(handle) & 0xFF;
    return (uint32_t(handle) >> 28) == 3 && number < 7 && microphones[number].frames ? &microphones[number] : nullptr;
}
constexpr int32_t kNoMicrophone = int32_t(0x80260101);
} // namespace

PS4(int32_t, sceAudioInOpen, int32_t, uint32_t type, uint32_t, uint32_t frames, uint32_t rate, uint32_t format) {
    if (!frames || frames > 2048) return int32_t(0x80260102);
    if (format != 0 && format != 2) return int32_t(0x80260106);
    if (rate != 16000 && rate != 48000) return int32_t(0x80260103);
    std::lock_guard hold(lock);
    for (uint32_t i = 0; i < 7; i++) {
        if (microphones[i].frames) continue;
        microphones[i] = {frames, rate, format ? 2u : 1u, 0};
        return int32_t(0x30000000 | (type & 0xFF) << 16 | i);
    }
    return int32_t(0x80260107);
}
PS4(int32_t, sceAudioInClose, int32_t handle) {
    std::lock_guard hold(lock);
    Microphone *const m = OfHandle(handle);
    if (!m) return kNoMicrophone;
    m->frames = 0;
    return 0;
}
PS4(int32_t, sceAudioInGetSilentState, int32_t handle) { return OfHandle(handle) ? 1 : kNoMicrophone; }
PS4(int32_t, sceAudioInIsSharedDevice) { return 0; }
// Silence, at the speed at which sound would come.
PS4(int32_t, sceAudioInInput, int32_t handle, void *to) {
    Microphone *const m = OfHandle(handle);
    if (!m) return kNoMicrophone;
    if (!to) return int32_t(0x80260105);
    const uint64_t now = host::Now(), length = uint64_t(m->frames) * 1000000000 / m->rate;
    if (m->next < now) m->next = now;
    m->next += length;
    if (m->next > now) host::Sleep(m->next - now);
    memset(to, 0, m->frames * m->channels * 2);
    return int32_t(m->frames);
}
