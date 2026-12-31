// Finds the program that enlarges the world, see world_tables.h.
#pragma once
#include "guest_memory.h"
#include "shader_stage.h"
#include "world_tables.h"

namespace gpu {

// Whether the dispatch is that program. It goes by what it is given, so that a new translation or
// another place in memory does not matter.
bool FindWorldScaling(const ShaderLibrary &shaders, const ShaderStage &stage, const uint32_t groups[3], const GuestMemory &memory,
                      WorldScaling *found);

} // namespace gpu
