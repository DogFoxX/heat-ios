#include "memory.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../host/host.h"
#include "errors.h"

#include <algorithm>

namespace kernel {
namespace {

using host::kPage;

uint64_t Up(uint64_t value, uint64_t to) { return (value + to - 1) & ~(to - 1); }
bool PowerOfTwo(uint64_t value) { return value && !(value & (value - 1)); }

} // namespace

Memory &Memory::Get() {
    static Memory memory;
    return memory;
}

void Memory::Begin(const Layout &layout, uint64_t image_bytes) {
    layout_ = layout;
    areas_[layout.image] = {Area::kImage, Up(image_bytes, kPage), 0, kRead | kWrite | kExecute, "(NoName)eboot.bin"};
}

void Memory::Configure(uint64_t direct_bytes, uint64_t flexible_bytes) {
    std::lock_guard hold(lock_);
    direct_bytes_ = direct_bytes, flexible_bytes_ = flexible_bytes;
    blocks_ = {{0, {direct_bytes, -1}}};
    HeatLog("memory", "%llu MiB direct, %llu MiB flexible memory", (unsigned long long)direct_bytes >> 20,
            (unsigned long long)flexible_bytes >> 20);
}

void Memory::Reset() {
    std::lock_guard hold(lock_);
    told_ = nullptr;
    for (const auto &[address, area] : areas_)
        if (area.kind != Area::kReserved) host::Unmap(guest::At(address), area.bytes);
    areas_.clear(), blocks_.clear();
    host::DropPhysical(0, direct_bytes_);
    flexible_used_ = 0;
    refused_ = 0;
    generation_++;
}

void Memory::Tell(uint64_t address, uint64_t bytes, bool mapped) {
    generation_.fetch_add(1, std::memory_order_release);
    if (told_) told_(address, bytes, mapped);
}

// --- Direct memory ------------------------------------------------------------------------------

void Memory::SplitBlock(uint64_t at) {
    auto block = blocks_.upper_bound(at);
    if (block == blocks_.begin()) return;
    --block;
    const uint64_t before = at - block->first;
    if (!before || before >= block->second.bytes) return;
    blocks_[at] = {block->second.bytes - before, block->second.type};
    block->second.bytes = before;
}

int32_t Memory::Allocate(int64_t from, int64_t to, uint64_t bytes, uint64_t alignment, int32_t type, int64_t *physical) {
    if (!physical || !bytes || from < 0 || to < 0 || (alignment && !PowerOfTwo(alignment))) return kInvalid;
    alignment = std::max(alignment, kPage);
    bytes = Up(bytes, kPage);
    std::lock_guard hold(lock_);
    const uint64_t end = std::min(uint64_t(to), direct_bytes_);
    for (const auto &[start, block] : blocks_) {
        if (block.type >= 0) continue;
        const uint64_t at = Up(std::max(start, uint64_t(from)), alignment);
        if (at + bytes > start + block.bytes) continue;
        if (at + bytes > end) break;
        SplitBlock(at);
        SplitBlock(at + bytes);
        blocks_[at].type = type;
        *physical = int64_t(at);
        return kOk;
    }
    HeatLog("memory", "no %llu KiB of direct memory left between 0x%llx and 0x%llx", (unsigned long long)bytes >> 10,
            (long long)from, (long long)to);
    return kAgain;
}

int32_t Memory::Release(int64_t physical, uint64_t bytes, bool checked) {
    if (physical < 0 || (uint64_t(physical) | bytes) & (kPage - 1)) return kInvalid;
    if (!bytes) return kOk;
    const uint64_t from = uint64_t(physical), to = from + bytes;
    std::lock_guard hold(lock_);
    if (to > direct_bytes_) return kInvalid;
    SplitBlock(from);
    SplitBlock(to);
    if (checked)
        for (auto b = blocks_.find(from); b != blocks_.end() && b->first < to; ++b)
            if (b->second.type < 0) return kNoEntry;
    // Whoever still shows it.
    std::vector<std::pair<uint64_t, uint64_t>> shown;
    for (const auto &[address, area] : areas_)
        if (area.kind == Area::kDirect && area.physical < to && area.physical + area.bytes > from) {
            const uint64_t first = std::max(area.physical, from), last = std::min(area.physical + area.bytes, to);
            shown.emplace_back(address + first - area.physical, last - first);
        }
    for (const auto &[address, length] : shown) Clear(address, length);
    for (auto b = blocks_.find(from); b != blocks_.end() && b->first < to;) {
        if (b->second.type >= 0) host::DropPhysical(b->first, b->second.bytes);
        b->second.type = -1;
        if (b != blocks_.begin()) {
            auto before = std::prev(b);
            if (before->second.type < 0) {
                before->second.bytes += b->second.bytes;
                blocks_.erase(b);
                b = before;
            }
        }
        ++b;
    }
    const auto after = blocks_.lower_bound(to);
    if (after != blocks_.end() && after != blocks_.begin() && after->second.type < 0 && std::prev(after)->second.type < 0) {
        std::prev(after)->second.bytes += after->second.bytes;
        blocks_.erase(after);
    }
    return kOk;
}

uint64_t Memory::AvailableDirect() {
    std::lock_guard hold(lock_);
    uint64_t free = 0;
    for (const auto &[start, block] : blocks_)
        if (block.type < 0) free += block.bytes;
    return free;
}

uint64_t Memory::AvailableFlexible() {
    std::lock_guard hold(lock_);
    return flexible_bytes_ > flexible_used_ ? flexible_bytes_ - flexible_used_ : 0;
}

bool Memory::TypeOf(uint64_t physical, int32_t *type, uint64_t *from, uint64_t *to) {
    std::lock_guard hold(lock_);
    auto block = blocks_.upper_bound(physical);
    if (block == blocks_.begin()) return false;
    --block;
    if (block->second.type < 0 || physical >= block->first + block->second.bytes) return false;
    *type = block->second.type;
    auto first = block, last = block;
    while (first != blocks_.begin() && std::prev(first)->second.type == *type) --first;
    while (std::next(last) != blocks_.end() && std::next(last)->second.type == *type) ++last;
    *from = first->first, *to = last->first + last->second.bytes;
    return true;
}

// --- Addresses ----------------------------------------------------------------------------------

void Memory::Split(uint64_t at) {
    auto area = areas_.upper_bound(at);
    if (area == areas_.begin()) return;
    --area;
    const uint64_t before = at - area->first;
    if (!before || before >= area->second.bytes) return;
    Area rest = area->second;
    rest.bytes -= before;
    if (rest.kind == Area::kDirect) rest.physical += before;
    area->second.bytes = before;
    areas_[at] = std::move(rest);
}

void Memory::Clear(uint64_t address, uint64_t bytes) {
    Split(address);
    Split(address + bytes);
    for (auto area = areas_.lower_bound(address); area != areas_.end() && area->first < address + bytes;) {
        const uint64_t start = area->first, length = area->second.bytes;
        const Area::Kind kind = area->second.kind;
        if (kind == Area::kFlexible) flexible_used_ -= std::min(flexible_used_, length);
        area = areas_.erase(area);
        if (kind == Area::kReserved) continue;
        Tell(start, length, false);
        host::Unmap(guest::At(start), length);
    }
}

int32_t Memory::Place(uint64_t *address, uint64_t bytes, uint64_t alignment, int32_t flags) {
    const auto overlap = [&](uint64_t from) { // the area that is in the way, reservations are not
        auto area = areas_.upper_bound(from);
        if (area != areas_.begin() && std::prev(area)->first + std::prev(area)->second.bytes > from) --area;
        while (area != areas_.end() && area->first < from + bytes && area->second.kind == Area::kReserved) ++area;
        return area != areas_.end() && area->first < from + bytes ? area : areas_.end();
    };
    const auto inside = [&](uint64_t from) {
        return (from >= layout_.low && from + bytes <= layout_.low_end) || (from >= layout_.game && from + bytes <= layout_.game_end);
    };
    if (flags & kFixed) {
        if (*address & (kPage - 1)) return kInvalid;
        if (!inside(*address)) return kNoMemory;
        if (flags & kNoOverwrite && overlap(*address) != areas_.end()) return kNoMemory;
        Clear(*address, bytes);
        return kOk;
    }
    if (*address) {
        const uint64_t wanted = Up(*address, alignment);
        if (inside(wanted) && overlap(wanted) == areas_.end()) {
            Clear(wanted, bytes);
            *address = wanted;
            return kOk;
        }
    }
    // The first gap, reservations not touched: after the wanted address if there is one.
    for (const auto &[from, to] : {std::pair(std::max(layout_.low, *address), layout_.low_end),
                                   std::pair(std::max(layout_.game, *address), layout_.game_end), std::pair(layout_.low, layout_.low_end)}) {
        uint64_t at = Up(from, alignment);
        auto area = areas_.upper_bound(at);
        if (area != areas_.begin()) --area;
        for (; at + bytes <= to; ++area) {
            while (area != areas_.end() && area->first + area->second.bytes <= at) ++area;
            if (area == areas_.end() || area->first >= at + bytes) {
                *address = at;
                return kOk;
            }
            at = Up(area->first + area->second.bytes, alignment);
        }
    }
    return kNoMemory;
}

int32_t Memory::MapDirect(uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, int64_t physical, uint64_t alignment) {
    if (!bytes || physical < 0 || uint64_t(physical) & (kPage - 1) || (alignment && !PowerOfTwo(alignment))) return kInvalid;
    bytes = Up(bytes, kPage);
    std::lock_guard hold(lock_);
    for (uint64_t at = uint64_t(physical); at < uint64_t(physical) + bytes;) { // all of it must be allocated
        auto block = blocks_.upper_bound(at);
        if (block == blocks_.begin()) return kInvalid;
        --block;
        if (block->second.type < 0 || at >= block->first + block->second.bytes) return kInvalid;
        at = block->first + block->second.bytes;
    }
    if (const int32_t error = Place(address, bytes, std::max(alignment, kPage), flags)) return error;
    if (!host::MapPhysical(guest::At(*address), uint64_t(physical), bytes)) return kNoMemory;
    areas_[*address] = {Area::kDirect, bytes, uint64_t(physical), protection, "direct_mem"};
    Tell(*address, bytes, true);
    return kOk;
}

int32_t Memory::MapFlexible(uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, const char *name) {
    if (!bytes) return kInvalid;
    bytes = Up(bytes, kPage);
    std::lock_guard hold(lock_);
    if (const int32_t error = Place(address, bytes, 0x10000, flags)) return error;
    if (!host::MapOwn(guest::At(*address), bytes)) return kNoMemory;
    areas_[*address] = {Area::kFlexible, bytes, 0, protection, name ? name : ""};
    flexible_used_ += bytes;
    Tell(*address, bytes, true);
    return kOk;
}

int32_t Memory::Reserve(uint64_t *address, uint64_t bytes, int32_t flags, uint64_t alignment) {
    if (!bytes || bytes & (kPage - 1) || (alignment && !PowerOfTwo(alignment))) return kInvalid;
    std::lock_guard hold(lock_);
    if (const int32_t error = Place(address, bytes, std::max(alignment, kPage), flags)) return error;
    areas_[*address] = {Area::kReserved, bytes, 0, 0, "reserved"};
    return kOk;
}

int32_t Memory::Unmap(uint64_t address, uint64_t bytes) {
    if (!bytes || address & (kPage - 1)) return kInvalid;
    std::lock_guard hold(lock_);
    Clear(address, Up(bytes, kPage));
    return kOk;
}

int32_t Memory::Protect(uint64_t address, uint64_t bytes, int32_t protection) {
    // Only noted: the game's pages stay readable and writable for us and the graphics chip.
    std::lock_guard hold(lock_);
    const uint64_t from = address & ~(kPage - 1), to = Up(address + bytes, kPage);
    Split(from);
    Split(to);
    for (auto area = areas_.lower_bound(from); area != areas_.end() && area->first < to; ++area) area->second.protection = protection;
    return kOk;
}

int32_t Memory::SetType(uint64_t address, uint64_t bytes, int32_t type, int32_t protection) {
    Protect(address, bytes, protection);
    std::lock_guard hold(lock_);
    const uint64_t from = address & ~(kPage - 1), to = Up(address + bytes, kPage);
    for (auto area = areas_.lower_bound(from); area != areas_.end() && area->first < to; ++area) {
        if (area->second.kind != Area::kDirect) continue;
        const uint64_t first = area->second.physical, last = first + area->second.bytes;
        SplitBlock(first);
        SplitBlock(last);
        for (auto b = blocks_.lower_bound(first); b != blocks_.end() && b->first < last; ++b)
            if (b->second.type >= 0) b->second.type = type;
    }
    return kOk;
}

void Memory::SetName(uint64_t address, uint64_t bytes, const char *name) {
    std::lock_guard hold(lock_);
    const uint64_t from = address & ~(kPage - 1), to = Up(address + bytes, kPage);
    for (auto area = areas_.lower_bound(from); area != areas_.end() && area->first < to; ++area)
        if (area->first + area->second.bytes <= to) area->second.name = name;
}

std::vector<std::array<uint64_t, 2>> Memory::Filled(uint64_t *generation) {
    std::lock_guard hold(lock_);
    *generation = this->generation();
    std::vector<std::array<uint64_t, 2>> runs;
    for (const auto &[address, area] : areas_) {
        if (area.kind == Area::kReserved) continue;
        if (!runs.empty() && runs.back()[1] == address) runs.back()[1] += area.bytes;
        else runs.push_back({address, address + area.bytes});
    }
    return runs;
}

bool Memory::Find(uint64_t address, bool next, Found *found) {
    std::lock_guard hold(lock_);
    auto area = areas_.upper_bound(address);
    if (area != areas_.begin() && std::prev(area)->first + std::prev(area)->second.bytes > address) --area;
    else if (!next) return false;
    if (area == areas_.end()) return false;
    *found = {area->first, area->second};
    return true;
}

uint64_t Memory::Take(uint64_t bytes, const char *name) {
    uint64_t address = 0;
    std::lock_guard hold(lock_);
    const uint64_t used = flexible_used_;
    const int32_t error = MapFlexible(&address, bytes, kRead | kWrite, 0, name);
    flexible_used_ = used; // not the game's
    return error ? 0 : address;
}

} // namespace kernel

// --- What the game calls ------------------------------------------------------------------------

using kernel::Memory;
using kernel::Sce;

namespace {

struct VirtualQuery {
    uint64_t start, end;
    int64_t offset;
    int32_t protection, type;
    uint8_t flexible : 1, direct : 1, stack : 1, pooled : 1, committed : 1;
    char name[32];
};
static_assert(sizeof(VirtualQuery) == 72 && offsetof(VirtualQuery, name) == 0x21);

struct BatchEntry {
    uint64_t start, offset, length;
    uint8_t protection, type;
    int16_t reserved;
    int32_t operation; // 0 direct, 1 unmap, 2 protect, 3 flexible, 4 type and protection
};
static_assert(sizeof(BatchEntry) == 32);

} // namespace

// Notes what the game does not get.
static int32_t Given(int32_t error, const char *what, uint64_t address, uint64_t bytes) {
    if (error && Memory::Get().Refuse() <= 30)
        HeatLog("memory", "%s of %llu KiB at %#llx refused: error %d", what, (unsigned long long)bytes >> 10, (unsigned long long)address, error);
    return error;
}

PS4(uint64_t, sceKernelGetDirectMemorySize) { return Memory::Get().direct_bytes(); }

PS4(int32_t, sceKernelAllocateDirectMemory, int64_t from, int64_t to, uint64_t bytes, uint64_t alignment, int32_t type, int64_t *physical) {
    return Sce(Given(Memory::Get().Allocate(from, to, bytes, alignment, type, physical), "direct memory", uint64_t(from), bytes));
}

PS4(int32_t, sceKernelReleaseDirectMemory, int64_t physical, uint64_t bytes) { return Sce(Memory::Get().Release(physical, bytes, false)); }

PS4(int32_t, sceKernelMapDirectMemory, uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, int64_t physical, uint64_t alignment) {
    if (!address) return Sce(kernel::kInvalid);
    const uint64_t wanted = *address;
    return Sce(Given(Memory::Get().MapDirect(address, bytes, protection, flags, physical, alignment), "a view of direct memory", wanted, bytes));
}

PS4(int32_t, sceKernelMapNamedFlexibleMemory, uint64_t *address, uint64_t bytes, int32_t protection, int32_t flags, const char *name) {
    if (!address) return Sce(kernel::kInvalid);
    const uint64_t wanted = *address;
    return Sce(Given(Memory::Get().MapFlexible(address, bytes, protection, flags, name), "flexible memory", wanted, bytes));
}

PS4(int32_t, sceKernelReleaseFlexibleMemory, uint64_t address, uint64_t bytes) { return Sce(Memory::Get().Unmap(address, bytes)); }

PS4(int32_t, munmap, uint64_t address, uint64_t bytes) { return kernel::Posix(Memory::Get().Unmap(address, bytes)); }

PS4(int32_t, mlock, uint64_t, uint64_t) { return 0; }

PS4(int32_t, sceKernelAvailableFlexibleMemorySize, uint64_t *bytes) {
    if (!bytes) return Sce(kernel::kInvalid);
    *bytes = Memory::Get().AvailableFlexible();
    return 0;
}

PS4(int32_t, sceKernelMtypeprotect, uint64_t address, uint64_t bytes, int32_t type, int32_t protection) {
    return Sce(Memory::Get().SetType(address, bytes, type, protection));
}

PS4(int32_t, sceKernelSetVirtualRangeName, uint64_t address, uint64_t bytes, const char *name) {
    if (name) Memory::Get().SetName(address, bytes, name);
    return 0;
}

PS4(int32_t, sceKernelQueryMemoryProtection, uint64_t address, uint64_t *start, uint64_t *end, int32_t *protection) {
    Memory::Found found;
    if (!Memory::Get().Find(address, false, &found)) return Sce(kernel::kAccess);
    if (start) *start = found.address;
    if (end) *end = found.address + found.area.bytes;
    if (protection) *protection = found.area.protection;
    return 0;
}

PS4(int32_t, sceKernelVirtualQuery, uint64_t address, int32_t flags, VirtualQuery *out, uint64_t bytes) {
    if (!out || bytes < sizeof *out) return Sce(kernel::kInvalid);
    Memory::Found found;
    if (!Memory::Get().Find(address, flags & 1, &found)) return Sce(kernel::kAccess);
    const Memory::Area &area = found.area;
    *out = {};
    out->start = found.address, out->end = found.address + area.bytes;
    out->protection = area.protection;
    snprintf(out->name, sizeof out->name, "%s", area.name.c_str());
    if (area.kind == Memory::Area::kReserved) return 0;
    out->committed = 1;
    if (area.kind != Memory::Area::kDirect) {
        out->flexible = 1;
        out->stack = area.name.find("stack") != std::string::npos;
        return 0;
    }
    out->direct = 1;
    uint64_t from = 0, to = 0;
    const uint64_t inside = area.physical + (std::max(address, found.address) - found.address);
    if (Memory::Get().TypeOf(inside, &out->type, &from, &to)) {
        if (from > area.physical) out->start += from - area.physical;
        if (to < area.physical + area.bytes) out->end -= area.physical + area.bytes - to;
    }
    out->offset = int64_t(area.physical + out->start - found.address);
    return 0;
}

PS4(int32_t, sceKernelBatchMap2, BatchEntry *entries, int32_t count, int32_t *done, int32_t flags) {
    Memory &memory = Memory::Get();
    int32_t error = 0, finished = 0;
    for (int32_t i = 0; i < count && !error; i++) {
        if (!entries || !entries[i].length) {
            error = kernel::kInvalid;
            break;
        }
        BatchEntry &e = entries[i];
        switch (e.operation) {
        case 0: error = memory.MapDirect(&e.start, e.length, e.protection, flags, int64_t(e.offset), 0); break;
        case 1: error = memory.Unmap(e.start, e.length); break;
        case 2: error = memory.Protect(e.start, e.length, e.protection); break;
        case 3: error = memory.MapFlexible(&e.start, e.length, e.protection, flags, "anon"); break;
        case 4: error = memory.SetType(e.start, e.length, e.type, e.protection); break;
        default: error = kernel::kInvalid;
        }
        if (error) Given(error, "an entry of several", e.start, e.length);
        finished += !error;
    }
    if (done) *done = finished;
    return Sce(error);
}
