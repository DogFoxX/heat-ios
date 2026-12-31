// The game's side of the display, as the graphics library needs it.
#pragma once
#include <cstdint>

namespace console {

inline constexpr int32_t kDisplayBuffers = 16;

// Shows a buffer once the graphics chip has done all it was given before. An error number of the
// video library.
int32_t QueueFlip(int32_t display, int32_t buffer, uint32_t mode, int64_t argument);

// Where the buffer's label is: 1 from when the chip reaches its flip until another buffer is shown.
// 0: no such buffer.
uint64_t FlipLabel(int32_t display, uint32_t buffer);

} // namespace console
