#include "package.h"

#include "../host/host.h"

#include <algorithm>
#include <cstring>

namespace content {
namespace {

template <class T> T Little(const uint8_t *at) {
    T value;
    memcpy(&value, at, sizeof value);
    return value;
}
uint32_t Big32(const uint8_t *at) { return __builtin_bswap32(Little<uint32_t>(at)); }
uint64_t Big64(const uint8_t *at) { return __builtin_bswap64(Little<uint64_t>(at)); }

constexpr uint64_t kPlain = 0x10000; // the image's first block is not encrypted
constexpr uint64_t kSector = XtsDecryptor::kSector;
constexpr size_t kMostAtOnce = 1 << 20;

} // namespace

Parameters Parameters::Read(const uint8_t *data, size_t bytes) {
    Parameters out;
    if (bytes < 20 || memcmp(data, "\0PSF", 4)) return out;
    const uint32_t keys = Little<uint32_t>(data + 8), values = Little<uint32_t>(data + 12), count = Little<uint32_t>(data + 16);
    for (uint32_t i = 0; i < count && 20 + 16 * (i + 1) <= bytes; i++) {
        const uint8_t *entry = data + 20 + 16 * i;
        const uint64_t key = uint64_t(keys) + Little<uint16_t>(entry), length = Little<uint32_t>(entry + 4),
                       value = uint64_t(values) + Little<uint32_t>(entry + 12);
        if (key >= bytes || value + length > bytes) break;
        const std::string name(reinterpret_cast<const char *>(data + key), strnlen(reinterpret_cast<const char *>(data + key), bytes - key));
        if (Little<uint16_t>(entry + 2) == 0x0404) {
            if (length >= 4) out.numbers[name] = Little<uint32_t>(data + value);
        } else {
            const auto *text = reinterpret_cast<const char *>(data + value);
            out.texts[name] = std::string(text, strnlen(text, length));
        }
    }
    return out;
}

Package::~Package() = default;

std::unique_ptr<Package> Package::Open(const std::string &path, std::string *why) {
    const auto fail = [&](const char *text) { return *why = text, nullptr; };
    std::unique_ptr<Package> p(new Package);
    p->path_ = path;
    p->file_ = host::File::Open(path, host::File::kReadOnly);
    if (!p->file_) return fail("The file can't be opened.");
    p->head_.resize(0x2000);
    if (p->file_->ReadAt(0, p->head_.data(), p->head_.size()) != int64_t(p->head_.size()) || memcmp(p->head_.data(), "\x7F" "CNT", 4))
        return fail("This is not a PS4 package.");
    const uint8_t *head = p->head_.data();
    p->content_id_ = std::string(reinterpret_cast<const char *>(head + 0x40), strnlen(reinterpret_cast<const char *>(head + 0x40), 36));
    p->image_ = Big64(head + 0x410), p->image_bytes_ = Big64(head + 0x418);
    if (p->file_->Size() < int64_t(p->image_ + p->image_bytes_)) return fail("The file is not complete.");
    const std::vector<uint8_t> parameters = p->Item(kParameters);
    p->parameters_ = Parameters::Read(parameters.data(), parameters.size());
    if (p->category().empty()) return fail("The package has no param.sfo.");
    return p;
}

std::vector<uint8_t> Package::Item(uint32_t id) const {
    const uint32_t count = Big32(&head_[0x10]), table = Big32(&head_[0x18]);
    if (count > 4096) return {};
    std::vector<uint8_t> entries(count * 32);
    if (file_->ReadAt(table, entries.data(), entries.size()) != int64_t(entries.size())) return {};
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry = &entries[32 * i];
        if (Big32(entry) != id || Big32(entry + 20) > 16 << 20) continue;
        std::vector<uint8_t> item(Big32(entry + 20));
        if (file_->ReadAt(Big32(entry + 16), item.data(), item.size()) == int64_t(item.size())) return item;
    }
    return {};
}

std::vector<uint8_t> Package::icon() const { return Item(kIcon); }

bool Package::OpenImage(std::string *why) {
    const auto fail = [&](const char *text) { return *why = text, false; };
    std::vector<uint8_t> head(0x1000);
    if (file_->ReadAt(int64_t(image_), head.data(), head.size()) != int64_t(head.size()) || Little<uint64_t>(&head[8]) != 20130315)
        return fail("The package has no image that can be read.");
    // The keys come from the content ID and the passcode that packages without a secret one have.
    const uint8_t one[4] = {0, 0, 0, 1};
    char id[48] = {};
    memcpy(id, &head_[0x40], 36);
    uint8_t parts[96];
    memcpy(parts, Sha256(one, 4).data(), 32);
    memcpy(parts + 32, Sha256(id, 48).data(), 32);
    memset(parts + 64, '0', 32);
    const Digest first = Sha256(parts, 96);
    const uint8_t *seed = &head[0x370];
    uint8_t numbered[20] = {1};
    memcpy(numbered + 4, seed, 16);
    FileSystem outer;
    bool open = false;
    for (const Digest &key : {HmacSha256(first.data(), 32, seed, 16), first}) { // the newer way first
        const Digest keys = HmacSha256(key.data(), 32, numbered, 20);
        decryptor_.emplace(keys.data(), keys.data() + 16);
        uint8_t inode[0x1000];
        if (!ReadOuter(kPlain, inode, sizeof inode)) return fail("The file can't be read.");
        open = (Little<uint16_t>(inode) & 0xF000) == 0x4000 && Little<uint64_t>(inode + 8) < 1ull << 40;
        if (open) break;
    }
    if (!open) return fail("The package can only be opened with keys of a console.");
    if (!ReadFileSystem(&Package::ReadOuter, head.data(), &outer)) return fail("The package's image is damaged.");
    const auto find = [](const std::vector<Name> &names, const char *name) {
        const auto found = std::find_if(names.begin(), names.end(), [&](const Name &n) { return n.name == name; });
        return found == names.end() ? 0 : found->inode;
    };
    const uint32_t root = find(ReadFolder(&Package::ReadOuter, outer, outer.root), "uroot");
    const uint32_t file = root ? find(ReadFolder(&Package::ReadOuter, outer, root), "pfs_image.dat") : 0;
    if (!file || file >= outer.inodes.size()) return fail("The package's image is damaged.");
    packed_ = uint64_t(outer.inodes[file].first) * outer.block;
    uint8_t table[0x40];
    if (!ReadOuter(packed_, table, sizeof table) || memcmp(table, "PFSC", 4)) return fail("The package's image is packed in an unknown way.");
    packed_block_ = Little<uint64_t>(table + 0x10);
    const uint64_t bytes = Little<uint64_t>(table + 0x28);
    if (packed_block_ != 0x10000 || bytes >> 40) return fail("The package's image is packed in an unknown way.");
    places_.resize(bytes / packed_block_ + 1);
    if (!ReadOuter(packed_ + Little<uint64_t>(table + 0x18), places_.data(), places_.size() * 8)) return fail("The file can't be read.");
    FileSystem inner;
    uint8_t inner_head[0x400];
    if (!ReadInner(0, inner_head, sizeof inner_head) || !ReadFileSystem(&Package::ReadInner, inner_head, &inner))
        return fail("The package's files are damaged.");
    const uint32_t top = find(ReadFolder(&Package::ReadInner, inner, inner.root), "uroot");
    if (!top) return fail("The package's files are damaged.");
    Walk(inner, top, "", 0);
    return true;
}

bool Package::ReadOuter(uint64_t offset, void *to, size_t bytes) const {
    thread_local std::vector<uint8_t> sectors;
    auto *out = static_cast<uint8_t *>(to);
    while (bytes) {
        const uint64_t start = offset & ~(kSector - 1);
        const size_t part = std::min(bytes, kMostAtOnce - size_t(offset - start));
        const size_t whole = size_t((offset + part + kSector - 1) & ~(kSector - 1)) - size_t(start);
        if (start + whole > image_bytes_ || start < kPlain) return false;
        if (sectors.size() < whole) sectors.resize(whole);
        if (file_->ReadAt(int64_t(image_ + start), sectors.data(), whole) != int64_t(whole)) return false;
        decryptor_->Decrypt(sectors.data(), whole, start / kSector);
        memcpy(out, &sectors[offset - start], part);
        out += part, offset += part, bytes -= part;
    }
    return true;
}

std::shared_ptr<const std::vector<uint8_t>> Package::Block(uint64_t number) const {
    {
        std::lock_guard hold(lock_);
        if (const auto found = where_.find(number); found != where_.end()) {
            kept_.splice(kept_.begin(), kept_, found->second);
            return found->second->second;
        }
    }
    const uint64_t at = places_[number], stored = places_[number + 1] - at;
    auto block = std::make_shared<std::vector<uint8_t>>(packed_block_);
    if (stored == packed_block_) {
        if (!ReadOuter(packed_ + at, block->data(), packed_block_)) return nullptr;
    } else if (stored && stored < packed_block_) {
        thread_local std::vector<uint8_t> text;
        text.resize(stored);
        if (!ReadOuter(packed_ + at, text.data(), stored) || !host::Inflate(text.data() + 2, stored - 2, block->data(), block->size())) return nullptr;
    } // more than a block, or nothing: zeros
    std::lock_guard hold(lock_);
    if (where_.contains(number)) return block;
    kept_.emplace_front(number, block);
    where_[number] = kept_.begin();
    if (kept_.size() > kKeep) where_.erase(kept_.back().first), kept_.pop_back();
    return block;
}

bool Package::ReadInner(uint64_t offset, void *to, size_t bytes) const {
    auto *out = static_cast<uint8_t *>(to);
    while (bytes) {
        uint64_t number = offset / packed_block_;
        const size_t inside = size_t(offset % packed_block_);
        if (number + 1 >= places_.size()) return false;
        // Whole blocks that are stored as they are lie one behind the other: read at once.
        size_t whole = 0;
        while (!inside && whole + packed_block_ <= bytes && number + 1 < places_.size() && places_[number + 1] - places_[number] == packed_block_)
            whole += packed_block_, number++;
        size_t part = whole;
        if (whole) {
            if (!ReadOuter(packed_ + places_[offset / packed_block_], out, whole)) return false;
        } else {
            const auto block = Block(number);
            if (!block) return false;
            part = std::min(bytes, size_t(packed_block_) - inside);
            memcpy(out, block->data() + inside, part);
        }
        out += part, offset += part, bytes -= part;
    }
    return true;
}

bool Package::ReadFileSystem(Reader reader, const uint8_t *head, FileSystem *out) const {
    const uint16_t mode = Little<uint16_t>(head + 0x1C);
    out->block = Little<uint32_t>(head + 0x20);
    const uint64_t count = Little<uint64_t>(head + 0x30), blocks = Little<uint64_t>(head + 0x40);
    out->root = Little<uint64_t>(head + 0x48);
    const bool is_signed = mode & 1;
    if (mode & 2 || out->block < 0x1000 || out->block > 0x100000 || count > 1 << 20 || blocks > 1 << 16) return false;
    const size_t size = is_signed ? 0x2C8 : 0xA8;
    std::vector<uint8_t> data(out->block);
    for (uint64_t b = 0; b < blocks; b++) {
        if (!(this->*reader)((1 + b) * out->block, data.data(), data.size())) return false;
        for (size_t at = 0; at + size <= data.size() && out->inodes.size() < count; at += size) {
            const uint8_t *inode = &data[at];
            out->inodes.push_back({Little<uint16_t>(inode), Little<uint64_t>(inode + 8), Little<uint32_t>(inode + 0x60),
                                   Little<uint32_t>(inode + 0x64 + (is_signed ? 32 : 0))});
        }
    }
    return out->root < out->inodes.size();
}

std::vector<Package::Name> Package::ReadFolder(Reader reader, const FileSystem &system, uint64_t number) const {
    std::vector<Name> names;
    if (number >= system.inodes.size()) return names;
    const Inode &inode = system.inodes[number];
    if (inode.blocks > 4096) return names;
    std::vector<uint8_t> data(size_t(inode.blocks) * system.block);
    if (!(this->*reader)(uint64_t(inode.first) * system.block, data.data(), data.size())) return names;
    for (size_t block = 0; block < data.size(); block += system.block)
        for (size_t at = block; at + 16 <= block + system.block;) {
            const uint32_t type = Little<uint32_t>(&data[at + 4]), length = Little<uint32_t>(&data[at + 8]), size = Little<uint32_t>(&data[at + 12]);
            if (size < 16 || length > size - 16 || at + size > block + system.block) break;
            if (type == 2 || type == 3)
                names.push_back({Little<uint32_t>(&data[at]), type == 3, std::string(reinterpret_cast<const char *>(&data[at + 16]), length)});
            at += size;
        }
    return names;
}

void Package::Walk(const FileSystem &system, uint64_t folder, const std::string &path, int depth) {
    if (depth > 16) return;
    for (const Name &name : ReadFolder(&Package::ReadInner, system, folder)) {
        if (name.inode >= system.inodes.size()) continue;
        const Inode &inode = system.inodes[name.inode];
        const std::string whole = path + name.name;
        files_[whole] = {uint64_t(inode.first) * system.block, name.folder ? 0 : inode.bytes, name.folder};
        if (name.folder) Walk(system, name.inode, whole + "/", depth + 1);
    }
}

size_t Package::Read(const Entry &entry, uint64_t offset, void *to, size_t bytes) const {
    if (offset >= entry.bytes) return 0;
    bytes = size_t(std::min<uint64_t>(bytes, entry.bytes - offset));
    return ReadInner(entry.offset + offset, to, bytes) ? bytes : 0;
}

} // namespace content
