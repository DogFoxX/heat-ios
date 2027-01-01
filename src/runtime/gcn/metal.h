// Writes the Metal text of a program.
#pragma once
#include "descriptors.h"
#include "state.h"

#include <string>
#include <vector>

namespace gcn {

// What of the descriptors changes the text: strides, formats, kinds of pictures.
std::vector<uint32_t> ShapeOf(const Program &program, const std::vector<uint32_t> &words);

// How a picture has to be bound.
enum class View : uint8_t { k2D, k2DArray, k3D, kCubeArray };
NumberKind KindOf(const ImageDescriptor &image);
View ViewOf(const ImageDescriptor &image, const Resource &resource);

// The program's table of numbers (`constant uint *n`): the words it needs, then these.
struct Extra {
    enum Kind : uint8_t { kRecords, kWords, kBias, kWindow } kind; // of a buffer: num_records; size in words; of a sampler; 4 floats
    int16_t resource = -1;
    bool operator==(const Extra &) const = default;
};

struct Metal {
    std::string text;            // its function is "main0"
    std::string error;           // empty: good
    std::vector<int8_t> slots;   // by resource: its number among buffers, textures or samplers
    std::vector<Extra> extras;
    int8_t numbers = -1;         // buffer with the table
    int8_t shared = -1;          // buffer for the chip's own memory (GDS)
    // Patches: memory of a group, a draw's numbers (PatchNumbers), indices, tessellation factors.
    int8_t group_memory = -1, draw_numbers = -1, indices = -1, factors = -1;
    uint8_t buffers = 0;         // the first slot that is free
    bool discards = false;
    uint8_t outputs = 0;         // pixels: colours it gives
};

// For rectangles (6 vertices of each 3) and for the kernels of patches: setBytes at draw_numbers.
struct DrawNumbers {
    uint32_t index_bytes = 0;    // 0: not indexed, 2 or 4
    uint32_t first_vertex = 0, first_instance = 0;
    uint32_t corners = 3;        // of a patch
    uint32_t patches = 1;        // in a group
    uint32_t group_words = 0;    // memory of a group
};

Metal WriteMetal(Program &program, const State &state, const std::vector<uint32_t> &shape);

// The table for one draw; `available`: bytes that are there of each buffer, by resource.
void FillNumbers(const Program &program, const Metal &metal, const std::vector<uint32_t> &words, const std::vector<uint32_t> &available,
                 const float window[4], std::vector<uint32_t> *table);

} // namespace gcn
