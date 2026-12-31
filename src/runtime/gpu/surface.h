// How the PS4 keeps pictures in memory: in small tiles of 8x8 pixels, which the larger ones spread
// over its 8 memory channels ("pipes") and their banks. This finds where each mip level lies and
// copies it to the plain rows that Metal takes.
#pragma once
#include <cstddef>
#include <cstdint>

namespace gpu {

constexpr uint32_t kMostLevels = 16;

// An element is a pixel, or a block of 4x4 pixels in compressed formats.
struct Surface {
    uint32_t tile_mode = 8;     // number from the descriptor, 0-31; 8 is plain rows
    uint32_t element_bytes = 4;
    uint32_t samples = 1;
    uint32_t width = 1, height = 1, depth = 1;
    uint32_t pitch = 1;         // pixels per row in memory, before the tiles' own rounding
    uint32_t levels = 1;
    uint32_t layers = 1;        // cube maps: 6 each
    bool blocks = false;
    bool volume = false;        // 3D, also with a depth of 1; everything else has layers instead
    bool power_of_two = false;  // smaller levels are rounded up to powers of two
};

struct SurfaceLevel {
    uint64_t offset = 0, bytes = 0;    // all layers of this level are together
    uint32_t width = 0, height = 0;    // elements that are part of the picture
    uint32_t pitch = 0, rows = 0;      // elements as stored
    uint32_t slices = 0;               // layers and depth as stored
    bool spread = false;               // over pipes and banks
};

struct SurfaceLayout {
    uint64_t bytes = 0;
    uint32_t levels = 0;
    SurfaceLevel level[kMostLevels];
};

// False for what is not a picture.
bool LayOut(const Surface &surface, SurfaceLayout *layout);

// Copies one slice of a level to rows of row_bytes. `memory` is the surface's first byte;
// what lies beyond `bytes` becomes 0. False for what Heat does not use: several samples, and depth
// buffers in split tiles, which only the graphics chip writes.
bool ReadLevel(const Surface &surface, const SurfaceLayout &layout, uint32_t level, uint32_t slice,
               const uint8_t *memory, uint64_t bytes, uint8_t *out, size_t row_bytes);

// The same for the graphics chip, which copies elements itself: where each part of a tile begins.
// Element (x, y) lies at piece[(y / 8 * across + x / 8) * pieces + o / 256] + o % 256 bytes, with
// o = order[y % 8 * 8 + x % 8]. kNoPiece: not in memory, 0. False: ask ReadLevel() (plain rows,
// 3D pictures and what it refuses).
struct TileTable {
    static constexpr uint32_t kNoPiece = ~0u;
    uint16_t order[64];
    uint32_t across = 0, pieces = 0;
};
bool FindTiles(const Surface &surface, const SurfaceLayout &layout, uint32_t level, uint32_t slice, uint64_t bytes,
               TileTable *table, uint32_t *piece, size_t most_pieces);
// How many pieces that takes.
size_t TilePieces(const Surface &surface, const SurfaceLayout &layout, uint32_t level);

// Bytes of an element of a descriptor's data format, and whether it is a compressed one; 0: unknown.
uint32_t ElementBytes(uint32_t data_format, bool *blocks);

} // namespace gpu
