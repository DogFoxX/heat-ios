// What the runtime must know of the game's files: tools/game_tables.py writes it from the
// translation's output to out/translated/game_tables.cpp. Addresses are places in the image.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

namespace kernel {

struct GameModule {
    struct Export {
        const char *id; // 11 characters, made from the name (Modules::Id)
        uint64_t place;
    };
    struct Segment {
        uint64_t place, bytes;
        int32_t protection; // 1 execute, 2 write, 4 read
    };
    const char *name; // "libc.prx"
    std::span<const Export> exports;
    std::span<const uint64_t> starts; // functions to run when it is started
    std::span<const Segment> segments;
    uint64_t frame_index, frame_index_bytes, frames, frames_bytes; // for unwinding
};

struct GameVariables { // of threads
    uint64_t start, start_bytes, bytes, offset;
};

struct GameTables {
    const char *title_version;                          // of the files that were translated
    uint64_t image_bytes, parameters, entry;
    std::span<const GameModule> modules;                // the executable first
    std::span<const GameModule::Export> system;         // functions of the PS4 at their addresses
    std::span<const GameVariables> variables;
};
extern const GameTables game;

} // namespace kernel
