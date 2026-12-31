// libSceGnmDriver: writes commands into the game's command buffers (packets as the PS4's chip reads
// them, see gpu/command_reader.cpp), and hands finished buffers to the renderer.
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../game/game.h"
#include "../gpu/game_renderer.h"
#include "../host/host.h"
#include "../kernel/errors.h"
#include "../kernel/events.h"
#include "../kernel/memory.h"
#include "display.h"

#include <atomic>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <vector>

namespace {

// --- Writing packets ----------------------------------------------------------------------------

enum Operation : uint32_t {
    kNothing = 0x10, kClearState = 0x12, kDispatchDirect = 0x15, kDispatchIndirect = 0x16, kDrawIndirect = 0x24, kDrawIndexIndirect = 0x25,
    kDrawIndex = 0x27, kDrawIndexAuto = 0x2D, kInstances = 0x2F, kWriteData = 0x37, kDrawIndexIndirectCount = 0x3A, kWaitMemory = 0x3C,
    kEndOfPipe = 0x47, kAcquireMemory = 0x58, kContext = 0x69, kShader = 0x76, kUserConfig = 0x79,
};
constexpr uint32_t kCompute = 2, kPredicate = 1; // bits of a packet's first word

constexpr uint32_t Header(uint32_t operation, uint32_t words, uint32_t bits = 0) { return 0xC0000000 | (words - 1) << 16 | operation << 8 | bits; }

// Fills `size` words at the place: what is left at the end becomes a packet that does nothing.
class Packets {
  public:
    Packets(uint32_t *place, uint32_t size) : at_(place), end_(place + size) {}
    ~Packets() {
        const auto left = uint32_t(end_ - at_);
        if (left == 1) *at_ = 0x80000000;
        if (left < 2) return;
        memset(at_, 0, left * 4);
        *at_ = Header(kNothing, left - 1);
    }
    void Add(uint32_t operation, std::initializer_list<uint32_t> words, uint32_t bits = 0) {
        *at_++ = Header(operation, uint32_t(words.size()), bits);
        for (const uint32_t word : words) *at_++ = word;
    }

  private:
    uint32_t *at_, *end_;
};

constexpr int32_t kRefused = -1;
constexpr uint32_t Low(uint64_t value) { return uint32_t(value); }
constexpr uint32_t High(uint64_t value) { return uint32_t(value >> 32); }

struct Set {
    uint32_t kind, place, value;
};
// The state that the PS4's system gives a game to begin with.
constexpr Set kFirstShaderState[] = {
    {kShader, 0x216, ~0u}, {kShader, 0x217, ~0u}, {kShader, 0x215, 0}, {kShader, 7, 0x1701FF}, {kShader, 0x46, 0x1701FD},
    {kShader, 0x87, 0x1701FF}, {kShader, 0xC7, 0x1701FD}, {kShader, 0x107, 0x17}, {kShader, 0x147, 0x1701FD}, {kShader, 0x47, 0x1C},
    {kUserConfig, 0x200, 0xE0000000},
};
constexpr Set kFirstContext[] = {
    {kContext, 0x2F9, 0x2D}, {kContext, 0x282, 8}, {kContext, 0x280, 0x80008}, {kContext, 0x281, 0xFFFF0000}, {kContext, 0x204, 0},
    {kContext, 0x206, 0x43F}, {kContext, 0x83, 0xFFFF}, {kContext, 0x317, 0x10}, {kContext, 0x2FA, 0x3F800000}, {kContext, 0x2FC, 0x3F800000},
    {kContext, 0x2FB, 0x3F800000}, {kContext, 0x2FD, 0x3F800000}, {kContext, 0x202, 0xCC0010}, {kContext, 0x30E, ~0u}, {kContext, 0x30F, ~0u},
    {kContext, 0x1B1, 2}, {kContext, 0x101, 0}, {kContext, 0x100, ~0u}, {kContext, 0x103, 0}, {kContext, 0x284, 0}, {kContext, 0x290, 0},
    {kContext, 0x2AE, 0}, {kContext, 0x102, 0}, {kContext, 0x292, 0}, {kContext, 0x293, 0x6020000}, {kContext, 0x2F8, 0}, {kContext, 0x2DE, 0x1E9},
    {kContext, 0x295, 0x100}, {kContext, 0x296, 0x100}, {kContext, 0x297, 4}, {kContext, 0x2AA, 0xFF},
};
constexpr uint32_t kStateWords = 0x100;

// Which user data an indirect draw fills in, by shader stage.
constexpr uint32_t kStageData[] = {0, 0, 0x4C, 0, 0xCC, 0, 0x14C};
uint32_t DataPlace(uint32_t stage, uint32_t data) { return data ? data + kStageData[stage] : 0; }

int32_t WriteIndirect(uint32_t operation, uint32_t source, uint32_t *place, uint32_t size, uint32_t offset, uint32_t stage, uint32_t vertex, uint32_t instance, uint32_t flags) {
    if (!place || size != 9 || stage >= 7 || vertex >= 16 || instance >= 16) return kRefused;
    Packets(place, size).Add(operation, {offset, DataPlace(stage, vertex), DataPlace(stage, instance), source}, flags & kPredicate);
    return 0;
}

int32_t WriteText(uint32_t kind, uint32_t *place, uint32_t size, const char *text) {
    if (!place || !text) return kRefused;
    const auto length = uint32_t(strlen(text));
    const uint32_t words = (length + 8) / 4 + (length + 12) / 8 * 2;
    if (words + 2 != size) return kRefused;
    memset(place, 0, size * 4);
    place[0] = Header(kNothing, words + 1);
    place[1] = kind;
    memcpy(place + 2, text, length);
    return 0;
}

} // namespace

PS4(uint32_t, sceGnmDrawInitDefaultHardwareState350, uint32_t *place, uint32_t size) {
    if (!place || size < kStateWords) return 0;
    Packets packets(place, kStateWords);
    packets.Add(kClearState, {0});
    for (const Set &set : kFirstShaderState) packets.Add(set.kind, {set.place, set.value});
    for (const Set &set : kFirstContext) packets.Add(set.kind, {set.place, set.value});
    packets.Add(kInstances, {1});
    return kStateWords;
}
PS4(uint32_t, sceGnmDrawInitToDefaultContextState400, uint32_t *place, uint32_t size) {
    if (!place || size != kStateWords) return 0;
    Packets packets(place, kStateWords);
    packets.Add(0x28, {0x80000000, 0x80000000}); // loads no state from memory
    packets.Add(kClearState, {0});
    for (const Set &set : kFirstContext) packets.Add(set.kind, {set.place, set.value});
    packets.Add(kInstances, {1});
    return kStateWords;
}
PS4(uint32_t, sceGnmDispatchInitDefaultHardwareState, uint32_t *place, uint32_t size) {
    if (!place || size < kStateWords) return 0;
    Packets packets(place, kStateWords);
    packets.Add(kShader, {0x216, ~0u}, kCompute);
    packets.Add(kShader, {0x217, ~0u}, kCompute);
    packets.Add(kShader, {0x215, 0x170}, kCompute);
    packets.Add(kAcquireMemory, {0x28000000, 0, 0, 0, 0, 10});
    return kStateWords;
}

// --- Shaders ------------------------------------------------------------------------------------
// The registers come from the shader's file: address, 0, resources 1 and 2, then those of its stage.

PS4(int32_t, sceGnmSetVsShader, uint32_t *place, uint32_t size, const uint32_t *shader, uint32_t modifier) {
    constexpr uint32_t kKeep = 0xFCFFFC3F;
    if (!place || size < 29 || !shader || shader[1] || modifier & kKeep) return kRefused;
    Packets packets(place, 29);
    packets.Add(kShader, {0x48, shader[0], 0});
    packets.Add(kShader, {0x4A, modifier ? (shader[2] & kKeep) | modifier : shader[2], shader[3]});
    packets.Add(kContext, {0x207, shader[6]});
    packets.Add(kContext, {0x1B1, shader[4]});
    packets.Add(kContext, {0x1C3, shader[5]});
    return 0;
}
PS4_ALSO(sceGnmUpdateVsShader, sceGnmSetVsShader)

PS4(int32_t, sceGnmSetPsShader350, uint32_t *place, uint32_t size, const uint32_t *shader) {
    if (!place || size < 40) return kRefused;
    if (shader && shader[1]) return kRefused;
    Packets packets(place, 40);
    if (!shader) {
        packets.Add(kShader, {8, 0, 0});
        packets.Add(kContext, {0x203, 0});
        packets.Add(kContext, {0x8F, 0xF});
        return 0;
    }
    packets.Add(kShader, {8, shader[0], 0});
    packets.Add(kShader, {10, shader[2], shader[3]});
    packets.Add(kContext, {0x1C4, shader[4], shader[5]});
    packets.Add(kContext, {0x1B3, shader[6], shader[7]});
    packets.Add(kContext, {0x1B6, shader[8]});
    packets.Add(kContext, {0x1B8, shader[9]});
    packets.Add(kContext, {0x203, shader[10]});
    packets.Add(kContext, {0x8F, shader[11]});
    return 0;
}
PS4_ALSO(sceGnmUpdatePsShader350, sceGnmSetPsShader350)

PS4(int32_t, sceGnmSetCsShaderWithModifier, uint32_t *place, uint32_t size, const uint32_t *shader, uint32_t modifier) {
    constexpr uint32_t kKeep = 0xFFFFFC3F;
    if (!place || size < 25 || !shader || shader[1] || modifier & kKeep) return kRefused;
    Packets packets(place, 25);
    packets.Add(kShader, {0x20C, shader[0], 0}, kCompute);
    packets.Add(kShader, {0x212, modifier ? (shader[2] & kKeep) | modifier : shader[2], shader[3]}, kCompute);
    packets.Add(kShader, {0x207, shader[4], shader[5], shader[6]}, kCompute);
    return 0;
}

PS4(int32_t, sceGnmSetLsShader, uint32_t *place, uint32_t size, const uint32_t *shader, uint32_t modifier) {
    const uint32_t keep = modifier & 0xFFFFFC3F ? 0xFCFFFC3F : 0xFFFFFC3F;
    if (!place || size < 23 || !shader || shader[1] || modifier & keep) return kRefused;
    {
        Packets packets(place, 20);
        packets.Add(kShader, {0x148, shader[0], 0});
        packets.Add(kShader, {0x14A, modifier ? (shader[2] & keep) | modifier : shader[2], shader[3]});
    }
    Packets(place + 20, 3).Add(kShader, {0x14B, shader[3]});
    return 0;
}

PS4(int32_t, sceGnmSetHsShader, uint32_t *place, uint32_t size, const uint32_t *shader, uint32_t patches) {
    if (!place || size < 30 || !shader || shader[1]) return kRefused;
    Packets packets(place, 30);
    packets.Add(kShader, {0x108, shader[0], 0});
    packets.Add(kShader, {0x10A, shader[2], shader[3]});
    packets.Add(kContext, {0x286, shader[5], shader[6]});
    packets.Add(kContext, {0x2DB, shader[4]});
    packets.Add(kContext, {0x2D6, patches});
    return 0;
}
PS4_ALSO(sceGnmUpdateHsShader, sceGnmSetHsShader)

PS4(int32_t, sceGnmSetVgtControl, uint32_t *place, uint32_t size, uint32_t value) {
    if (!place || size < 3) return kRefused;
    Packets(place, 3).Add(kContext, {0x2DE, value});
    return 0;
}

// --- Drawing and computing ----------------------------------------------------------------------

PS4(int32_t, sceGnmDrawIndex, uint32_t *place, uint32_t size, uint32_t count, uint64_t indices, uint32_t flags) {
    if (!place || size != 10 || !indices || indices & 1 || flags & 0x1FFFFFFE) return kRefused;
    Packets(place, size).Add(kDrawIndex, {count, Low(indices), High(indices), count, 0});
    return 0;
}
PS4(int32_t, sceGnmDrawIndexAuto, uint32_t *place, uint32_t size, uint32_t count, uint32_t flags) {
    if (!place || size != 7 || flags & 0x1FFFFFFE) return kRefused;
    Packets(place, size).Add(kDrawIndexAuto, {count, 2});
    return 0;
}
PS4(int32_t, sceGnmDrawIndirect, uint32_t *place, uint32_t size, uint32_t offset, uint32_t stage, uint32_t vertex, uint32_t instance, uint32_t flags) {
    return WriteIndirect(kDrawIndirect, 2, place, size, offset, stage, vertex, instance, flags);
}
PS4(int32_t, sceGnmDrawIndexIndirect, uint32_t *place, uint32_t size, uint32_t offset, uint32_t stage, uint32_t vertex, uint32_t instance, uint32_t flags) {
    return WriteIndirect(kDrawIndexIndirect, 0, place, size, offset, stage, vertex, instance, flags);
}
PS4(int32_t, sceGnmDrawIndexIndirectCountMulti, uint32_t *place, uint32_t size, uint32_t offset, uint32_t most, uint64_t count, uint32_t stage, uint32_t vertex, uint32_t instance, uint32_t flags) {
    if (!place || size != 16 || stage >= 7 || vertex >= 16 || instance >= 16) return kRefused;
    Packets packets(place, size);
    packets.Add(kNothing, {0, 0});
    packets.Add(kDrawIndexIndirectCount, {offset, DataPlace(stage, vertex), DataPlace(stage, instance), count ? 1u << 30 : 0, most, Low(count), High(count), 20, 0},
                flags & kPredicate);
    return 0;
}

PS4(int32_t, sceGnmDispatchDirect, uint32_t *place, uint32_t size, uint32_t x, uint32_t y, uint32_t z, uint32_t flags) {
    if (!place || size != 9) return kRefused;
    Packets(place, size).Add(kDispatchDirect, {x, y, z, (flags & 0x18) | 1}, kCompute | (flags & kPredicate));
    return 0;
}
PS4(int32_t, sceGnmDispatchIndirect, uint32_t *place, uint32_t size, uint32_t offset, uint32_t flags) {
    if (!place || size != 7) return kRefused;
    Packets(place, size).Add(kDispatchIndirect, {offset, (flags & 0x18) | 1}, kCompute | (flags & kPredicate));
    return 0;
}
PS4(int32_t, sceGnmDispatchIndirectOnMec, uint32_t *place, uint32_t size, uint64_t arguments, uint32_t flags) {
    if (!place || size != 8 || !arguments || arguments & 3) return kRefused;
    Packets(place, size).Add(kDispatchIndirect, {Low(arguments), High(arguments), (flags & 0x18) | 1}, kCompute | (flags & kPredicate));
    return 0;
}

PS4(int32_t, sceGnmComputeWaitOnAddress, uint32_t *place, uint32_t size, uint64_t address, uint32_t mask, uint32_t function, uint32_t reference) {
    if (!place || (size && size < 14)) return kRefused;
    Packets packets(place, 14);
    packets.Add(kNothing, {0, 0});
    packets.Add(kWaitMemory, {(function & 7) | 0x10, Low(address), High(address), reference, mask, 10});
    return 0;
}
// Waits until the display shows another buffer.
PS4(int32_t, sceGnmInsertWaitFlipDone, uint32_t *place, uint32_t size, int32_t display, uint32_t buffer) {
    const uint64_t label = console::FlipLabel(display, buffer);
    if (!place || size < 7 || !label) return kRefused;
    Packets(place, 7).Add(kWaitMemory, {0x13, Low(label), High(label), 0, ~0u, 10});
    return 0;
}

// --- Notes for tools ----------------------------------------------------------------------------

PS4(int32_t, sceGnmInsertPushMarker, uint32_t *place, uint32_t size, const char *text) { return WriteText(1, place, size, text); }
PS4(int32_t, sceGnmInsertSetMarker, uint32_t *place, uint32_t size, const char *text) { return WriteText(4, place, size, text); }
PS4(int32_t, sceGnmInsertPopMarker, uint32_t *place, uint32_t size) {
    if (!place || size != 6) return kRefused;
    Packets(place, size).Add(kNothing, {2, 0, 0, 0, 0});
    return 0;
}
PS4(int32_t, sceGnmInsertDingDongMarker, uint32_t *place, uint32_t size) {
    if (!place || size != 4) return kRefused;
    Packets(place, size).Add(kNothing, {0, 0, 0});
    return 0;
}

#define ALWAYS(Result, name, value) PS4(Result, name) { return value; }
constexpr int32_t kFailure = int32_t(0x80D10000), kNoValidation = int32_t(0x80D10001), kInvalidArguments = int32_t(0x80D11000);
// Consoles for players have none of these.
ALWAYS(int32_t, sceGnmRegisterOwner, kFailure)
ALWAYS(int32_t, sceGnmRegisterOwnerForSystem, kFailure)
ALWAYS(int32_t, sceGnmRegisterResource, kFailure)
ALWAYS(int32_t, sceGnmUnregisterOwnerAndResources, kFailure)
ALWAYS(int32_t, sceGnmUnregisterResource, kFailure)
ALWAYS(int32_t, sceGnmValidateDisableDiagnostics, kNoValidation)
ALWAYS(int32_t, sceGnmValidateDispatchCommandBuffers, kNoValidation)
ALWAYS(int32_t, sceGnmValidateDrawCommandBuffers, kNoValidation)
ALWAYS(int32_t, sceGnmValidateOnSubmitEnabled, 0)
ALWAYS(int32_t, sceGnmDriverCaptureInProgress, 0)
ALWAYS(int32_t, sceGnmDebugHardwareStatus, 0)

// --- Submitting ---------------------------------------------------------------------------------

namespace {

constexpr uint32_t kMostBytes = 0x3FFFFC;

int32_t Check(uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants, const uint32_t *constant_bytes) {
    if (!count) return 0;
    if (!buffers || !bytes || (constant_bytes && !constants)) return kInvalidArguments;
    for (uint32_t i = 0; i < count; i++) {
        if (!bytes[i] || bytes[i] > kMostBytes || (constant_bytes && constant_bytes[i] > kMostBytes)) return kInvalidArguments;
        static std::atomic<bool> said;
        if (constant_bytes && constant_bytes[i] && !said.exchange(true)) HeatLog("render", "the game uses constant command buffers, which our renderer does not read");
    }
    return 0;
}

void Submit(uint32_t count, const uint64_t *buffers, const uint32_t *bytes) {
    std::vector<gpu::Submitted> list;
    for (uint32_t i = 0; i < count; i++) list.push_back({buffers[i], bytes[i] / 4});
    if (count) gpu::GameRenderer::Start().Graphics(std::move(list));
}

// The game leaves 64 words at the end of its last buffer for the flip and says there what it wants
// besides: a label written, an interrupt, or both.
void FillFlip(uint32_t *place) {
    enum : uint32_t { kPlain = 0x68750777, kLabel = 0x68750778, kInterrupt = 0x68750780, kInterruptLabel = 0x68750781, kDone = 0x68750779 };
    if (place[0] != 0xC03E1000) return;
    const uint32_t kind = place[1], low = place[2] & ~3u, high = place[3], value = place[4];
    const uint32_t event = (place[5] & 0x3F) + 0x500 + (place[6] & 0x3F) * 0x1000;
    if (kind != kPlain && kind != kLabel && kind != kInterrupt && kind != kInterruptLabel) return;
    Packets packets(place, 64);
    packets.Add(kNothing, {kDone});
    if (kind == kLabel) packets.Add(kWriteData, {0x500, low, high, value});
    if (kind == kInterrupt) packets.Add(kEndOfPipe, {event, 0, 0x01000000, 0, 0});
    if (kind == kInterruptLabel) packets.Add(kEndOfPipe, {event, low, (high & 0xFFFF) | 0x22000000, value, 0});
}

int32_t SubmitAndFlip(uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants, const uint32_t *constant_bytes,
                      int32_t display, int32_t buffer, uint32_t mode, int64_t argument) {
    if (const int32_t error = Check(count, buffers, bytes, constants, constant_bytes)) return error;
    if (count && bytes[count - 1] >= 256) FillFlip(guest::At<uint32_t>(buffers[count - 1] + bytes[count - 1] - 256));
    Submit(count, buffers, bytes);
    game::FrameEnds();
    return console::QueueFlip(display, buffer, mode, argument);
}

} // namespace

PS4(int32_t, sceGnmSubmitCommandBuffers, uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants, const uint32_t *constant_bytes) {
    if (const int32_t error = Check(count, buffers, bytes, constants, constant_bytes)) return error;
    Submit(count, buffers, bytes);
    return 0;
}
PS4(int32_t, sceGnmSubmitCommandBuffersForWorkload, uint64_t, uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants,
    const uint32_t *constant_bytes) {
    if (const int32_t error = Check(count, buffers, bytes, constants, constant_bytes)) return error;
    Submit(count, buffers, bytes);
    return 0;
}
PS4(int32_t, sceGnmSubmitAndFlipCommandBuffers, uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants,
    const uint32_t *constant_bytes, int32_t display, int32_t buffer, uint32_t mode, int64_t argument) {
    return SubmitAndFlip(count, buffers, bytes, constants, constant_bytes, display, buffer, mode, argument);
}
PS4(int32_t, sceGnmSubmitAndFlipCommandBuffersForWorkload, uint64_t, uint32_t count, const uint64_t *buffers, const uint32_t *bytes, const uint64_t *constants,
    const uint32_t *constant_bytes, int32_t display, int32_t buffer, uint32_t mode, int64_t argument) {
    return SubmitAndFlip(count, buffers, bytes, constants, constant_bytes, display, buffer, mode, argument);
}
ALWAYS(int32_t, sceGnmSubmitDone, 0)
ALWAYS(int32_t, sceGnmAreSubmitsAllowed, 1)

PS4(int32_t, sceGnmCreateWorkloadStream, uint64_t, uint32_t *stream) {
    if (stream) *stream = 1;
    return 0;
}
ALWAYS(int32_t, sceGnmDestroyWorkloadStream, 0)
PS4(int32_t, sceGnmBeginWorkload, uint32_t, uint64_t *workload) {
    if (workload) *workload = 1;
    return 0;
}
PS4(int32_t, sceGnmEndWorkload, uint64_t workload) { return workload ? 0 : 2; }

// --- Compute rings ------------------------------------------------------------------------------

namespace {

constexpr uint32_t kPipes = 7, kPerPipe = 8;

struct Ring {
    uint64_t address = 0;
    uint32_t words = 0; // 0: there is none
    uint32_t *read_position = nullptr;
    uint32_t next = 0;  // up to here the renderer has it
};
std::mutex ring_lock;
Ring rings[kPipes * kPerPipe]; // of queue q in pipe p: p * 8 + q
std::atomic<uint64_t> tessellation; // sceGnmGetTheTessellationFactorRingBufferBaseAddress's place

const core::Reset reset([] {
    for (Ring &ring : rings) ring = {};
    tessellation = 0;
});

} // namespace

PS4(int32_t, sceGnmMapComputeQueue, uint32_t pipe, uint32_t queue, uint64_t address, uint32_t words, uint32_t *read_position) {
    if (pipe >= kPipes) return int32_t(0x80D17000);
    if (queue >= kPerPipe) return int32_t(0x80D17001);
    if (!words || words & (words - 1)) return int32_t(0x80D17002);
    if (address % 256) return int32_t(0x80D17003);
    if (!read_position || uint64_t(read_position) % 4) return int32_t(0x80D17004);
    std::lock_guard hold(ring_lock);
    const uint32_t slot = pipe * kPerPipe + queue;
    if (gpu::GameRenderer *renderer = gpu::GameRenderer::Running()) renderer->Forget(slot);
    *read_position = 0;
    rings[slot] = {address, words, read_position, 0};
    return int32_t(slot + 1);
}
PS4(int32_t, sceGnmUnmapComputeQueue, uint32_t number) {
    if (!number || number > kPipes * kPerPipe) return kRefused;
    std::lock_guard hold(ring_lock);
    if (gpu::GameRenderer *renderer = gpu::GameRenderer::Running()) renderer->Forget(number - 1);
    rings[number - 1] = {};
    return 0;
}

// The game has written commands into the ring up to `next`.
PS4(void, sceGnmDingDong, uint32_t number, uint32_t next) {
    if (!number || number > kPipes * kPerPipe) return;
    std::lock_guard hold(ring_lock);
    Ring &ring = rings[number - 1];
    if (!ring.words) return;
    next %= ring.words;
    const auto submit = [&](uint32_t from, uint32_t to) {
        gpu::GameRenderer::Start().Compute(number - 1, (number - 1) / kPerPipe, {ring.address + from * 4ull, to - from}, ring.read_position, to % ring.words);
    };
    if (next < ring.next) {
        submit(ring.next, ring.words);
        ring.next = 0;
    }
    if (next > ring.next) submit(ring.next, next);
    ring.next = next;
}

// --- The rest -----------------------------------------------------------------------------------

void gpu::Interrupt(uint32_t number) { kernel::TriggerEvent(number, kernel::kGraphicsEvent, number); }

PS4(int32_t, sceGnmAddEqEvent, int32_t queue, uint64_t number, uint64_t user_data) {
    return kernel::Sce(kernel::AddEvent(queue, number, kernel::kGraphicsEvent, user_data));
}
PS4(int32_t, sceGnmDeleteEqEvent, int32_t queue, uint64_t number) { return kernel::Sce(kernel::DeleteEvent(queue, number, kernel::kGraphicsEvent)); }

// Only an address: the game puts memory there itself, and checks that it got it.
PS4(uint64_t, sceGnmGetTheTessellationFactorRingBufferBaseAddress) {
    std::lock_guard hold(ring_lock);
    if (uint64_t place = 0; !tessellation && !kernel::Memory::Get().Reserve(&place, 4 << 20, 0, 1 << 16)) tessellation = place;
    return tessellation;
}
