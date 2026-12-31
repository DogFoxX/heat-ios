// What the app's settings change in the renderer. Any thread, any time: the next frame has it.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Anisotropic filtering of the textures for which the game asks for it: 1 (off), 2, 4, 8 or 16; 0: as the game
// says, which is 2 for some and 4 for others.
void HeatGraphicsSetAnisotropy(int most);

#ifdef __cplusplus
} // extern "C"

#include <atomic>
namespace gpu {
inline std::atomic<uint32_t> wanted_anisotropy{0};
}
#endif
