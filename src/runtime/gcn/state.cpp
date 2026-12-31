#include "state.h"

#include "descriptors.h"

#include <algorithm>

namespace gcn {
namespace {

// AMD, "Sea Islands Series 3D Registers"; numbers as the packets give them.
enum : uint32_t {
    kPixelProgram = 0x2C08, kVertexProgram = 0x2C48, kHullProgram = 0x2D08, kLocalProgram = 0x2D48, // each: address, its top, RSRC1, RSRC2, 16 words
    kComputeThreads = 0x2E07, kComputeProgram = 0x2E0C, kComputeResources = 0x2E12, kComputeUser = 0x2E40,
    kInputControl = 0xA191, kInputEnable = 0xA1B3, kInputAddress = 0xA1B4, kInputCount = 0xA1B6, kDepthFormat = 0xA1C4, kColorFormat = 0xA1C5,
    kBlendControl = 0xA1E0, kDepthControl = 0xA200, kShaderControl = 0xA203, kClipControl = 0xA204, kColorBase = 0xA318, kColorInfo = 0xA31C, kPrimitive = 0xC242,
};

uint32_t Bits(uint32_t word, uint32_t at, uint32_t count) { return word >> at & ((1u << count) - 1); }

void Pixels(const uint32_t *r, uint32_t resources, Start *start, State *s) {
    start->pixel_inputs = r[kInputAddress] | r[kInputEnable];
    s->private_bytes = Bits(resources, 8, 8) * 512;
    const uint32_t count = std::min(Bits(r[kInputCount], 0, 6), 32u);
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t control = r[kInputControl + i];
        State::Input &in = s->inputs[i];
        in.flat = Bits(control, 10, 1);
        in.from = uint8_t(Bits(control, 0, 5));
        // Flat and a constant at once: the corners' own values, for V_INTERP_MOV.
        if (Bits(control, 5, 1) && !in.flat) in.constant = uint8_t(1 + Bits(control, 8, 2));
    }
    const uint32_t blend = r[kBlendControl];
    const auto second = [](uint32_t factor) { return factor >= 15 && factor <= 18; };
    s->two_sources = blend >> 30 & 1 && (second(Bits(blend, 0, 5)) || second(Bits(blend, 8, 5)) ||
                                         (blend >> 29 & 1 && (second(Bits(blend, 16, 5)) || second(Bits(blend, 24, 5)))));
    for (uint32_t i = 0; i < 8; i++) {
        const uint32_t info = r[kColorInfo + i * 15], format = Bits(info, 2, 5), number = Bits(info, 8, 3);
        const uint32_t packing = Bits(r[kColorFormat], i * 4, 4);
        if (!format || !r[kColorBase + i * 15] || !packing) continue;
        State::Color &c = s->colors[i];
        c.kind = number == kUint ? NumberKind::kUint : number == kSint ? NumberKind::kSint : NumberKind::kFloat;
        c.packing = uint8_t(packing);
        c.swap = uint8_t(Bits(info, 11, 2));
        const bool bytes = format == k8 || format == k8_8 || format == k8_8_8_8;
        if (number == kFloat && packing == 4) c.small = format == 6 || format == 7 ? 2 : format == 2 || format == 5 || format == 12 ? 1 : 0;
        c.rounds = bytes && (number == kUnorm || number == kSnorm || number == 6); // 6: sRGB, here
    }
    if (s->two_sources) s->colors[1] = s->colors[0], s->colors[1].packing = uint8_t(std::max(Bits(r[kColorFormat], 4, 4), 1u));
    const uint32_t control = r[kShaderControl];
    s->depth = control & 1 && r[kDepthFormat] && r[kDepthControl] & 3;
    s->early_tests = control >> 12 & 1;
}

} // namespace

uint64_t ReadStage(const uint32_t *r, Stage stage, Start *start, State *s, uint32_t user[16]) {
    *start = {};
    *s = {};
    start->stage = stage;
    const bool compute = stage == Stage::kCompute;
    const uint32_t at = stage == Stage::kPixel ? kPixelProgram : stage == Stage::kHull ? kHullProgram : stage == Stage::kLocal ? kLocalProgram
                        : compute ? kComputeProgram : kVertexProgram;
    const uint32_t *const resources = r + (compute ? kComputeResources : at + 2);
    std::copy_n(r + (compute ? kComputeUser : at + 4), 16, user);
    start->user_scalars = uint8_t(std::min(Bits(resources[1], 1, 5), 16u));
    switch (stage) {
    case Stage::kPixel: Pixels(r, resources[1], start, s); break;
    case Stage::kVertex:
        s->vertex_inputs = uint8_t(Bits(resources[0], 24, 2));
        s->rectangles = r[kPrimitive] == 17;
        s->points = r[kPrimitive] == 1;
        s->pixel_positions = s->rectangles || Bits(r[kClipControl], 16, 1);
        break;
    case Stage::kLocal: s->shared_bytes = Bits(resources[1], 7, 9) * 512; break;
    case Stage::kCompute:
        for (uint32_t i = 0; i < 3; i++) s->threads[i] = std::max(1u, r[kComputeThreads + i] & 0xFFFF);
        s->shared_bytes = Bits(resources[1], 15, 9) * 512;
        start->group_scalars = uint8_t(Bits(resources[1], 7, 4));
        start->in_step = s->threads[0] * s->threads[1] * s->threads[2] <= 64;
        break;
    default: break;
    }
    return (uint64_t(r[at + 1] & 0xFF) << 32 | r[at]) << 8;
}

} // namespace gcn
