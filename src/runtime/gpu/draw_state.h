// What the PS4's registers say about a draw besides its programs: where it draws to and how pixels
// are tested and blended. Plain values, no Metal, so that the PC can test it.
#pragma once
#include "command_reader.h"
#include "surface.h"

namespace gpu {

// Numbers of the PS4's formats that need care.
enum : uint32_t { kFormat8 = 1, kFormat16 = 2, kFormat32 = 4 };
enum : uint32_t { kUnorm = 0, kUint = 4, kSint = 5, kFloat = 7, kSrgb = 9 }; // kSrgb: as in descriptors

struct ColorTarget {
    uint64_t address = 0;            // 0: none
    uint32_t format = 0, number = 0; // as in a picture's descriptor
    uint32_t width = 0, height = 0;
    uint32_t pitch = 0, rows = 0;    // with padding
    uint32_t tile_mode = 0;
    uint32_t slice = 0;
    uint32_t samples = 1;
    uint32_t write_mask = 0;         // bit 0 red
    bool blend = false;
    uint32_t blend_control = 0;
    // The chip notes per tile that it is cleared instead of clearing it (CMASK).
    uint64_t tiles = 0, tiles_bytes = 0;
    uint32_t clear_words[2] = {};
};

struct DepthTarget {
    uint64_t address = 0, stencil_address = 0; // 0: none
    bool has_depth = false, has_stencil = false;
    uint32_t bits = 32;                        // 16 or 32
    uint32_t width = 0, height = 0, pitch = 0, rows = 0;
    uint32_t slice = 0;
    uint32_t tile_mode = 0;
    uint64_t tiles = 0;                        // the same for depth (HTILE)
    float clear_depth = 0;
    uint32_t clear_stencil = 0;
    bool clears_depth = false, clears_stencil = false; // the draw itself is a clear
};

enum class ColorMode { kNone = 0, kDraw = 1, kEliminateClear = 2, kResolve = 3, kDecompress = 5 };

struct Targets {
    ColorTarget color[8];
    DepthTarget depth;
    ColorMode mode = ColorMode::kNone;
};

struct StencilFace {
    uint32_t function = 7, fail = 0, pass = 0, depth_fail = 0; // operations: see StencilOperation
    uint32_t reference = 0, read_mask = 0, write_mask = 0;
    bool operator==(const StencilFace &) const = default;
};
enum StencilOperation : uint32_t { kKeep, kZero, kReplace, kIncrementClamp, kDecrementClamp, kInvert, kIncrementWrap, kDecrementWrap };

struct DepthTest {
    bool write = false, bounds = false, stencil = false;
    uint32_t function = 7; // 0 never, 1 <, 2 ==, 3 <=, 4 >, 5 !=, 6 >=, 7 always
    float nearest = 0, farthest = 1;
    StencilFace front, back;
};

struct Raster {
    uint32_t primitive = 0;
    bool cull_front = false, cull_back = false, clockwise = false; // clockwise: the front
    bool wireframe = false, depth_clip = true;
    float bias = 0, bias_slope = 0, bias_clamp = 0;
    float x = 0, y = 0, width = 0, height = 0, nearest = 0, farthest = 1; // viewport, Metal's way
    uint32_t left = 0, top = 0, right = 0, bottom = 0;                    // scissor
};

enum Primitive : uint32_t {
    kPoints = 1, kLines = 2, kLineStrip = 3, kTriangles = 4, kTriangleFan = 5, kTriangleStrip = 6,
    kPatches = 9, kRectangles = 17, kQuads = 19, kQuadStrip = 20,
};

Targets DecodeTargets(const Registers &registers);
DepthTest DecodeDepthTest(const Registers &registers);
Raster DecodeRaster(const Registers &registers);

// A target as the surface that a texture descriptor would describe.
Surface SurfaceOf(const ColorTarget &target);
Surface SurfaceOf(const DepthTarget &target);

// The colour that a cleared tile stands for.
void DecodeClearColor(uint32_t format, uint32_t number, const uint32_t words[2], double rgba[4]);

// What to bind for a descriptor: the format of its texels in the order that Metal has, and which
// component of them each of the four the shader reads is (0: 0, 1: 1, 4-7: red to alpha).
struct TexelFormat {
    uint32_t format = 0, number = 0;
    uint8_t swizzle[4] = {4, 5, 6, 7};
};
TexelFormat DecodeTexelFormat(uint32_t format, uint32_t number, const uint8_t swizzle[4]);

} // namespace gpu
