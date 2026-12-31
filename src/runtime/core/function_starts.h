// Where the functions of a program begin, as its file lists them (LC_FUNCTION_STARTS): distances,
// each in groups of seven bits, lowest first.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

class FunctionStarts {
  public:
    void Read(const uint8_t *list, size_t bytes) {
        starts_.clear();
        uint64_t at = 0, distance = 0;
        uint32_t shift = 0;
        for (size_t i = 0; i < bytes; i++) {
            if (shift < 64) distance |= uint64_t(list[i] & 0x7F) << shift;
            shift += 7;
            if (list[i] & 0x80) continue;
            if (!distance) break; // the end; zeros fill it up
            at += distance;
            if (at > UINT32_MAX) break;
            starts_.push_back(uint32_t(at));
            distance = shift = 0;
        }
    }
    // The function that this offset in the program lies in; 0: before the first.
    uint32_t Find(uint64_t offset) const {
        const auto after = std::upper_bound(starts_.begin(), starts_.end(), offset);
        return after == starts_.begin() ? 0 : *std::prev(after);
    }
    size_t size() const { return starts_.size(); }

  private:
    std::vector<uint32_t> starts_;
};
