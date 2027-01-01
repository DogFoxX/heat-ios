// The game's memory: which addresses hold what, and the console's physical ("direct") memory that
// they can show. Addresses are guest addresses.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace kernel {

enum Protection : int32_t { kRead = 1, kWrite = 2, kExecute = 4, kGpuRead = 0x10, kGpuWrite = 0x20 };
enum MapFlag : int32_t { kFixed = 0x10, kNoOverwrite = 0x80 };

// Where things go. Set before anything else runs.
struct Layout {
    uint64_t image;                // address of the game's image, a multiple of 64 KiB
    uint64_t low, low_end;         // for what the system places itself; begins after the image
    uint64_t game, game_end;       // for what the game places at addresses of its own choice
};

class Memory {
  public:
    struct Area {
        enum Kind : uint8_t { kReserved, kDirect, kFlexible, kImage } kind;
        uint64_t bytes;
        uint64_t physical; // of kDirect
        int32_t protection;
        std::string name;
    };
    struct Found {
        uint64_t address;
        Area area;
    };

    static Memory &Get();

    void Begin(const Layout &layout, uint64_t image_bytes);
    const Layout &layout() const { return layout_; }
    // How much the game gets, from its process parameters.
    void Configure(uint64_t direct_bytes, uint64_t flexible_bytes);
    void Reset(); // no address has memory any more

    // Direct memory. Errors are kernel::Error.
    int32_t Allocate(int64_t from, int64_t to, uint64_t bytes, uint64_t alignment, int32_t type, int64_t *physical);
    int32_t Release(int64_t physical, uint64_t bytes, bool checked);
    uint64_t direct_bytes() const { return direct_bytes_; }
    uint64_t AvailableDirect();
    uint64_t AvailableFlexible();
    uint32_t Refuse() { return ++refused_; } // counts what the game asked for and did not get
    uint32_t refused() const { return refused_; }

    // Addresses. *address is where to put it (0: anywhere) and then where it is.
    int32_t MapDirect(uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, int64_t physical, uint64_t alignment);
    int32_t MapFlexible(uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, const char *name);
    int32_t Reserve(uint64_t *address, uint64_t bytes, int32_t flags, uint64_t alignment);
    int32_t Unmap(uint64_t address, uint64_t bytes);
    int32_t Protect(uint64_t address, uint64_t bytes, int32_t protection);
    int32_t SetType(uint64_t address, uint64_t bytes, int32_t type, int32_t protection);
    void SetName(uint64_t address, uint64_t bytes, const char *name);

    // The area that holds the address, or with next the first one after it.
    bool Find(uint64_t address, bool next, Found *found);
    // All runs of addresses {start, end} with memory behind them, in order. They are good as long as
    // generation() gives the same number.
    std::vector<std::array<uint64_t, 2>> Filled(uint64_t *generation);
    uint64_t generation() const { return generation_.load(std::memory_order_acquire); }
    // The type of the direct memory there, and the run of allocated memory of that type around it.
    bool TypeOf(uint64_t physical, int32_t *type, uint64_t *from, uint64_t *to);

    // Memory of our own in the game's address space, zeroed (stacks, thread blocks). 0 when it is full.
    uint64_t Take(uint64_t bytes, const char *name);
    void Give(uint64_t address, uint64_t bytes) { Unmap(address, bytes); }

    // Called after addresses got other memory (true) or lost theirs (false).
    void OnChange(std::function<void(uint64_t address, uint64_t bytes, bool mapped)> told) { told_ = std::move(told); }

  private:
    struct Block { // of direct memory
        uint64_t bytes;
        int32_t type; // -1: free
    };
    using Areas = std::map<uint64_t, Area>;

    int32_t Place(uint64_t *address, uint64_t bytes, uint64_t alignment, int32_t flags); // makes room; locked
    void Clear(uint64_t address, uint64_t bytes);                                        // locked
    void Split(uint64_t address);
    void SplitBlock(uint64_t physical);
    void Join(uint64_t around);
    void Tell(uint64_t address, uint64_t bytes, bool mapped);

    std::recursive_mutex lock_;
    Layout layout_{};
    Areas areas_;
    std::map<uint64_t, Block> blocks_;
    uint64_t direct_bytes_ = 0, flexible_bytes_ = 0, flexible_used_ = 0;
    std::function<void(uint64_t, uint64_t, bool)> told_;
    std::atomic<uint64_t> generation_{1};
    std::atomic<uint32_t> refused_{0};
};

} // namespace kernel
