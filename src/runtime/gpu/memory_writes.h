// Who changed which part of the game's memory last. Pictures are copies of that memory, so this
// says when one is out of date. Each write has a number that grows.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace gpu {

class MemoryWrites {
  public:
    struct Found {
        uint64_t number = 0;  // the newest write, 0: none
        uint64_t bytes = 0;   // of the range that such writes changed
        bool by_gpu = false;  // one of them came from a shader: wait for it before reading
    };

    void Add(uint64_t address, uint64_t bytes, uint64_t number, bool by_gpu) {
        if (!bytes) return;
        const uint64_t end = address + bytes;
        // Cut what lies around the range, drop what lies in it.
        auto at = writes_.lower_bound(address);
        if (at != writes_.begin()) {
            auto before = std::prev(at);
            const Write old = before->second;
            if (old.end > address) {
                before->second.end = address;
                if (old.end > end) writes_[end] = old;
            }
        }
        for (at = writes_.lower_bound(address); at != writes_.end() && at->first < end;) {
            const Write old = at->second;
            at = writes_.erase(at);
            if (old.end > end) {
                writes_[end] = old;
                break;
            }
        }
        writes_[address] = {end, number, by_gpu};
    }

    // Writes in the range with a number above `after`.
    Found Newer(uint64_t address, uint64_t bytes, uint64_t after) const {
        Found found;
        const uint64_t end = address + bytes;
        auto at = writes_.upper_bound(address);
        if (at != writes_.begin() && std::prev(at)->second.end > address) --at;
        for (; at != writes_.end() && at->first < end; ++at) {
            if (at->second.number <= after) continue;
            found.number = std::max(found.number, at->second.number);
            found.bytes += std::min(end, at->second.end) - std::max(address, at->first);
            found.by_gpu |= at->second.by_gpu;
        }
        return found;
    }

    // Forgets writes up to `number` that lie in none of these ranges (first address, end): nothing
    // that is there now asks for them, and what comes later reads memory anyway.
    void Prune(std::vector<std::pair<uint64_t, uint64_t>> ranges, uint64_t number) {
        std::sort(ranges.begin(), ranges.end());
        size_t next = 0;
        uint64_t reached = 0; // the largest end of the ranges that begin before the write's end
        for (auto at = writes_.begin(); at != writes_.end();) {
            for (; next < ranges.size() && ranges[next].first < at->second.end; next++) reached = std::max(reached, ranges[next].second);
            if (at->second.number <= number && reached <= at->first) at = writes_.erase(at);
            else ++at;
        }
    }

    size_t size() const { return writes_.size(); }

  private:
    struct Write {
        uint64_t end, number;
        bool by_gpu;
    };
    std::map<uint64_t, Write> writes_; // by first address, never overlapping
};

// The number of the last write to each 16 KiB, to see fast that nothing happened to a picture.
class LastWrites {
  public:
    explicit LastWrites(uint64_t memory_bytes)
        : count_(memory_bytes / kPiece + 1), last_(static_cast<uint64_t *>(calloc(count_, sizeof(uint64_t)))) {}

    void Add(uint64_t address, uint64_t end, uint64_t number) {
        if (!last_ || end <= address) return;
        for (uint64_t i = address / kPiece; i <= (end - 1) / kPiece && i < count_; i++) last_.get()[i] = number;
    }
    // Whether any of it may have been written after `number`.
    bool After(uint64_t address, uint64_t end, uint64_t number) const {
        if (!last_ || end <= address) return true;
        for (uint64_t i = address / kPiece; i <= (end - 1) / kPiece && i < count_; i++)
            if (last_.get()[i] > number) return true;
        return false;
    }

  private:
    static constexpr uint64_t kPiece = 16 << 10;
    struct Free {
        void operator()(uint64_t *memory) const { free(memory); }
    };
    uint64_t count_;
    std::unique_ptr<uint64_t[], Free> last_; // zeros take no memory until they are written
};

} // namespace gpu
