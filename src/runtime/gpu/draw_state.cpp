#include "draw_state.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gpu {
namespace {

constexpr uint32_t kMostPixels = 16384;

float Float(uint32_t bits) {
    float value;
    memcpy(&value, &bits, sizeof value);
    return value;
}

// Unsigned floats of 10 and 11 bits, and halves without their sign.
double SmallFloat(uint32_t bits, uint32_t mantissa_bits) {
    const uint32_t exponent = bits >> mantissa_bits & 31, mantissa = bits & ((1u << mantissa_bits) - 1);
    if (!exponent) return std::ldexp(double(mantissa), -14 - int(mantissa_bits));
    if (exponent == 31) return mantissa ? 0 : 65504;
    return std::ldexp(1 + std::ldexp(double(mantissa), -int(mantissa_bits)), int(exponent) - 15);
}

struct Bits {
    uint32_t format, components, bits[4]; // from the lowest bit on
};
constexpr Bits kFormats[] = {
    {1, 1, {8}},           {2, 1, {16}},          {3, 2, {8, 8}},       {4, 1, {32}},
    {5, 2, {16, 16}},      {6, 3, {11, 11, 10}},  {7, 3, {11, 11, 10}}, {8, 4, {10, 10, 10, 2}},
    {9, 4, {10, 10, 10, 2}}, {10, 4, {8, 8, 8, 8}}, {11, 2, {32, 32}},  {12, 4, {16, 16, 16, 16}},
    {16, 3, {5, 6, 5}},
};

void Intersect(Raster *r, uint32_t top_left, uint32_t bottom_right, int x, int y) {
    // 0,0 to 0,0 is what registers hold that nothing set.
    if (!bottom_right) bottom_right = kMostPixels | kMostPixels << 16;
    const auto at = [](uint32_t value, int offset) {
        return uint32_t(std::clamp(int(value & 0x7FFF) + offset, 0, int(kMostPixels)));
    };
    r->left = std::max(r->left, at(top_left, x));
    r->top = std::max(r->top, at(top_left >> 16, y));
    r->right = std::min(r->right, at(bottom_right, x));
    r->bottom = std::min(r->bottom, at(bottom_right >> 16, y));
}

StencilOperation Operation(uint32_t code) {
    switch (code) {
        case 1: return kZero;
        case 2: case 3: case 4: return kReplace; // 2: with all ones, see Face()
        case 5: return kIncrementClamp;
        case 6: return kDecrementClamp;
        case 7: return kInvert;
        case 8: return kIncrementWrap;
        case 9: return kDecrementWrap;
        default: return kKeep;
    }
}

StencilFace Face(uint32_t operations, uint32_t values, uint32_t function) {
    StencilFace face;
    const uint32_t codes[3] = {operations & 15, operations >> 4 & 15, operations >> 8 & 15};
    face.function = function & 7;
    face.fail = Operation(codes[0]);
    face.pass = Operation(codes[1]);
    face.depth_fail = Operation(codes[2]);
    face.reference = values & 0xFF;
    face.read_mask = values >> 8 & 0xFF;
    face.write_mask = values >> 16 & 0xFF;
    // Metal has one value for comparing and writing. Where only the written one matters, take that.
    if (face.function == 7 || face.function == 0)
        for (uint32_t code : codes) {
            if (code == 2) face.reference = 0xFF;
            if (code == 4) face.reference = values >> 24;
        }
    return face;
}

} // namespace

Targets DecodeTargets(const Registers &registers) {
    const uint32_t *r = registers.value;
    Targets targets;
    targets.mode = ColorMode(r[kColorControl] >> 4 & 7);
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t *c = r + kColorTarget0 + 15 * i;
        const uint32_t info = c[4], mask = r[kColorTargetMask] >> 4 * i & 15;
        ColorTarget &t = targets.color[i];
        t.format = info >> 2 & 31;
        if (!c[0] || !t.format) continue;
        t.address = uint64_t(c[0]) << 8;
        t.number = info >> 8 & 7;
        if (t.number == 6) t.number = kSrgb;
        t.pitch = ((c[1] & 0x7FF) + 1) * 8;
        t.rows = ((c[2] & 0x3FFFFF) + 1) * 64 / t.pitch;
        const uint32_t size = registers.target_size[i];
        t.width = size & 0xFFFF ? std::min(size & 0xFFFF, t.pitch) : t.pitch;
        t.height = size >> 16 ? std::min(size >> 16, t.rows) : t.rows;
        t.slice = c[3] & 0x7FF;
        t.tile_mode = c[5] & 31;
        t.samples = 1u << (c[5] >> 12 & 7);
        t.write_mask = mask;
        if (t.format == 7) t.write_mask = (mask & 10) | (mask >> 2 & 1) | (mask & 1) << 2;
        else if (t.format == 8) t.write_mask = (mask & 1) << 3 | (mask >> 3 & 1) | (mask & 2) << 1 | (mask & 4) >> 1;
        const bool whole_numbers = t.number == kUint || t.number == kSint;
        const uint32_t blend = r[kBlend0 + i];
        t.blend = blend >> 30 & 1 && !(info >> 16 & 1) && !whole_numbers;
        t.blend_control = blend;
        if (info >> 13 & 1 && c[7]) {
            t.tiles = uint64_t(c[7]) << 8;
            t.tiles_bytes = c[8] & 0x3FFF ? ((c[8] & 0x3FFF) + 1) * 128ull : 0;
        }
        t.clear_words[0] = c[11];
        t.clear_words[1] = c[12];
    }
    DepthTarget &d = targets.depth;
    const uint32_t depth_format = r[kDepthInfo] & 3;
    d.has_depth = depth_format && r[kDepthWriteBase];
    d.has_stencil = r[kStencilInfo] & 1 && r[kStencilWriteBase];
    if (d.has_depth || d.has_stencil) {
        d.address = d.has_depth ? uint64_t(r[kDepthWriteBase]) << 8 : 0;
        d.stencil_address = d.has_stencil ? uint64_t(r[kStencilWriteBase]) << 8 : 0;
        d.bits = depth_format == 1 ? 16 : 32;
        d.pitch = ((r[kDepthSize] & 0x7FF) + 1) * 8;
        d.rows = ((r[kDepthSize] >> 11 & 0x7FF) + 1) * 8;
        const uint32_t size = registers.target_size[8];
        d.width = size & 0xFFFF ? std::min(size & 0xFFFF, d.pitch) : d.pitch;
        d.height = size >> 16 ? std::min(size >> 16, d.rows) : d.rows;
        d.slice = r[kDepthView] & 0x7FF;
        d.tile_mode = r[kDepthInfo] >> 20 & 7;
        d.tiles = r[kDepthInfo] >> 29 & 1 ? uint64_t(r[kDepthTilesBase]) << 8 : 0;
        d.clear_depth = Float(r[kDepthClear]);
        d.clear_stencil = r[kStencilClear] & 0xFF;
        d.clears_depth = d.has_depth && r[kDepthRenderControl] & 1;
        d.clears_stencil = d.has_stencil && r[kDepthRenderControl] & 2;
    }
    return targets;
}

DepthTest DecodeDepthTest(const Registers &registers) {
    const uint32_t *r = registers.value, control = r[kDepthControl];
    DepthTest test;
    if (r[kDepthInfo] & 3 && control >> 1 & 1) {
        test.write = control >> 2 & 1;
        test.function = control >> 4 & 7;
    }
    if (control >> 3 & 1) {
        test.nearest = Float(r[kDepthBoundsNearest]);
        test.farthest = Float(r[kDepthBoundsNearest + 1]);
        test.bounds = true;
    }
    if (control & 1 && r[kStencilInfo] & 1) {
        test.stencil = true;
        const uint32_t operations = r[kStencilControl];
        test.front = Face(operations, r[kStencilFront], control >> 8);
        test.back = control >> 7 & 1 ? Face(operations >> 12, r[kStencilFront + 1], control >> 20) : test.front;
    }
    return test;
}

Raster DecodeRaster(const Registers &registers) {
    const uint32_t *r = registers.value;
    Raster out;
    out.primitive = r[kPrimitiveType] & 63;
    const uint32_t mode = r[kRasterMode], clip = r[kClipControl];
    out.cull_front = mode & 1;
    out.cull_back = mode >> 1 & 1;
    out.clockwise = mode >> 2 & 1;
    out.wireframe = mode >> 3 & 3 && (mode >> 5 & 7) == 1;
    out.depth_clip = (clip >> 26 & 3) != 3;
    if (mode >> 11 & 3) {
        out.bias_clamp = Float(r[kDepthOffsetClamp]);
        out.bias_slope = Float(r[kDepthOffsetClamp + 1]) / 16;
        out.bias = Float(r[kDepthOffsetClamp + 2]);
    }

    // The offsets and scales are those of positions from -1 to 1, y upwards.
    const uint32_t control = r[kViewportControl];
    const auto value = [&](uint32_t bit, float otherwise) {
        return control >> bit & 1 ? Float(r[kViewport + bit]) : otherwise;
    };
    const float x_scale = value(0, 1), x = value(1, 0), y_scale = value(2, 1), y = value(3, 0);
    const float z_scale = value(4, 1), z = value(5, 0);
    if (clip >> 16 & 1 || out.primitive == kRectangles) { // the vertex program is translated to give pixels
        out.y = float(kMostPixels);
        out.width = float(kMostPixels);
        out.height = -float(kMostPixels);
    } else {
        out.x = x - x_scale;
        out.width = 2 * x_scale;
        out.y = y + y_scale;
        out.height = -2 * y_scale;
    }
    const bool zero_to_one = clip >> 19 & 1;
    out.nearest = std::clamp(zero_to_one ? z : z - z_scale, 0.f, 1.f);
    out.farthest = std::clamp(z + z_scale, 0.f, 1.f);

    out.right = out.bottom = kMostPixels;
    Intersect(&out, r[kScreenScissor], r[kScreenScissor + 1], 0, 0);
    const uint32_t offset = r[kWindowOffset];
    const int dx = int16_t(offset & 0xFFFF), dy = int16_t(offset >> 16);
    const auto window = [&](uint32_t index) {
        const bool plain = r[index] >> 31;
        Intersect(&out, r[index], r[index + 1], plain ? 0 : dx, plain ? 0 : dy);
    };
    window(kWindowScissor);
    window(kGenericScissor);
    if (r[kScissorMode] >> 1 & 1) window(kViewportScissor);
    return out;
}

Surface SurfaceOf(const ColorTarget &t) {
    Surface s;
    s.tile_mode = t.tile_mode;
    s.element_bytes = ElementBytes(t.format, &s.blocks);
    s.samples = t.samples;
    s.width = t.width;
    s.height = t.height;
    s.pitch = t.pitch;
    s.layers = t.slice + 1;
    return s;
}

Surface SurfaceOf(const DepthTarget &t) {
    Surface s;
    s.tile_mode = t.tile_mode;
    s.element_bytes = t.address ? t.bits / 8 : 1;
    s.width = t.width;
    s.height = t.height;
    s.pitch = t.pitch;
    s.layers = t.slice + 1;
    return s;
}

void DecodeClearColor(uint32_t format, uint32_t number, const uint32_t words[2], double rgba[4]) {
    rgba[0] = rgba[1] = rgba[2] = 0;
    rgba[3] = 1;
    const uint64_t all = uint64_t(words[1]) << 32 | words[0];
    for (const Bits &f : kFormats) {
        if (f.format != format) continue;
        uint32_t at = 0;
        double value[4] = {0, 0, 0, 1};
        for (uint32_t i = 0; i < f.components; i++) {
            const uint32_t bits = f.bits[i], raw = uint32_t(all >> at & ((1ull << bits) - 1));
            at += bits;
            const int32_t whole = bits < 32 ? int32_t(raw << (32 - bits)) >> (32 - bits) : int32_t(raw);
            const double most = std::ldexp(1.0, int(bits)) - 1;
            if (number == kFloat) {
                if (bits == 32) value[i] = Float(raw);
                else if (bits == 16) value[i] = (raw >> 15 ? -1 : 1) * SmallFloat(raw & 0x7FFF, 10);
                else value[i] = SmallFloat(raw, bits - 5);
            } else if (number == 1) {
                value[i] = std::max(-1.0, whole / std::floor(most / 2));
            } else if (number == kUint || number == kSint) {
                value[i] = number == kSint ? double(whole) : double(raw);
            } else {
                value[i] = raw / most;
                // Metal takes the colour as it is before the conversion to sRGB.
                if (number == kSrgb && i < 3)
                    value[i] = value[i] <= 0.04045 ? value[i] / 12.92 : std::pow((value[i] + 0.055) / 1.055, 2.4);
            }
        }
        std::copy(value, value + 4, rgba);
        return;
    }
}

TexelFormat DecodeTexelFormat(uint32_t format, uint32_t number, const uint8_t s[4]) {
    TexelFormat t = {format, number, {s[0], s[1], s[2], s[3]}};
    switch (format) {
        case kFormat8: case kFormat16: case kFormat32:
            for (uint8_t &component : t.swizzle)
                if (component == 7) component = 4;
            break;
        case 7: case 16: case 17: // the order of red and blue is the other one
            for (uint8_t &component : t.swizzle) component = component == 4 ? 6 : component == 6 ? 4 : component;
            if (format == 7) t.format = 6;
            break;
        case 8: // alpha is in the lowest bits
            for (uint8_t &component : t.swizzle)
                if (component >= 4) component = uint8_t(11 - component);
            t.format = 9;
            break;
        default: break;
    }
    const bool whole = t.format == kFormat32 || t.format == 11 || t.format == 14;
    if (whole && number == kUnorm) t.number = kUint;
    if (format == kFormat8 && number == kFloat) t.number = kUint;
    if (number == 2) t.number = kUint;
    if (number == 3) t.number = kSint;
    return t;
}

} // namespace gpu
