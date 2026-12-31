// What a draw's registers say that changes the Metal text of its programs.
#pragma once
#include "program.h"

#include <cstdint>

namespace gcn {

enum class NumberKind : uint8_t { kNone, kFloat, kUint, kSint };

struct State {
    // Pixels.
    struct Input {
        uint8_t from = 0;        // which of the vertex program's outputs
        uint8_t constant = 0;    // 1-4: none, but (0,0,0,0), (0,0,0,1), (1,1,1,0) or (1,1,1,1)
        bool flat = false;
        bool operator==(const Input &) const = default;
    } inputs[32];
    struct Color {
        NumberKind kind = NumberKind::kNone; // kNone: goes nowhere
        uint8_t packing = 0;                 // SPI_SHADER_COL_FORMAT: 1 one float, 4 halves, 7 16-bit numbers, 9 four floats, ...
        uint8_t swap = 0;                    // CB_COLOR_INFO.COMP_SWAP
        bool rounds = false;                 // 8 bits: halves go down
        uint8_t small = 0;                   // the target has floats of 16 bits (1) or of 11, 11 and 10 (2)
        bool operator==(const Color &) const = default;
    } colors[8];
    bool two_sources = false;    // the second colour is for blending the first
    bool depth = false;          // the program's depth counts
    bool early_tests = false;
    uint32_t private_bytes = 0;  // shared memory of 64 threads, which use it as arrays of their own
    // Vertices.
    bool pixel_positions = false; // the program gives pixels, not clip space
    bool points = false;
    bool rectangles = false;      // three corners are given, the program makes six
    uint8_t vertex_inputs = 0;    // VGPR_COMP_CNT
    // Compute.
    uint32_t threads[3] = {};
    uint32_t shared_bytes = 0;

    bool operator==(const State &) const = default;
};

// `registers` as the chip numbers them, from 0. The program's address; 0: none is set.
uint64_t ReadStage(const uint32_t *registers, Stage stage, Start *start, State *state, uint32_t user[16]);

} // namespace gcn
