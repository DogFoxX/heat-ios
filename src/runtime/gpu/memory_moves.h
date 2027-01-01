// The game closes gaps in its long lists by moving hundreds of entries of 64 bytes down, one dispatch for each, and each
// writes where the one before read: waiting for one another is nearly all that they cost. So those that go on where the
// last one ended become one.
#pragma once
#include <cstdint>

namespace gpu {

struct MemoryMove {
    uint64_t source = 0, target = 0, bytes = 0;

    // Makes the two one if that leaves the same in memory as one after the other.
    bool Join(const MemoryMove &next) {
        constexpr uint64_t kMost = 1 << 20;
        const uint64_t all = bytes + next.bytes;
        if (!bytes || next.source != source + bytes || next.target != target + bytes || all > kMost) return false;
        // Upwards the next one could read what this one wrote.
        if (target > source && target < source + all) return false;
        bytes = all;
        return true;
    }
    // It writes over what it has yet to read, so it has to go by way of other memory.
    bool Overlaps() const { return source < target + bytes && target < source + bytes; }
    bool Writes(uint64_t address, uint64_t count) const { return bytes && address < target + bytes && target < address + count; }
};

} // namespace gpu
