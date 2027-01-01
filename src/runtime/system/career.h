// What the launcher shows of a profile's save: cash and reputation. The game keeps its career in the
// save "sce_sdmemory", encrypted; the format is in docs/SAVES.md. Only read here, never written.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace console {

struct Career {
    bool saved = false;  // the game has written one
    bool known = false;  // and it could be read: what follows is from it
    int64_t changed = 0; // when it was written, seconds since 1970
    int64_t cash = 0;
    int level = 1;       // as the game shows it, from 1
    std::string stored;  // the numbers it comes from, for the log
};

// The folder with a profile's saves.
Career ReadCareer(const std::string &saves);
// memory.dat's content, decrypted; empty if it is something else or damaged.
std::vector<uint8_t> DecryptCareer(const std::vector<uint8_t> &file);

} // namespace console
