// Which pictures the renderer gives up. Those that are only a copy of the game's memory can be read
// again. Drawn ones cannot, but the game moves its targets about in the same memory, so most of them
// are soon dead: each place would otherwise stay as a picture of its own.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gpu {

struct KeptPicture {
    uint64_t address = 0, end = 0;
    uint64_t bytes = 0;    // of its textures
    uint64_t newest = 0;   // number of the write its contents come from
    uint64_t unused = 0;   // how many pictures were presented since it was used
    bool drawn = false;
    bool replaced = false; // the game has written something else to all of its memory since
};

struct PictureBudget {
    static constexpr uint64_t kInUse = 2;      // presents: still needed by the next frame
    static constexpr uint64_t kDead = 4;       // drawn over by something else, and not used for longer
    static constexpr uint64_t kLongUnused = 30; // drawn, and given up when there is no room
    static constexpr uint64_t kReplaced = 30;   // a copy of memory that another picture has since

    // Copies whose memory the game uses for another picture by now: it loads textures all the time, always into the
    // same pool. In a race they were half of all copies (more than 500 MiB), and filled the budget until what was
    // still in use had to go. A wrong guess costs reading that picture again.
    static std::vector<size_t> Replaced(const std::vector<KeptPicture> &all) {
        std::vector<uint32_t> order(all.size());
        for (size_t i = 0; i < all.size(); i++) order[i] = uint32_t(i);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return all[a].address < all[b].address; });
        std::vector<uint8_t> gone(all.size());
        std::vector<uint32_t> open; // those that reach beyond the address we are at
        const auto check = [&](uint32_t old, uint32_t other) {
            if (!all[old].drawn && all[old].unused > kReplaced && all[other].unused < all[old].unused) gone[old] = 1;
        };
        for (const uint32_t i : order) {
            std::erase_if(open, [&](uint32_t j) { return all[j].end <= all[i].address; });
            for (const uint32_t j : open) check(i, j), check(j, i);
            open.push_back(i);
        }
        std::vector<size_t> forget;
        for (size_t i = 0; i < all.size(); i++)
            if (gone[i]) forget.push_back(i);
        return forget;
    }

    // Indices of what to give up, with `total` bytes in all. `short_of_memory`: iOS is about to close the app.
    static std::vector<size_t> ToForget(const std::vector<KeptPicture> &all, uint64_t total, uint64_t budget, bool short_of_memory) {
        std::vector<size_t> forget, copies, drawn;
        std::vector<KeptPicture> over; // the drawn ones: few of thousands
        for (const KeptPicture &p : all)
            if (p.drawn) over.push_back(p);
        const auto take = [&](size_t i) {
            forget.push_back(i);
            total -= std::min(total, all[i].bytes);
        };
        for (size_t i = 0; i < all.size(); i++) {
            const KeptPicture &p = all[i];
            if (p.unused <= kInUse) continue;
            if (!p.drawn) copies.push_back(i);
            else if (p.unused > kDead && (p.replaced || DrawnOver(over, p))) take(i);
            else drawn.push_back(i);
        }
        if (total <= budget) return forget;
        // Some more than needed: whoever looked something up has to do that again after this.
        const uint64_t enough = budget - budget / 16;
        const auto oldest_first = [&](std::vector<size_t> &list) {
            std::sort(list.begin(), list.end(), [&](size_t a, size_t b) { return all[a].unused > all[b].unused; });
        };
        oldest_first(copies), oldest_first(drawn);
        for (size_t i : copies)
            if (total > enough) take(i);
        for (size_t i : drawn)
            if (total > enough && (short_of_memory || all[i].unused > kLongUnused)) take(i);
        return forget;
    }

  private:
    static bool DrawnOver(const std::vector<KeptPicture> &all, const KeptPicture &p) {
        return std::any_of(all.begin(), all.end(), [&](const KeptPicture &q) {
            return q.newest > p.newest && q.address < p.end && q.end > p.address;
        });
    }
};

} // namespace gpu
