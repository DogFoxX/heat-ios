#include "pipeline_list.h"

#include <cstring>
#include <filesystem>

#ifdef __APPLE__
#include <compression.h>
#endif

namespace gpu {
namespace {

constexpr char kMagic[8] = {'H', 'E', 'A', 'T', 'P', 'I', 'P', 'E'};
constexpr uint32_t kVersion = 1; // also when PipelineKey or the options programs are compiled with change
constexpr uint32_t kMostBytes = 16 << 20; // of a record
enum Kind : uint32_t { kProgram = 1, kDraw, kDispatch };
enum Packing : uint32_t { kPlain, kDeflate };

struct Head {
    char magic[8];
    uint32_t version, translator;
};
struct Record {
    uint32_t kind, packing, stored, bytes;
    uint64_t hash; // of what is in it
};
static_assert(sizeof(Record) == 24);

bool Unpack(const Record &record, std::string *data) {
    if (record.packing == kPlain) return record.stored == record.bytes;
#ifdef __APPLE__
    std::string out(record.bytes, '\0');
    if (record.packing != kDeflate || compression_decode_buffer(reinterpret_cast<uint8_t *>(out.data()), out.size(),
                                                                reinterpret_cast<const uint8_t *>(data->data()), data->size(),
                                                                nullptr, COMPRESSION_ZLIB) != out.size())
        return false;
    data->swap(out);
    return true;
#else
    return false; // only the phone packs
#endif
}

} // namespace

uint64_t ListHash(const void *data, size_t bytes) {
    const auto *from = static_cast<const uint8_t *>(data);
    uint64_t hash = 0x9E3779B97F4A7C15 ^ bytes;
    for (size_t i = 0; i < bytes; i += 8) {
        uint64_t word = 0;
        memcpy(&word, from + i, bytes - i < 8 ? bytes - i : 8);
        hash = (hash ^ word) * 0xD6E8FEB86659FD93;
        hash ^= hash >> 32;
    }
    return hash ? hash : 1; // 0 is none
}

bool PipelineList::Read(const std::string &path, uint32_t translator, uint64_t *good) {
    if (good) *good = 0;
    FILE *file = fopen(path.c_str(), "rb");
    if (!file) return false;
    Head head;
    const bool ours = fread(&head, sizeof head, 1, file) == 1 && !memcmp(head.magic, kMagic, sizeof kMagic) &&
                      head.version == kVersion && head.translator == translator;
    uint64_t at = sizeof head;
    Record record;
    std::string data;
    while (ours && fread(&record, sizeof record, 1, file) == 1 && record.stored <= kMostBytes && record.bytes <= kMostBytes) {
        data.resize(record.stored);
        if (fread(data.data(), 1, data.size(), file) != data.size()) break;
        at += sizeof record + data.size();
        if (!Unpack(record, &data) || ListHash(data.data(), data.size()) != record.hash) continue;
        if (record.kind == kProgram) {
            programs.try_emplace(record.hash, std::move(data));
        } else if (record.kind == kDraw && data.size() > 16) {
            Draw draw;
            memcpy(&draw.vertex, data.data(), 8);
            memcpy(&draw.pixel, data.data() + 8, 8);
            draw.state = data.substr(16);
            draws.try_emplace(record.hash, std::move(draw));
        } else if (record.kind == kDispatch && data.size() == 12) {
            Dispatch dispatch;
            memcpy(&dispatch.program, data.data(), 8);
            memcpy(&dispatch.threads, data.data() + 8, 4);
            dispatches.try_emplace(record.hash, dispatch);
        }
    }
    fclose(file);
    if (good && ours) *good = at;
    return ours;
}

bool PipelineListWriter::Open(const std::string &path, uint32_t translator, const PipelineList &known) {
    Close();
    const std::lock_guard guard(lock_);
    PipelineList there;
    uint64_t good = 0;
    std::error_code error;
    if (there.Read(path, translator, &good)) {
        std::filesystem::resize_file(path, good, error); // what was cut off goes
        if (!error) file_ = fopen(path.c_str(), "ab");
    } else {
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
        file_ = fopen(path.c_str(), "wb");
        Head head = {{}, kVersion, translator};
        memcpy(head.magic, kMagic, sizeof kMagic);
        if (file_ && fwrite(&head, sizeof head, 1, file_) != 1) fclose(file_), file_ = nullptr;
    }
    known_.clear(), added_ = 0;
    for (const PipelineList *list : {static_cast<const PipelineList *>(&there), &known}) {
        for (const auto &[hash, text] : list->programs) known_.insert(hash);
        for (const auto &[hash, draw] : list->draws) known_.insert(hash);
        for (const auto &[hash, dispatch] : list->dispatches) known_.insert(hash);
    }
    if (file_) fflush(file_);
    return file_;
}

void PipelineListWriter::Close() {
    const std::lock_guard guard(lock_);
    if (file_) fclose(file_);
    file_ = nullptr;
}

void PipelineListWriter::Add(uint32_t kind, uint64_t hash, const std::string &data, bool pack) {
    {
        const std::lock_guard guard(lock_);
        if (!file_ || !known_.insert(hash).second) return;
    }
    Record record = {kind, kPlain, uint32_t(data.size()), uint32_t(data.size()), hash};
    std::string out;
#ifdef __APPLE__
    if (pack) {
        out.resize(data.size());
        const size_t packed = compression_encode_buffer(reinterpret_cast<uint8_t *>(out.data()), out.size(),
                                                        reinterpret_cast<const uint8_t *>(data.data()), data.size(), nullptr, COMPRESSION_ZLIB);
        if (packed) record.packing = kDeflate, record.stored = uint32_t(packed);
    }
#else
    (void)pack;
#endif
    out = std::string(reinterpret_cast<const char *>(&record), sizeof record).append(record.packing ? out : data, 0, record.stored);
    const std::lock_guard guard(lock_);
    if (!file_) return;
    // At once: iOS may close the app at any time.
    if (fwrite(out.data(), 1, out.size(), file_) != out.size() || fflush(file_)) {
        fclose(file_), file_ = nullptr; // the phone is full
        return;
    }
    added_ += kind != kProgram;
}

void PipelineListWriter::Program(uint64_t hash, const std::string &text) { Add(kProgram, hash, text, true); }

void PipelineListWriter::Draw(const PipelineList::Draw &draw) {
    std::string data(16, '\0');
    memcpy(data.data(), &draw.vertex, 8);
    memcpy(data.data() + 8, &draw.pixel, 8);
    data += draw.state;
    Add(kDraw, ListHash(data.data(), data.size()), data, false);
}

void PipelineListWriter::Dispatch(const PipelineList::Dispatch &dispatch) {
    std::string data(12, '\0');
    memcpy(data.data(), &dispatch.program, 8);
    memcpy(data.data() + 8, &dispatch.threads, 4);
    Add(kDispatch, ListHash(data.data(), data.size()), data, false);
}

} // namespace gpu
