#include "career.h"

#include "../content/crypto.h"
#include "../host/host.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <optional>

namespace console {
namespace {

// The game's own (docs/SAVES.md): text, seed of the file, number, then these.
constexpr char kText[] = "195133";
constexpr uint64_t kNumber = 0xA4622324A1FF3F1E;
constexpr uint8_t kConstant[64] = {0x19, 0x3A, 0xF3, 0x0D, 0xD1, 0x6B, 0x76, 0x8A, 0xC2, 0x64, 0xDB, 0x0C, 0x0C, 0xE9, 0xBD, 0x6F,
                                   0x97, 0x68, 0x66, 0x57, 0x4E, 0x3A, 0x86, 0xC5, 0x45, 0x8B, 0x66, 0x6E, 0xC1, 0x7D, 0x90, 0xF1,
                                   0x38, 0x73, 0x0B, 0x04, 0xE3, 0x0A, 0xA2, 0xE1, 0x30, 0x44, 0x50, 0x41, 0x20, 0xFB, 0xBA, 0xE9,
                                   0xA1, 0x09, 0x5B, 0xB9, 0xF1, 0x8A, 0xE3, 0x1A, 0x70, 0x51, 0x95, 0xD2, 0x6E, 0xBE, 0x8A, 0x11};
constexpr size_t kHead = 0x20, kMostBytes = 8 << 20;

// Reads on from a place; past the end everything is 0 and `bad` is set.
struct Reader {
    const uint8_t *at, *end;
    bool bad = false;

    template <class T> T Get() {
        T value{};
        if (size_t(end - at) < sizeof value) return bad = true, at = end, value;
        memcpy(&value, at, sizeof value);
        at += sizeof value;
        return value;
    }
    Reader Take(uint64_t bytes) {
        if (bytes > uint64_t(end - at)) bad = true, bytes = uint64_t(end - at);
        const Reader part{at, at + bytes};
        at += bytes;
        return part;
    }
    std::string Text(uint64_t bytes) {
        const Reader part = Take(bytes);
        return {reinterpret_cast<const char *>(part.at), size_t(part.end - part.at)};
    }
};

struct Found {
    std::optional<int64_t> balance;
    std::optional<uint32_t> level;
    uint32_t points = 0;
};

// Named values.
void ReadValues(Reader r, Found *found) {
    r.Get<uint16_t>();
    for (int n = r.Get<uint16_t>(); n > 0 && !r.bad; n--) {
        const std::string name = r.Text(r.Get<uint16_t>());
        const uint16_t type = r.Get<uint16_t>();
        const int64_t value = r.Get<int64_t>();
        // The game's bank keeps its balance there and starts with it. "Amount" is something else, mostly more.
        if (!r.bad && name == "BalanceBANK" && type == 0x11) found->balance = value;
    }
}

bool ReadSections(const std::vector<uint8_t> &content, Found *found) {
    Reader r{content.data(), content.data() + content.size()};
    if (r.Text(4) != "1BTS") return false;
    for (int n = r.Get<uint16_t>(); n > 0 && !r.bad; n--) {
        const uint16_t kind = r.Get<uint16_t>();
        const uint64_t key = r.Get<uint64_t>();
        r.Get<uint16_t>();
        uint32_t size = r.Get<uint16_t>();
        if (size & 0x8000) size = (size & 0x7FFF) << 16 | r.Get<uint16_t>();
        Reader part = r.Take(size);
        if (r.bad) break;
        if (kind == 1 && key == 0) ReadValues(part, found);
        if (kind == 2 && key == 0) {
            const uint32_t points = part.Get<uint32_t>(), level = part.Get<uint32_t>();
            if (!part.bad) found->points = points, found->level = level;
        }
    }
    return !r.bad;
}

} // namespace

std::vector<uint8_t> DecryptCareer(const std::vector<uint8_t> &file) {
    if (file.size() < kHead || memcmp(file.data(), "NFSS", 4) || file[4] != 4) return {}; // the format of update 1.07
    uint32_t size;
    memcpy(&size, &file[0x1C], 4);
    if (!size || size > file.size() - kHead) return {};
    std::vector<uint8_t> key(kText, kText + 6), content(file.begin() + kHead, file.begin() + kHead + size);
    key.insert(key.end(), file.begin() + 8, file.begin() + 12);
    for (int i = 0; i < 8; i++) key.push_back(uint8_t(kNumber >> 8 * i));
    key.insert(key.end(), kConstant, kConstant + 64);
    content::Rc4(content::Sha512(key.data(), key.size()).data(), 64, 512, content.data(), content.size());
    if (memcmp(content::Md5(content.data(), content.size()).data(), &file[0xC], 16)) return {};
    return content;
}

Career ReadCareer(const std::string &saves) {
    namespace fs = std::filesystem;
    Career career;
    const std::string path = saves + "/sce_sdmemory/memory.dat";
    const auto in = host::File::Open(path, host::File::kReadOnly);
    std::vector<uint8_t> file(kHead, 0);
    if (!in || in->ReadAt(0, file.data(), kHead) != int64_t(kHead) || memcmp(file.data(), "NFSS", 4)) return career;
    uint32_t size; // of the content; the file is larger, filled up with zeros
    memcpy(&size, &file[0x1C], 4);
    file.resize(kHead + std::min<size_t>(size, kMostBytes));
    file.resize(size_t(std::max<int64_t>(0, in->ReadAt(0, file.data(), file.size()))));
    career.saved = true;
    std::error_code error;
    const auto changed = fs::last_write_time(fs::path(reinterpret_cast<const char8_t *>(path.c_str())), error);
    using std::chrono::seconds;
    if (!error)
        career.changed = std::chrono::duration_cast<seconds>(std::chrono::system_clock::now().time_since_epoch()).count() -
                         std::chrono::duration_cast<seconds>(fs::file_time_type::clock::now() - changed).count();
    Found found;
    if (!ReadSections(DecryptCareer(file), &found)) return career;
    career.known = true;
    career.stored = "balance " + (found.balance ? std::to_string(*found.balance) : "none") + ", level " +
                    (found.level ? std::to_string(*found.level) + " and " + std::to_string(found.points) + " points" : "none");
    career.cash = std::max<int64_t>(0, found.balance.value_or(0)); // none before the first money
    career.level = int(std::min(found.level.value_or(0), 49u)) + 1; // the game has 50
    return career;
}

} // namespace console
