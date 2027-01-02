// The memory in which the PS4's graphics chip notes for each tile of a target whether it is cleared
// or drawn to (CMASK, HTILE). The game clears a target by filling it, and puts other things there as
// soon as it is done with the target. Asked with every draw, so looking something up must not get
// slower the more the game has used.
#pragma once
#include <algorithm>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace gpu {

class TileMemory {
  public:
    // The game filled this memory. `clears`: with the value for "cleared".
    void Fill(uint64_t address, uint64_t bytes, bool clears) {
        Written(address, bytes);
        if (clears && bytes) fills_[address] = {address + bytes, {}};
    }

    // Something else was written there: what lies in it is not about tiles any more.
    void Written(uint64_t address, uint64_t bytes) {
        const uint64_t end = address + bytes;
        auto at = fills_.upper_bound(address);
        if (at != fills_.begin() && std::prev(at)->second.end > address) --at;
        while (at != fills_.end() && at->first < end) at = fills_.erase(at);
        for (auto d = drawn_.lower_bound(address > longest_ ? address - longest_ : 0); d != drawn_.end() && d->first < end;)
            if (d->first + d->second > address) d = drawn_.erase(d);
            else ++d;
    }

    // Whether the target with these tiles is cleared. Says so only once for each fill.
    bool TakeClear(uint64_t tiles, uint32_t slice) {
        auto at = fills_.upper_bound(tiles);
        if (at == fills_.begin() || (--at)->second.end <= tiles) return false;
        auto &taken = at->second.taken;
        const std::pair<uint64_t, uint32_t> target(tiles, slice);
        if (std::find(taken.begin(), taken.end(), target) != taken.end()) return false;
        taken.push_back(target);
        return true;
    }

    // A target with these tiles was drawn to.
    void Drawn(uint64_t tiles, uint64_t bytes) {
        drawn_[tiles] = bytes;
        longest_ = std::max(longest_, bytes);
    }

    // Whether these are the tiles of a target that was drawn to, all of them and nothing else. Says so only once. What
    // merely reaches into such tiles is about something else: the game's processor puts new things there when it is done
    // with the target, and nobody tells us.
    bool TakeDrawn(uint64_t tiles, uint64_t bytes) {
        const auto at = drawn_.find(tiles);
        if (at == drawn_.end() || at->second != bytes) return false;
        drawn_.erase(at);
        return true;
    }

    size_t size() const { return fills_.size() + drawn_.size(); }

  private:
    struct Filled {
        uint64_t end;
        std::vector<std::pair<uint64_t, uint32_t>> taken; // tiles and slice
    };
    std::map<uint64_t, Filled> fills_; // by first address, never overlapping
    std::map<uint64_t, uint64_t> drawn_;
    uint64_t longest_ = 0; // of these
};

} // namespace gpu
