// The game's memory as the renderer sees it. The PS4's processor and graphics chip share one
// address space, so an address in a command or a descriptor is an offset into this memory.
#pragma once
#include <algorithm>
#include <cstdint>

namespace gpu {

struct GuestMemory {
    uint8_t *base = nullptr;
    uint64_t size = 0;
    // Narrows the range around `address` to where the game has memory; empty if it has none there.
    // Null: everything is there, as in a test.
    void (*mapped)(uint64_t address, uint64_t *start, uint64_t *end) = nullptr;

    // How many of the bytes the game has there, from the first one on.
    uint64_t Readable(uint64_t address, uint64_t bytes) const {
        if (!address || address >= size) return 0;
        uint64_t start = address, end = address + std::min(bytes, size - address);
        Mapped(address, &start, &end);
        return end > address ? end - address : 0;
    }

    // Null when any of the bytes is not in the game's memory.
    void *At(uint64_t address, uint64_t bytes) const {
        if (!address || bytes > size || address > size - bytes) return nullptr;
        return !mapped || Readable(address, bytes) == bytes ? base + address : nullptr;
    }

    void Mapped(uint64_t address, uint64_t *start, uint64_t *end) const {
        if (mapped) mapped(address, start, end);
    }
};

} // namespace gpu
