// What a pipeline of a draw is made of. Known from the game's registers alone, so the PC can find out
// which ones the game needs (src/pc/pipeline_finder.h).
#pragma once
#include "shader_stage.h"

#include <cstdint>
#include <vector>

namespace gpu {

// Everything that Metal builds into a pipeline of a draw. Compared and hashed as bytes.
struct PipelineKey {
    const void *vertex = nullptr, *pixel = nullptr; // id<MTLFunction>
    uint16_t color[8] = {};                         // MTLPixelFormat
    uint16_t depth = 0, stencil = 0;
    uint32_t blend[8] = {};                         // the PS4's register; 0: off
    uint8_t mask[8] = {};
    uint8_t alpha_written = 0;                      // bit per target
    uint8_t patches = 0, clockwise = 0;             // the vertex program is one of patches
    uint8_t division = 0;                           // MTLTessellationPartitionMode
    uint8_t unused[8] = {};
};
static_assert(sizeof(PipelineKey) == 16 + 20 + 32 + 8 + 12);

// A pipeline that a draw will need, before its programs are compiled.
struct ComingDraw {
    PipelineKey key; // without its functions
    ShaderProgram *vertex = nullptr, *pixel = nullptr;
};

// A guess: what else the pass draws to is not known here. False: it draws nothing.
bool FindPipeline(const Registers &registers, const std::vector<ShaderStage> &stages, ComingDraw *draw);

// `kind`: the register kPatchKind.
void SetPatches(uint32_t kind, PipelineKey *key);

} // namespace gpu
