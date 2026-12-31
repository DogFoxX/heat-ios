#include "command_reader.h"

#include <array>
#include <cstring>

namespace gpu {
namespace {

enum Operation : uint32_t {
    kNop = 0x10,
    kSetBase = 0x11,
    kClearState = 0x12,
    kIndexBufferSize = 0x13,
    kDispatchDirect = 0x15,
    kDispatchIndirect = 0x16,
    kConditional = 0x22,
    kDrawIndirect = 0x24,
    kDrawIndexIndirect = 0x25,
    kIndexBase = 0x26,
    kDrawIndex2 = 0x27,
    kContextControl = 0x28,
    kIndexType = 0x2A,
    kDrawIndirectMulti = 0x2C,
    kDrawIndexAuto = 0x2D,
    kInstances = 0x2F,
    kIndirectConstants = 0x33,
    kDrawIndexOffset2 = 0x35,
    kWriteData = 0x37,
    kDrawIndexIndirectMulti = 0x38,
    kWaitMemory = 0x3C,
    kIndirectBuffer = 0x3F,
    kSyncReader = 0x42,
    kEventWrite = 0x46,
    kEventWriteEndOfPipe = 0x47,
    kEventWriteEndOfShader = 0x48,
    kReleaseMemory = 0x49,
    kDmaData = 0x50,
    kAcquireMemory = 0x58,
    kSetConfig = 0x68,
    kSetContext = 0x69,
    kSetShader = 0x76,
    kSetUserConfig = 0x79,
};

constexpr uint32_t kPadding = 0xFFFF1000; // a NOP of one dword
constexpr size_t kMostNested = 5;

uint64_t Address(uint32_t low, uint32_t high) { return uint64_t(high) << 32 | low; }
uint64_t Address48(uint32_t low, uint32_t high) { return Address(low, high & 0xFFFF); }

struct Range {
    uint32_t first, last;
    Change group;
};

// Everything not named here counts as kChangedOther.
constexpr Range kShaderGroups[] = {
    {0x2C08, 0x2C0B, kChangedPixelProgram},   {0x2C0C, 0x2C1B, kChangedPixelData},
    {0x2C48, 0x2C4B, kChangedVertexProgram},  {0x2C4C, 0x2C5B, kChangedVertexData},
    {0x2C80, 0x2D5B, kChangedOtherStages},    {0x2E07, 0x2E0D, kChangedComputeProgram},
    {0x2E12, 0x2E15, kChangedComputeProgram}, {0x2E40, 0x2E4F, kChangedComputeData},
};
constexpr Range kContextGroups[] = {
    {0xA000, 0xA002, kChangedDepthTarget},   {0xA003, 0xA004, kChangedDepthTest},
    {0xA005, 0xA00B, kChangedDepthTarget},   {0xA00C, 0xA00D, kChangedViewport},
    {0xA00F, 0xA017, kChangedDepthTarget},   {0xA080, 0xA08D, kChangedViewport},
    {0xA08E, 0xA08F, kChangedColorTargets},  {0xA090, 0xA0D3, kChangedViewport},
    {0xA105, 0xA108, kChangedBlend},         {0xA10B, 0xA10D, kChangedDepthTest},
    {0xA10F, 0xA16E, kChangedViewport},      {0xA191, 0xA1C2, kChangedPixelProgram},
    {0xA1C3, 0xA1C3, kChangedVertexProgram}, {0xA1C4, 0xA1C5, kChangedPixelProgram},
    {0xA1E0, 0xA1E7, kChangedBlend},         {0xA200, 0xA201, kChangedDepthTest},
    {0xA202, 0xA202, kChangedBlend},         {0xA203, 0xA203, kChangedDepthTest},
    {0xA204, 0xA20F, kChangedRaster},        {0xA280, 0xA283, kChangedRaster},
    {0xA2D5, 0xA2D5, kChangedOtherStages},   {0xA2DE, 0xA2E3, kChangedRaster},
    {0xA2F8, 0xA2F8, kChangedColorTargets},  {0xA318, 0xA38F, kChangedColorTargets},
};

template <size_t N>
constexpr std::array<uint16_t, 0x400> Groups(uint32_t base, const Range (&ranges)[N]) {
    std::array<uint16_t, 0x400> groups{};
    for (uint16_t &group : groups) group = kChangedOther;
    for (const Range &range : ranges)
        for (uint32_t r = range.first; r <= range.last; r++) groups[r - base] = range.group;
    return groups;
}
constexpr auto kShaderGroup = Groups(kShaderRegisters, kShaderGroups);
constexpr auto kContextGroup = Groups(kContextRegisters, kContextGroups);

uint32_t GroupOf(uint32_t index) {
    if (index - kShaderRegisters < kShaderGroup.size()) return kShaderGroup[index - kShaderRegisters];
    if (index - kContextRegisters < kContextGroup.size()) return kContextGroup[index - kContextRegisters];
    return index == kPrimitiveType ? kChangedPrimitive : kChangedOther;
}

} // namespace

Registers::Registers() { ResetContext(); }

void Registers::Set(uint32_t first, const uint32_t *values, uint32_t count) {
    if (first >= kRegisterCount) return;
    if (count > kRegisterCount - first) count = kRegisterCount - first;
    for (uint32_t i = 0; i < count; i++) {
        if (value[first + i] == values[i]) continue;
        value[first + i] = values[i];
        changed |= GroupOf(first + i);
    }
}

void Registers::ResetContext() {
    uint32_t *context = value + kContextRegisters;
    memset(context, 0, kContextRegisterCount * sizeof *context);
    constexpr uint32_t kTopLeft = 0x80000000, kBottomRight = 0x40004000; // scissors: all of 16384
    context[0x00D] = kBottomRight;
    context[0x081] = kTopLeft;
    context[0x082] = kBottomRight;
    context[0x083] = 0xDEADBEEF; // clip rectangle rule
    for (uint32_t i = 0; i < 4; i++) context[0x085 + 2 * i] = kBottomRight;
    context[0x08C] = 0xAA99AAAA;
    context[0x08E] = context[0x08F] = 0xDEADBEEF; // write masks
    context[0x090] = kTopLeft;
    context[0x091] = kBottomRight;
    for (uint32_t i = 0; i < 16; i++) {
        context[0x094 + 2 * i] = kTopLeft;
        context[0x095 + 2 * i] = kBottomRight;
        context[0x0B5 + 2 * i] = 0x3F800000; // farthest depth 1.0
    }
    context[0x0D4] = 0x2A00161A;
    context[0x1B6] = 2;
    context[0x204] = 0x00090000;
    context[0x205] = 4;
    context[0x295] = 0x100;
    context[0x296] = 0x80;
    context[0x297] = 2;
    context[0x2AA] = context[0x2F7] = 0x1000;
    context[0x2F9] = 5;
    for (uint32_t i = 0x2FA; i <= 0x2FD; i++) context[i] = 0x3F800000;
    context[0x316] = 14;
    context[0x317] = 16;
    changed = ~0u;
}

bool Wait::Met(uint32_t value) const {
    value &= mask;
    switch (function) {
        case 1: return value < reference;
        case 2: return value <= reference;
        case 3: return value == reference;
        case 4: return value != reference;
        case 5: return value >= reference;
        case 6: return value > reference;
        default: return true;
    }
}

bool CommandReader::Start(Queue &queue, uint64_t address, uint32_t count) {
    const void *words = memory_.At(address, uint64_t(count) * 4);
    if (!words) return false;
    sink_.OnCommands(address, count);
    Start(queue, static_cast<const uint32_t *>(words), count);
    return true;
}

void CommandReader::Start(Queue &queue, const uint32_t *words, uint32_t count) {
    queue.buffers.assign(1, {words, count, 0});
}

void CommandReader::Enter(Queue &queue, uint64_t address, uint32_t count, bool chained) {
    const void *words = memory_.At(address, uint64_t(count) * 4);
    if (!words || !count) return;
    // A chained buffer takes the place of the one that names it. A ring is always returned to.
    const bool replaces = chained && (queue.graphics || queue.buffers.size() > 1);
    if (!replaces && queue.buffers.size() >= kMostNested) return;
    if (replaces) queue.buffers.pop_back();
    sink_.OnCommands(address, count);
    queue.buffers.push_back({static_cast<const uint32_t *>(words), count, 0});
}

bool CommandReader::Run(Queue &queue) {
    while (!queue.buffers.empty()) {
        Queue::Buffer &buffer = queue.buffers.back();
        if (buffer.position >= buffer.count) {
            queue.buffers.pop_back();
            continue;
        }
        const uint32_t start = buffer.position, header = buffer.words[start];
        const uint32_t type = header >> 30, count = (header >> 16 & 0x3FFF) + 1;
        if (header == kPadding || header == 0 || type == 1 || type == 2) {
            buffer.position++;
            continue;
        }
        if (count > buffer.count - start - 1) { // cut off
            queue.buffers.pop_back();
            continue;
        }
        // Moved on first: the command may skip more, or replace the buffer.
        buffer.position = start + 1 + count;
        if (type == 0) continue;
        const size_t depth = queue.buffers.size();
        if (Execute(queue, header >> 8 & 0xFF, buffer.words + start + 1, count) == kStop) {
            queue.buffers[depth - 1].position = start;
            return false;
        }
    }
    return true;
}

void CommandReader::DrawIndirect(Queue &queue, bool indexed, const uint32_t *data, uint32_t draws, uint32_t stride) {
    if (!queue.indirect_base || draws > 0x10000) return;
    // The chip puts the first vertex and instance into these registers, for the program to add them.
    // Metal has added them already.
    for (const uint32_t n : {1, 2})
        if (const uint32_t at = kShaderRegisters + (data[n] & 0xFFFF); at < kComputeRegisters) queue.registers.value[at] = 0;
    DrawCall draw;
    draw.indexed = indexed;
    draw.index_address = queue.index_address;
    draw.index_bytes = queue.index_type == 1 ? 4 : 2;
    draw.index_limit = queue.index_limit;
    for (uint32_t i = 0; i < draws; i++) {
        draw.indirect = queue.indirect_base + data[0] + uint64_t(i) * stride;
        sink_.OnDraw(queue, draw);
    }
}

// After the registers of a target comes a NOP with the size of the picture; after those of the depth
// target it follows a few commands later.
void CommandReader::ReadTargetSizes(Queue &queue, const uint32_t *data, uint32_t count) {
    const uint32_t first = kContextRegisters + (data[0] & 0xFFFF), values = count - 1;
    const Queue::Buffer &buffer = queue.buffers.back();
    const uint32_t *next = data + count, *end = buffer.words + buffer.count;
    uint32_t target = 8;
    if (first == kDepthInfo) {
        next = data + 1 + (values == 8 ? 20 : ~0u >> 4);
    } else {
        const uint32_t offset = first - kColorTarget0;
        if (offset >= 8 * 15) return;
        target = offset / 15;
        const bool whole = offset % 15 == 0;
        if (!whole && !(offset % 15 == 7 && values == 4)) return;
        if (whole && values != 14 && values != 13 && values != 11) next = end;
    }
    const uint32_t size = end - next >= 2 && next[0] == 0xC0001000 ? next[1] : 0;
    if (queue.registers.target_size[target] == size) return;
    queue.registers.target_size[target] = size;
    queue.registers.changed |= target == 8 ? kChangedDepthTarget : kChangedColorTargets;
}

CommandReader::Next CommandReader::Execute(Queue &queue, uint32_t operation, const uint32_t *data, uint32_t count) {
    const auto set = [&](uint32_t base) {
        queue.registers.Set(base + (data[0] & 0xFFFF), data + 1, count - 1);
        return kContinue;
    };
    const auto draw = [&](bool indexed, uint32_t first, uint32_t vertices, uint32_t limit) {
        DrawCall call;
        call.indexed = indexed;
        call.index_address = indexed ? queue.index_address : 0;
        call.index_bytes = queue.index_type == 1 ? 4 : 2;
        call.index_limit = limit;
        call.first_index = first;
        call.count = vertices;
        call.instances = queue.instances ? queue.instances : 1;
        if (vertices) sink_.OnDraw(queue, call);
        return kContinue;
    };
    const auto signal = [&](uint32_t kind, uint64_t address, uint32_t low, uint32_t high, bool interrupt) {
        Signal s;
        s.kind = kind <= Signal::kChipClock ? Signal::Value(kind) : Signal::kNothing;
        s.address = address;
        s.value = Address(low, high);
        s.interrupt = interrupt;
        sink_.OnSignal(queue, s);
        return kContinue;
    };

    switch (operation) {
        case kSetShader: return set(kShaderRegisters);
        case kSetContext:
            ReadTargetSizes(queue, data, count);
            return set(kContextRegisters);
        case kSetUserConfig: return set(kUserConfigRegisters);
        case kSetConfig: return set(kConfigRegisters);
        case kClearState: queue.registers.ResetContext(); return kContinue;

        case kIndexType: queue.index_type = data[0] & 3; return kContinue;
        case kInstances: queue.instances = data[0]; return kContinue;
        case kIndexBufferSize: queue.index_limit = data[0]; return kContinue;
        case kIndexBase:
            if (count >= 2) queue.index_address = Address48(data[0] & ~1u, data[1]);
            return kContinue;
        case kSetBase:
            if (count >= 3 && (data[0] & 15) == 1) queue.indirect_base = Address48(data[1], data[2]);
            return kContinue;

        case kDrawIndexAuto: return draw(false, 0, data[0], 0);
        case kDrawIndexOffset2: return count >= 3 ? draw(true, data[1], data[2], data[0]) : kContinue;
        case kDrawIndex2:
            if (count < 4) return kContinue;
            queue.index_address = Address48(data[1], data[2]);
            return draw(true, 0, data[3], data[0]);
        case kDrawIndirect:
        case kDrawIndexIndirect:
            if (count >= 3) DrawIndirect(queue, operation == kDrawIndexIndirect, data, 1, 0);
            return kContinue;
        case kDrawIndirectMulti:
        case kDrawIndexIndirectMulti: {
            const bool indexed = operation == kDrawIndexIndirectMulti;
            if (count >= 5) DrawIndirect(queue, indexed, data, data[3], data[4] ? data[4] : indexed ? 20 : 16);
            return kContinue;
        }

        case kDispatchDirect:
            if (count >= 4 && data[3] & 1) sink_.OnDispatch(queue, {{data[0], data[1], data[2]}, 0});
            return kContinue;
        case kDispatchIndirect:
            // A ring names the address itself, the graphics queue an offset from the base.
            if (queue.graphics) {
                if (count >= 2 && data[1] & 1 && queue.indirect_base)
                    sink_.OnDispatch(queue, {{}, queue.indirect_base + data[0]});
            } else if (count >= 3 && data[2] & 1) {
                sink_.OnDispatch(queue, {{}, Address48(data[0], data[1])});
            }
            return kContinue;

        case kEventWrite:
            sink_.OnBarrier(queue);
            if (count >= 3 && (data[0] & 0x3F) == 57 && (data[0] >> 8 & 15) == 1)
                sink_.OnQuery(queue, Address(data[1] & ~7u, data[2]));
            return kContinue;
        case kAcquireMemory: sink_.OnBarrier(queue); return kContinue;
        case kEventWriteEndOfPipe:
            if (count < 4) return kContinue;
            return signal(data[2] >> 29, Address48(data[1], data[2]), data[3], count > 4 ? data[4] : 0,
                          data[2] >> 24 & 3);
        case kEventWriteEndOfShader:
            if (count < 4 || data[2] >> 29 != 2) return kContinue;
            return signal(count > 4 ? Signal::k64Bits : Signal::k32Bits, Address48(data[1], data[2]), data[3],
                          count > 4 ? data[4] : 0, false);
        case kReleaseMemory:
            if (count < 5) return kContinue;
            return signal(data[1] >> 29, Address(data[2], data[3]), data[4], count > 5 ? data[5] : 0,
                          data[1] >> 24 & 7);
        case kWaitMemory: {
            sink_.OnBarrier(queue);
            if (count < 5 || !(data[0] >> 4 & 1)) return kContinue; // waits for a register: nothing to wait for
            Wait wait;
            wait.address = Address48(data[1] & ~3u, data[2]);
            wait.function = data[0] & 7;
            wait.reference = data[3];
            wait.mask = data[4];
            return sink_.OnWait(queue, wait) ? kContinue : kStop;
        }

        case kWriteData: {
            const uint32_t place = data[0] >> 8 & 15;
            if (count < 4 || (place != 1 && place != 2 && place != 5)) return kContinue;
            const uint64_t address = Address(data[1] & ~3u, data[2]);
            if (data[0] >> 16 & 1) // all to one address: the last one stays
                sink_.OnWrite(queue, address, data + count - 1, 1);
            else
                sink_.OnWrite(queue, address, data + 3, count - 3);
            return kContinue;
        }
        case kDmaData: {
            if (count < 6) return kContinue;
            const uint32_t from = data[0] >> 29 & 3, to = data[0] >> 20 & 3, command = data[5];
            Copy copy;
            copy.bytes = command & 0x1FFFFF;
            copy.from = from == 2 ? Copy::kValue : from == 1 ? Copy::kSharedData : Copy::kMemory;
            copy.to = to == 1 ? Copy::kSharedData : Copy::kMemory;
            copy.source = copy.from == Copy::kMemory ? Address(data[1], data[2]) : data[1];
            copy.target = copy.to == Copy::kMemory ? Address(data[3], data[4]) : data[3];
            // Bits 26 and 27: one of the sides is a register.
            if (copy.bytes && !(command >> 26 & 3)) sink_.OnCopy(queue, copy);
            return kContinue;
        }

        case kIndirectBuffer:
            if (count >= 3)
                Enter(queue, Address48(data[0] & ~3u, data[1]), data[2] & 0xFFFFF, data[2] >> 20 & 1);
            return kContinue;
        case kConditional: {
            if (count < 3) return kContinue;
            const void *condition = memory_.At(Address48(data[0] & ~3u, data[1]), 1);
            if (!condition || !*static_cast<const uint8_t *>(condition)) {
                Queue::Buffer &buffer = queue.buffers.back();
                buffer.position += data[2] & 0x3FFF;
            }
            return kContinue;
        }

        case kNop:
        case kContextControl:
        case kSyncReader: return kContinue; // the pre-fetching reader waits for the main one; there is only one here
        default: sink_.OnUnknown(queue, operation); return kContinue;
    }
}

} // namespace gpu
