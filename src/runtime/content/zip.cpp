#include "zip.h"

#include "../host/host.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace content {
namespace {

constexpr uint64_t kMostDeflated = 512ull << 20; // these are unpacked in memory; a DLC of Heat has about 1 MB
constexpr uint64_t kMostDirectory = 64ull << 20;
constexpr uint16_t kTime = 0x5455;         // the part with the time, in UTC
constexpr uint32_t kFull = 0xFFFFFFFF; // the value is in the part for large files

template <class T> T Get(const uint8_t *from) {
    T value;
    memcpy(&value, from, sizeof value);
    return value;
}

uint32_t Crc(uint32_t crc, const uint8_t *data, size_t bytes) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            t[i] = i;
            for (int bit = 0; bit < 8; bit++) t[i] = t[i] >> 1 ^ (t[i] & 1 ? 0xEDB88320 : 0);
        }
        return t;
    }();
    for (crc = ~crc; bytes--; data++) crc = crc >> 8 ^ table[(crc ^ *data) & 255];
    return ~crc;
}

} // namespace

Zip::~Zip() = default;

std::unique_ptr<Zip> Zip::Open(const std::string &path, std::string *why) {
    std::unique_ptr<Zip> zip(new Zip);
    zip->file_ = host::File::Open(path, host::File::kReadOnly);
    if (!zip->file_) return *why = "it can't be opened", nullptr;
    const host::File &file = *zip->file_;
    const uint64_t size = zip->size_ = uint64_t(std::max<int64_t>(0, file.Size()));
    const auto read = [&](uint64_t at, void *to, size_t bytes) {
        return at <= size && bytes <= size - at && file.ReadAt(int64_t(at), to, bytes) == int64_t(bytes);
    };
    *why = "it is not a .zip, or not a complete one";
    // The directory's place is in the last record, which only a comment can follow.
    std::vector<uint8_t> tail(size_t(std::min<uint64_t>(size, 0xFFFF + 22)));
    if (tail.size() < 22 || !read(size - tail.size(), tail.data(), tail.size())) return nullptr;
    size_t end = tail.size() - 22;
    while (Get<uint32_t>(&tail[end]) != 0x06054B50)
        if (!end--) return nullptr;
    uint64_t count = Get<uint16_t>(&tail[end + 10]), bytes = Get<uint32_t>(&tail[end + 12]), at = Get<uint32_t>(&tail[end + 16]);
    const uint64_t end_at = size - tail.size() + end;
    uint8_t place[20], large[56];
    if ((count == 0xFFFF || bytes == kFull || at == kFull) && end_at >= 20 && read(end_at - 20, place, 20) && Get<uint32_t>(place) == 0x07064B50 &&
        read(Get<uint64_t>(place + 8), large, 56) && Get<uint32_t>(large) == 0x06064B50)
        count = Get<uint64_t>(large + 32), bytes = Get<uint64_t>(large + 40), at = Get<uint64_t>(large + 48);
    if (bytes > kMostDirectory) return nullptr;
    std::vector<uint8_t> directory(size_t(bytes), 0);
    if (!read(at, directory.data(), directory.size())) return nullptr;
    size_t next = 0;
    for (uint64_t n = 0; n < count; n++) {
        if (directory.size() - next < 46) return nullptr;
        const uint8_t *d = &directory[next];
        const size_t name = Get<uint16_t>(d + 28), extra = Get<uint16_t>(d + 30), all = 46 + name + extra + Get<uint16_t>(d + 32);
        if (Get<uint32_t>(d) != 0x02014B50 || all > directory.size() - next) return nullptr;
        Entry e;
        e.path.assign(reinterpret_cast<const char *>(d + 46), name);
        std::replace(e.path.begin(), e.path.end(), '\\', '/');
        e.method = Get<uint16_t>(d + 8) & 1 ? 0xFFFF : Get<uint16_t>(d + 10); // locked with a password: as an unknown method
        e.crc = Get<uint32_t>(d + 16), e.stored = Get<uint32_t>(d + 20), e.bytes = Get<uint32_t>(d + 24), e.at = Get<uint32_t>(d + 42);
        const uint8_t *more = d + 46 + name, *over = more + extra;
        while (over - more >= 4) {
            const uint8_t *value = more + 4, *stop = value + Get<uint16_t>(more + 2);
            if (stop > over) break;
            if (Get<uint16_t>(more) == 1)
                for (uint64_t *field : {&e.bytes, &e.stored, &e.at})
                    if (*field == kFull && stop - value >= 8) *field = Get<uint64_t>(value), value += 8;
            if (Get<uint16_t>(more) == kTime && stop - value >= 5 && value[0] & 1) e.changed = Get<int32_t>(value + 1);
            more = stop;
        }
        if (!e.path.empty() && e.path.back() != '/') zip->entries_.push_back(std::move(e));
        next += all;
    }
    why->clear();
    return zip;
}

bool Zip::Extract(const Entry &e, const std::string &to, std::string *why) const {
    const auto read = [&](uint64_t at, void *into, size_t bytes) {
        return at <= size_ && bytes <= size_ - at && file_->ReadAt(int64_t(at), into, bytes) == int64_t(bytes);
    };
    uint8_t head[30];
    if (!read(e.at, head, 30) || Get<uint32_t>(head) != 0x04034B50) return *why = "the .zip is damaged", false;
    const uint64_t from = e.at + 30 + Get<uint16_t>(head + 26) + Get<uint16_t>(head + 28);
    if (from > size_ || e.stored > size_ - from) return *why = "the .zip is not complete", false;
    if ((e.method != 0 && e.method != 8) || (e.method == 0 && e.stored != e.bytes)) return *why = "it is packed in a way that can't be read", false;
    if (e.method == 8 && std::max(e.stored, e.bytes) > kMostDeflated) return *why = "it is too large to unpack", false;
    const auto file = host::File::Open(to, host::File::kCreate);
    if (!file || !file->SetSize(0)) return *why = "it can't be written", false;
    uint32_t crc = 0;
    const auto write = [&](uint64_t at, const uint8_t *data, size_t bytes) {
        crc = Crc(crc, data, bytes);
        return file->WriteAt(int64_t(at), data, bytes) == int64_t(bytes) || (*why = "there isn't enough free space", false);
    };
    if (e.method == 8) {
        std::vector<uint8_t> packed(size_t(e.stored), 0), data(size_t(e.bytes), 0);
        if (!read(from, packed.data(), packed.size()) || (e.bytes && !host::Inflate(packed.data(), packed.size(), data.data(), data.size())))
            return *why = "the .zip is damaged", false;
        if (!write(0, data.data(), data.size())) return false;
    } else {
        std::vector<uint8_t> data(size_t(std::min<uint64_t>(e.bytes, 4 << 20)), 0);
        for (uint64_t at = 0; at < e.bytes; at += data.size()) {
            const auto part = size_t(std::min<uint64_t>(data.size(), e.bytes - at));
            if (!read(from + at, data.data(), part)) return *why = "the .zip can't be read", false;
            if (!write(at, data.data(), part)) return false;
        }
    }
    if (crc != e.crc) return *why = "the .zip is damaged", false;
    return true;
}

bool WriteZip(const std::string &to, const std::vector<ZipFile> &files, std::string *why) {
    const auto put = [](std::vector<uint8_t> *text, uint64_t value, int bytes) {
        for (int i = 0; i < bytes; i++) text->push_back(uint8_t(value >> 8 * i));
    };
    const auto zip = host::File::Open(to, host::File::kCreate);
    if (!zip || !zip->SetSize(0)) return *why = "the .zip can't be written", false;
    uint64_t at = 0;
    const auto write = [&](const std::vector<uint8_t> &data) {
        if (zip->WriteAt(int64_t(at), data.data(), data.size()) != int64_t(data.size())) return *why = "there isn't enough free space", false;
        at += data.size();
        return true;
    };
    std::vector<uint8_t> directory;
    for (const ZipFile &f : files) {
        const auto file = host::File::Open(f.from, host::File::kReadOnly);
        const int64_t size = file ? file->Size() : -1;
        if (size < 0) return *why = f.path + " can't be read", false;
        if (files.size() >= 0xFFFF || at + uint64_t(size) + directory.size() + (4 << 20) >= kFull) return *why = "it would be too large", false;
        std::vector<uint8_t> data(size_t(size), 0), head;
        if (file->ReadAt(0, data.data(), data.size()) != size) return *why = f.path + " can't be read", false;
        const uint32_t crc = Crc(0, data.data(), data.size());
        const uint64_t start = at;
        const auto common = [&](std::vector<uint8_t> *text) {
            put(text, 20, 2), put(text, 0x800, 2), put(text, 0, 2);     // names in UTF-8, stored
            put(text, 0, 2), put(text, 0x21, 2);                        // 1980; the real time follows below
            put(text, crc, 4), put(text, uint64_t(size), 4), put(text, uint64_t(size), 4), put(text, f.path.size(), 2), put(text, 9, 2);
        };
        const auto time = [&](std::vector<uint8_t> *text) { put(text, kTime, 2), put(text, 5, 2), put(text, 1, 1), put(text, uint64_t(f.changed), 4); };
        put(&head, 0x04034B50, 4), common(&head);
        head.insert(head.end(), f.path.begin(), f.path.end()), time(&head);
        if (!write(head) || !write(data)) return false;
        put(&directory, 0x02014B50, 4), put(&directory, 20, 2), common(&directory);
        put(&directory, 0, 10), put(&directory, start, 4);
        directory.insert(directory.end(), f.path.begin(), f.path.end()), time(&directory);
    }
    const uint64_t place = at, bytes = directory.size();
    put(&directory, 0x06054B50, 4), put(&directory, 0, 4), put(&directory, files.size(), 2), put(&directory, files.size(), 2);
    put(&directory, bytes, 4), put(&directory, place, 4), put(&directory, 0, 2);
    return write(directory);
}

} // namespace content
