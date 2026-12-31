#include "pipeline_key.h"

#include "draw_state.h"
#include "pixel_formats.h"

namespace gpu {

bool FindPipeline(const Registers &registers, const std::vector<ShaderStage> &stages, ComingDraw *draw) {
    const Targets targets = DecodeTargets(registers);
    const bool patches = stages.size() > 2;
    if (stages.empty() || targets.mode == ColorMode::kEliminateClear ||
        targets.mode == ColorMode::kResolve || targets.mode == ColorMode::kDecompress || registers.value[kDepthRenderControl] & 0x60)
        return false;
    for (const ShaderStage &stage : stages)
        if (!stage.program->error.empty()) return false;
    *draw = {};
    draw->vertex = stages[patches ? 2 : 0].program;
    if (stages.back().program->stage == gcn::Stage::kPixel) draw->pixel = stages.back().program;
    const uint32_t exported = draw->pixel ? draw->pixel->metal.outputs : 0;
    PipelineKey &key = draw->key;
    bool any = false;
    for (uint32_t i = 0; i < 8; i++) {
        const ColorTarget &t = targets.color[i];
        if (targets.mode != ColorMode::kDraw || !t.address || !t.write_mask || !(exported >> i & 1)) continue;
        const uint8_t plain[4] = {4, 5, 6, 7};
        const TexelFormat texels = DecodeTexelFormat(t.format, t.number, plain);
        key.color[i] = PixelNumber(texels.format, texels.number);
        key.mask[i] = uint8_t(t.write_mask);
        if (t.blend) key.blend[i] = t.blend_control;
        if (registers.value[kShaderTargetMask] >> (4 * i + 3) & 1) key.alpha_written |= 1 << i;
        any = true;
    }
    const DepthTarget &d = targets.depth;
    const DepthTest test = DecodeDepthTest(registers);
    if ((d.has_depth || d.has_stencil) && !d.clears_depth && !d.clears_stencil &&
        (test.write || test.function != 7 || test.bounds || test.stencil)) {
        key.depth = d.bits == 16 ? pixel::Depth16Unorm : pixel::Depth32Float_Stencil8;
        if (d.bits != 16) key.stencil = key.depth;
        any = true;
    }
    if (patches) SetPatches(registers.value[kPatchKind], &key);
    return any;
}

void SetPatches(uint32_t kind, PipelineKey *key) {
    key->patches = 1;
    // How edges are divided: into whole numbers, those that are powers of 2, odd ones or even ones with a rest.
    constexpr uint8_t kDivisions[] = {1, 0, 2, 3};
    key->division = kDivisions[kind >> 2 & 3];
    key->clockwise = (kind >> 5 & 7) == 2;
}

} // namespace gpu
