// Films are decoded by the game into a handful of pictures that take turns. We draw a frame some time
// after the game asked for it, and when we are slow the game has decoded a later one into the same
// place by then: the film would jump forward and back. So their contents are kept as they were when
// the game handed over the commands.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace gpu {

struct EarlyCopy {
    uint64_t bytes = 0, number = 0; // number: another one for other contents
    std::shared_ptr<const std::vector<uint8_t>> contents;
};
using EarlyCopies = std::map<uint64_t, EarlyCopy>; // by address

class CopyEarly {
  public:
    // Which pictures; from the renderer's thread.
    void Watch(const std::map<uint64_t, uint64_t> &pictures) { // address, bytes
        const std::lock_guard guard(lock_);
        watched_ = pictures;
        std::erase_if(now_, [&](const auto &copy) {
            const auto at = watched_.find(copy.first);
            return at == watched_.end() || at->second != copy.second.bytes;
        });
    }

    // As they are now. `whole`: compares every byte with the last copy, else some of them.
    // read(address, bytes) gives the memory, or null if it is gone.
    template <typename Read>
    std::shared_ptr<const EarlyCopies> Take(bool whole, Read read) {
        const std::lock_guard guard(lock_);
        if (watched_.empty()) return nullptr;
        for (const auto &[address, bytes] : watched_) {
            const uint8_t *memory = read(address, bytes);
            EarlyCopy &copy = now_[address];
            if (!memory) {
                now_.erase(address);
                continue;
            }
            if (copy.contents && Same(copy.contents->data(), memory, bytes, whole)) continue;
            copy = {bytes, ++number_, std::make_shared<const std::vector<uint8_t>>(memory, memory + bytes)};
        }
        return std::make_shared<const EarlyCopies>(now_);
    }

    static bool Same(const uint8_t *a, const uint8_t *b, uint64_t bytes, bool whole) {
        constexpr uint64_t kSpots = 256, kSpot = 16;
        if (whole || bytes <= kSpots * kSpot) return !memcmp(a, b, bytes);
        const uint64_t step = (bytes - kSpot) / (kSpots - 1);
        for (uint64_t i = 0; i < kSpots; i++)
            if (memcmp(a + i * step, b + i * step, kSpot)) return false;
        return true;
    }

  private:
    std::mutex lock_;
    std::map<uint64_t, uint64_t> watched_;
    EarlyCopies now_;
    uint64_t number_ = 0;
};

} // namespace gpu
