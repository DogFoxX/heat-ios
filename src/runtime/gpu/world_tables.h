// The last program of a frame brings the world to 1920x1080 and puts the menus, which are always drawn at
// that size, over it. It does so with a filter whose weights the game keeps in tables. With MetalFX the
// renderer first brings the world to the size that is set, and gives the program tables for a world of
// that size; the rest of the way, colours and menus stay the game's. Where the world has the frame's size
// already, there is nothing to filter: then a program of ours does the same without (kFrame in pipelines.mm).
#pragma once
#include <cstdint>
#include <vector>

namespace gpu {

struct WorldScaling {
    uint32_t width = 0, height = 0;         // of the world
    uint32_t to_width = 0, to_height = 0;   // of the frame
    uint32_t world = 0;                     // which of the program's pictures
    uint32_t columns = 0, rows = 0, constants = 0, weights = 0; // which of its buffers
    uint32_t curve = ~0u, menus = ~0u, places = ~0u; // its other pictures, and the buffer that says where menus are
    uint32_t constant_words[64] = {};       // as the game set them
    uint32_t constant_count = 0;
    bool whole = false;                     // what it reads has the frame's size
};

// The program's tables for a world of this size, at most the frame's. The same as the game would make:
// Lanczos over two pixels to each side. One of the frame's size comes out as it is.
struct WorldTables {
    std::vector<uint32_t> columns, rows, constants, weights;
};
// What the program without the filter wants to know (Frame in pipelines.mm). `place_bytes`: how long the
// buffer is that says where menus are. False: the game also changes colours for the colour-blind, which only its own can.
struct FrameNumbers {
    float light, menus, cover;
    uint32_t across, has_menus, places;
};
bool NumbersFor(const WorldScaling &scaling, uint64_t place_bytes, FrameNumbers *numbers);

WorldTables TablesFor(const WorldScaling &scaling, uint32_t width, uint32_t height);

} // namespace gpu
