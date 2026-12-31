// Reads the command buffers that the game hands to the PS4's graphics chip and reports what they
// ask for. It keeps the chip's registers, but does no drawing and never waits: a CommandSink does.
#pragma once
#include "guest_memory.h"

#include <cstdint>
#include <vector>

namespace gpu {

// Register numbers, in dwords.
enum Register : uint32_t {
    kConfigRegisters = 0x2000,
    kShaderRegisters = 0x2C00,
    kPixelProgram = 0x2C08,       // low, high, resources 1, resources 2, then 16 of user data
    kVertexProgram = 0x2C48,      // the same
    kComputeRegisters = 0x2E00,
    kComputeRegisterCount = 0x80,
    kContextRegisters = 0xA000,
    kContextRegisterCount = 0x400,
    kDepthRenderControl = 0xA000,
    kDepthInfo = 0xA010,
    kStencilInfo = 0xA011,
    kDepthReadBase = 0xA012,
    kStencilReadBase = 0xA013,
    kDepthWriteBase = 0xA014,
    kStencilWriteBase = 0xA015,
    kDepthSize = 0xA016,
    kDepthView = 0xA002,
    kDepthTilesBase = 0xA005,     // HTILE
    kDepthBoundsNearest = 0xA008, // then the farthest
    kStencilClear = 0xA00A,
    kDepthClear = 0xA00B,
    kScreenScissor = 0xA00C,      // scissors: top left, bottom right
    kWindowOffset = 0xA080,
    kWindowScissor = 0xA081,
    kColorTargetMask = 0xA08E,
    kShaderTargetMask = 0xA08F,
    kGenericScissor = 0xA090,
    kViewportScissor = 0xA094,
    kFirstVertexOffset = 0xA102,
    kRestartIndex = 0xA103,
    kBlendColor = 0xA105,         // 4
    kStencilControl = 0xA10B,
    kStencilFront = 0xA10C,       // then the back
    kViewport = 0xA10F,           // scale and offset of x, y, z
    kBlend0 = 0xA1E0,             // for each of 8 targets
    kDepthControl = 0xA200,
    kColorControl = 0xA202,
    kClipControl = 0xA204,
    kRasterMode = 0xA205,
    kViewportControl = 0xA206,
    kScissorMode = 0xA292,
    kRestart = 0xA2A5,
    kShaderStages = 0xA2D5,
    kPatchLayout = 0xA2D6,        // how many the first two programs do at once, and their corners
    kPatchKind = 0xA2DB,
    kDepthOffsetClamp = 0xA2DF,   // then scale and offset
    kColorTarget0 = 0xA318,       // 15 registers for each of 8 targets
    kUserConfigRegisters = 0xC000,
    kPrimitiveType = 0xC242,
    kRegisterCount = 0xD000,
};

// What a register belongs to. The reader notes which of these really changed, so that a renderer
// looks again only at that.
enum Change : uint32_t {
    kChangedVertexProgram = 1 << 0,
    kChangedVertexData = 1 << 1,
    kChangedPixelProgram = 1 << 2,
    kChangedPixelData = 1 << 3,
    kChangedOtherStages = 1 << 4, // tessellation and geometry
    kChangedComputeProgram = 1 << 5,
    kChangedComputeData = 1 << 6,
    kChangedColorTargets = 1 << 7,
    kChangedDepthTarget = 1 << 8,
    kChangedDepthTest = 1 << 9,
    kChangedBlend = 1 << 10,
    kChangedRaster = 1 << 11,
    kChangedViewport = 1 << 12,
    kChangedPrimitive = 1 << 13,
    kChangedOther = 1 << 14,
};

struct Registers {
    uint32_t value[kRegisterCount] = {};
    uint32_t changed = ~0u;
    // The size of the pictures behind the colour targets and (8) the depth target, width | height << 16:
    // the registers only have the padded one. 0: the game did not say.
    uint32_t target_size[9] = {};

    Registers();
    void Set(uint32_t first, const uint32_t *values, uint32_t count);
    void ResetContext(); // what the CLEAR_STATE command does
};

// A ring (compute) or the graphics queue: its registers and how far its commands have been read.
struct Queue {
    struct Buffer {
        const uint32_t *words;
        uint32_t count, position;
    };

    bool graphics = true;
    uint32_t slot = 0;
    Registers registers;
    std::vector<Buffer> buffers; // the innermost is last
    uint64_t index_address = 0;
    uint32_t index_type = 0;     // 0: 16 bits, 1: 32 bits
    uint32_t index_limit = 0;    // indices in the buffer
    uint32_t instances = 1;
    uint64_t indirect_base = 0;
};

struct DrawCall {
    bool indexed = false;
    uint64_t index_address = 0;
    uint32_t index_bytes = 2;
    uint32_t index_limit = 0;    // 0: unknown
    uint32_t first_index = 0;
    uint32_t count = 0, instances = 1;
    // Set: the chip reads the arguments from here instead, as {count, instances, first index, first
    // vertex, first instance} or, without indices, {count, instances, first vertex, first instance}.
    uint64_t indirect = 0;
};

struct DispatchCall {
    uint32_t groups[3] = {};
    uint64_t indirect = 0;       // set: the three numbers are read from here
};

// How fast the PS4's two clocks run that a signal can write, in Hz.
constexpr double kClockRate = 100e6, kChipClockRate = 800e6;

// Written once all work before it is done.
struct Signal {
    enum Value { kNothing, k32Bits, k64Bits, kClock, kChipClock } kind = kNothing;
    uint64_t address = 0, value = 0;
    bool interrupt = false;
};

struct Wait {
    uint64_t address = 0;
    uint32_t function = 0, reference = 0, mask = 0; // function: 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >

    bool Met(uint32_t value) const;
};

struct Copy {
    enum Place { kMemory, kSharedData, kValue }; // kSharedData: the chip's own 64 KiB
    Place from = kMemory, to = kMemory;
    uint64_t source = 0, target = 0; // kValue: the source is the 32-bit value to repeat
    uint32_t bytes = 0;
};

class CommandSink {
  public:
    virtual ~CommandSink() = default;
    virtual void OnCommands(uint64_t address, uint32_t count) {} // a buffer is about to be read
    virtual void OnDraw(Queue &, const DrawCall &) {}
    virtual void OnDispatch(Queue &, const DispatchCall &) {}
    virtual void OnBarrier(Queue &) {}
    virtual void OnSignal(Queue &, const Signal &) {}
    virtual void OnWrite(Queue &, uint64_t address, const uint32_t *values, uint32_t count) {}
    virtual void OnCopy(Queue &, const Copy &) {}
    virtual void OnQuery(Queue &, uint64_t address) {} // count of visible samples so far
    virtual bool OnWait(Queue &, const Wait &) { return true; } // false: not yet, stop here
    virtual void OnUnknown(Queue &, uint32_t operation) {}
};

class CommandReader {
  public:
    CommandReader(GuestMemory memory, CommandSink &sink) : memory_(memory), sink_(sink) {}

    // Adds a buffer that the queue reads next; the queue must have read all it had.
    bool Start(Queue &queue, uint64_t address, uint32_t count);
    void Start(Queue &queue, const uint32_t *words, uint32_t count);
    // Reads on until the queue has nothing left (true) or a wait stops it (false). Then the next
    // call begins with that wait again.
    bool Run(Queue &queue);

  private:
    enum Next { kContinue, kStop, kDropBuffer };
    Next Execute(Queue &queue, uint32_t operation, const uint32_t *data, uint32_t count);
    void DrawIndirect(Queue &queue, bool indexed, const uint32_t *data, uint32_t draws, uint32_t stride);
    void Enter(Queue &queue, uint64_t address, uint32_t count, bool chained);
    void ReadTargetSizes(Queue &queue, const uint32_t *data, uint32_t count);

    GuestMemory memory_;
    CommandSink &sink_;
};

} // namespace gpu
