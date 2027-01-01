#include "files.h"

#include "../content/package.h"
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "errors.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>

namespace kernel {
namespace {

namespace fs = std::filesystem;

fs::path Path(const std::string &text) { return fs::path(reinterpret_cast<const char8_t *>(text.c_str())); }

int32_t ErrorOf(const std::error_code &code) {
    if (!code) return kOk;
    if (code == std::errc::no_such_file_or_directory) return kNoEntry;
    if (code == std::errc::file_exists) return kExists;
    if (code == std::errc::directory_not_empty) return kNotEmpty;
    if (code == std::errc::no_space_on_device) return kNoSpace;
    if (code == std::errc::not_a_directory) return kNotDirectory;
    return kIo;
}

// --- Folder of the system below -----------------------------------------------------------------

class HostFile : public OpenFile {
  public:
    HostFile(std::unique_ptr<host::File> file, FileStatus status) : file_(std::move(file)), status_(status) {}
    int64_t Read(int64_t offset, void *to, size_t bytes) override {
        const int64_t done = file_->ReadAt(offset, to, bytes);
        return done < 0 ? -kIo : done;
    }
    int64_t Write(int64_t offset, const void *from, size_t bytes) override {
        if (!status_.writable) return -kBadFile;
        const int64_t done = file_->WriteAt(offset, from, bytes);
        return done < 0 ? -(errno == ENOSPC ? kNoSpace : kIo) : done;
    }
    int32_t SetSize(int64_t bytes) override { return status_.writable && file_->SetSize(bytes) ? kOk : kInvalid; }
    void Sync() override {
        if (status_.writable) file_->Sync();
    }
    FileStatus Status() const override {
        FileStatus status = status_;
        status.bytes = uint64_t(std::max<int64_t>(file_->Size(), 0));
        return status;
    }

  private:
    std::unique_ptr<host::File> file_;
    FileStatus status_;
};

class FolderOnDisk : public Volume {
  public:
    FolderOnDisk(std::string folder, bool writable) : folder_(std::move(folder)), writable_(writable) {}

    int32_t Status(const std::string &path, FileStatus *status) const override {
        std::error_code error;
        const fs::file_status found = fs::status(At(path), error);
        if (!fs::exists(found)) return kNoEntry;
        status->folder = fs::is_directory(found);
        status->bytes = status->folder ? 0 : fs::file_size(At(path), error);
        const auto age = fs::file_time_type::clock::now() - fs::last_write_time(At(path), error);
        status->changed = time(nullptr) - std::chrono::duration_cast<std::chrono::seconds>(age).count();
        status->writable = writable_;
        return kOk;
    }
    int32_t Open(const std::string &path, int32_t flags, std::unique_ptr<OpenFile> *file) override {
        const bool writes = flags & kAccessMask;
        if (writes && !writable_) return kReadOnly;
        FileStatus status;
        const bool there = !Status(path, &status);
        if (!there && !(flags & kCreate && writable_)) return kNoEntry;
        if (there && flags & kCreate && flags & kExclusive) return kExists;
        auto opened = host::File::Open(folder_ + "/" + path, !there ? host::File::kCreate : writes ? host::File::kReadWrite : host::File::kReadOnly);
        if (!opened) return errno == ENOENT ? int32_t(kNoEntry) : int32_t(kAccess);
        if (flags & kTruncate && writes) opened->SetSize(0);
        status.writable = writes;
        *file = std::make_unique<HostFile>(std::move(opened), status);
        return kOk;
    }
    void List(const std::string &path, const std::function<void(const std::string &, bool)> &each) const override {
        std::error_code error;
        for (const auto &entry : fs::directory_iterator(At(path), error)) {
            const std::u8string name = entry.path().filename().u8string();
            each(std::string(name.begin(), name.end()), entry.is_directory(error));
        }
    }
    int32_t MakeFolder(const std::string &path) override {
        if (!writable_) return kReadOnly;
        std::error_code error;
        if (fs::exists(At(path), error)) return kExists;
        fs::create_directory(At(path), error);
        return ErrorOf(error);
    }
    int32_t Remove(const std::string &path, bool folder) override {
        if (!writable_) return kReadOnly;
        FileStatus status;
        if (const int32_t missing = Status(path, &status)) return missing;
        if (status.folder != folder) return folder ? kNotDirectory : kPerm;
        std::error_code error;
        fs::remove(At(path), error);
        return ErrorOf(error);
    }
    int32_t Rename(const std::string &from, const std::string &to) override {
        if (!writable_) return kReadOnly;
        std::error_code error;
        fs::rename(At(from), At(to), error);
        return ErrorOf(error);
    }

  private:
    fs::path At(const std::string &path) const { return Path(path.empty() ? folder_ : folder_ + "/" + path); }
    const std::string folder_;
    const bool writable_;
};

// --- Package ------------------------------------------------------------------------------------

using SharedPackage = std::shared_ptr<const content::Package>;

class PackageFile : public OpenFile {
  public:
    PackageFile(SharedPackage package, const content::Package::Entry *entry) : package_(std::move(package)), entry_(*entry) {}
    int64_t Read(int64_t offset, void *to, size_t bytes) override {
        const size_t wanted = uint64_t(offset) < entry_.bytes ? size_t(std::min<uint64_t>(bytes, entry_.bytes - uint64_t(offset))) : 0;
        if (package_->Read(entry_, uint64_t(offset), to, wanted) == wanted) return int64_t(wanted);
        HeatLog("files", "%s can't be read at %lld", package_->path().c_str(), (long long)offset);
        return -kIo;
    }
    FileStatus Status() const override { return {entry_.bytes}; }

  private:
    SharedPackage package_;
    const content::Package::Entry entry_;
};

class PackageFiles : public Volume {
  public:
    explicit PackageFiles(SharedPackage package) : package_(std::move(package)) {}

    int32_t Status(const std::string &path, FileStatus *status) const override {
        *status = {};
        if (path.empty()) return status->folder = true, kOk;
        const auto found = package_->files().find(path);
        if (found == package_->files().end()) return kNoEntry;
        status->folder = found->second.folder, status->bytes = found->second.bytes;
        return kOk;
    }
    int32_t Open(const std::string &path, int32_t flags, std::unique_ptr<OpenFile> *file) override {
        const auto found = package_->files().find(path);
        if (found == package_->files().end()) return flags & kCreate ? kReadOnly : kNoEntry;
        if (flags & kAccessMask) return kReadOnly;
        *file = std::make_unique<PackageFile>(package_, &found->second);
        return kOk;
    }
    void List(const std::string &path, const std::function<void(const std::string &, bool)> &each) const override {
        const std::string start = path.empty() ? "" : path + "/";
        for (auto e = package_->files().lower_bound(start); e != package_->files().end() && e->first.starts_with(start); ++e)
            if (e->first.find('/', start.size()) == std::string::npos) each(e->first.substr(start.size()), e->second.folder);
    }

  private:
    SharedPackage package_;
};

// --- Devices ------------------------------------------------------------------------------------

class Device : public OpenFile {
  public:
    explicit Device(char kind) : kind_(kind) {}
    int64_t Read(int64_t, void *to, size_t bytes) override {
        if (kind_ != 'r') return 0;
        host::RandomBytes(to, bytes);
        return int64_t(bytes);
    }
    int64_t Write(int64_t, const void *from, size_t bytes) override {
        if (kind_ == 'o' && HeatLogIsDebug()) {
            std::string text(static_cast<const char *>(from), std::min<size_t>(bytes, 1000));
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
            if (!text.empty() && Room()) HeatLogDebug("game", "%s", text.c_str());
        }
        return int64_t(bytes);
    }
    bool stream() const override { return true; }
    FileStatus Status() const override { return {}; }

  private:
    // The game can write a listing of all its graphics commands, millions of lines, when it thinks that the graphics
    // chip stopped, as after the app was in the background.
    bool Room() {
        constexpr uint32_t kMostLines = 500; // each second
        const std::lock_guard guard(lock_);
        const time_t now = time(nullptr);
        if (now != second_) {
            if (lines_ > kMostLines) HeatLogDebug("game", "%u more lines of the game left out", lines_ - kMostLines);
            second_ = now, lines_ = 0;
        }
        return ++lines_ <= kMostLines;
    }

    const char kind_; // r random, o output, n nothing
    std::mutex lock_;
    time_t second_ = 0;
    uint32_t lines_ = 0;
};

class OpenFolder : public OpenFile {
  public:
    int64_t Read(int64_t, void *, size_t) override { return -kIsDirectory; }
    FileStatus Status() const override { return {0, 0, true, false}; }
};

// "/app0//Data/./x/" as "/app0/Data/x".
std::string Clean(const char *path) {
    std::vector<std::string> parts;
    std::string part;
    for (const char *c = path;; c++) {
        if (*c && *c != '/' && *c != '\\') {
            part += *c;
            continue;
        }
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!part.empty() && part != ".") {
            parts.push_back(part);
        }
        part.clear();
        if (!*c) break;
    }
    std::string out;
    for (const std::string &p : parts) out += "/" + p;
    return out.empty() ? "/" : out;
}

} // namespace

std::unique_ptr<Volume> FolderVolume(std::string folder, bool writable) { return std::make_unique<FolderOnDisk>(std::move(folder), writable); }
std::unique_ptr<Volume> PackageVolume(std::shared_ptr<const content::Package> package) { return std::make_unique<PackageFiles>(std::move(package)); }

struct Files::Descriptor {
    std::shared_ptr<OpenFile> file;
    std::string path;
    bool append = false;
    std::mutex lock; // of the position
    int64_t position = 0;
    std::vector<std::pair<std::string, bool>> names; // of a folder
    bool listed = false;
};

struct Files::State {
    std::mutex lock;
    std::map<std::string, std::vector<std::shared_ptr<Volume>>, std::greater<>> mounts; // the longest place first; newest volume first
    std::map<int32_t, std::shared_ptr<Descriptor>> open;

    // The volumes for a path, and what is left of it for them.
    std::vector<std::shared_ptr<Volume>> Find(const std::string &path, std::string *rest) {
        std::lock_guard hold(lock);
        for (const auto &[place, volumes] : mounts)
            if (path == place || (path.starts_with(place) && path[place.size()] == '/')) {
                *rest = path.size() > place.size() ? path.substr(place.size() + 1) : "";
                return volumes;
            }
        return {};
    }
    std::shared_ptr<Descriptor> Of(int32_t file) {
        std::lock_guard hold(lock);
        const auto found = open.find(file);
        return found == open.end() ? nullptr : found->second;
    }
};

Files::Files() : state_(std::make_unique<State>()) {
    for (int32_t i = 0; i < 3; i++) {
        state_->open[i] = std::make_shared<Descriptor>();
        state_->open[i]->file = std::make_shared<Device>(i ? 'o' : 'n');
    }
}

Files &Files::Get() {
    static Files files;
    return files;
}

void Files::Mount(const std::string &place, std::unique_ptr<Volume> volume) {
    std::lock_guard hold(state_->lock);
    auto &volumes = state_->mounts[place];
    volumes.insert(volumes.begin(), std::move(volume));
}
void Files::Unmount(const std::string &place) {
    std::lock_guard hold(state_->lock);
    state_->mounts.erase(place);
}

int32_t Files::Open(const char *path, int32_t flags) {
    const std::string clean = Clean(path);
    auto opened = std::make_shared<Descriptor>();
    opened->path = clean, opened->append = flags & kAppend;
    std::string rest;
    int32_t error = kNoEntry;
    if (clean.starts_with("/dev/")) {
        const bool random = clean == "/dev/urandom" || clean == "/dev/random" || clean == "/dev/srandom";
        if (!random && clean != "/dev/null" && clean != "/dev/stdout" && clean != "/dev/stderr" && clean != "/dev/console") return -kNoEntry;
        opened->file = std::make_shared<Device>(random ? 'r' : clean == "/dev/null" ? 'n' : 'o');
        error = kOk;
    } else {
        const auto volumes = state_->Find(clean, &rest);
        for (const auto &volume : volumes) { // where it is
            FileStatus status;
            if (volume->Status(rest, &status)) continue;
            if (status.folder) {
                if (flags & kAccessMask) return -kIsDirectory;
                opened->file = std::make_shared<OpenFolder>();
                error = kOk;
                break;
            }
            if (flags & kDirectory) return -kNotDirectory;
            std::unique_ptr<OpenFile> file;
            error = volume->Open(rest, flags, &file);
            opened->file = std::move(file);
            break;
        }
        if (!opened->file && error == kNoEntry && flags & kCreate && !volumes.empty()) {
            std::unique_ptr<OpenFile> file;
            error = volumes.front()->Open(rest, flags, &file);
            opened->file = std::move(file);
        }
    }
    if (error) {
        HeatLogDebug("files", "\"%s\" does not open: error %d", clean.c_str(), error);
        return -error;
    }
    std::lock_guard hold(state_->lock);
    int32_t number = 3;
    while (state_->open.contains(number)) number++;
    state_->open[number] = std::move(opened);
    HeatLogDebug("files", "%d is \"%s\"", number, clean.c_str());
    return number;
}

int32_t Files::Close(int32_t file) {
    std::shared_ptr<Descriptor> gone; // closed after the lock
    std::lock_guard hold(state_->lock);
    const auto found = state_->open.find(file);
    if (found == state_->open.end()) return kBadFile;
    gone = std::move(found->second);
    state_->open.erase(found);
    return kOk;
}

std::shared_ptr<OpenFile> Files::Of(int32_t file) {
    const auto descriptor = state_->Of(file);
    return descriptor ? descriptor->file : nullptr;
}

std::string Files::PathOf(int32_t file) {
    const auto descriptor = state_->Of(file);
    return descriptor ? descriptor->path : "";
}

int32_t Files::Status(const char *path, FileStatus *status) {
    std::string rest;
    const std::string clean = Clean(path);
    const auto volumes = state_->Find(clean, &rest);
    for (const auto &volume : volumes)
        if (!volume->Status(rest, status)) return kOk;
    return kNoEntry;
}

int32_t Files::MakeFolder(const char *path) {
    std::string rest;
    FileStatus status;
    if (!Status(path, &status)) return kExists;
    const auto volumes = state_->Find(Clean(path), &rest);
    return volumes.empty() ? kNoEntry : volumes.front()->MakeFolder(rest);
}
int32_t Files::Remove(const char *path, bool folder) {
    std::string rest;
    const auto volumes = state_->Find(Clean(path), &rest);
    return volumes.empty() ? kNoEntry : volumes.front()->Remove(rest, folder);
}
int32_t Files::Rename(const char *from, const char *to) {
    std::string rest, target;
    const auto volumes = state_->Find(Clean(from), &rest), targets = state_->Find(Clean(to), &target);
    if (volumes.empty() || targets.empty()) return kNoEntry;
    return volumes.front() == targets.front() ? volumes.front()->Rename(rest, target) : 18;
}
int32_t Files::SetSize(const char *path, int64_t bytes) {
    const int32_t file = Open(path, kReadWrite);
    if (file < 0) return -file;
    const int32_t error = Of(file)->SetSize(bytes);
    Close(file);
    return error;
}

int64_t Files::Read(int32_t file, void *to, size_t bytes) {
    const auto descriptor = state_->Of(file);
    if (!descriptor) return -kBadFile;
    std::lock_guard hold(descriptor->lock);
    const int64_t done = descriptor->file->Read(descriptor->position, to, bytes);
    if (done > 0) descriptor->position += done;
    return done;
}
int64_t Files::Write(int32_t file, const void *from, size_t bytes) {
    const auto descriptor = state_->Of(file);
    if (!descriptor) return -kBadFile;
    std::lock_guard hold(descriptor->lock);
    if (descriptor->append) descriptor->position = int64_t(descriptor->file->Status().bytes);
    const int64_t done = descriptor->file->Write(descriptor->position, from, bytes);
    if (done > 0) descriptor->position += done;
    return done;
}
int64_t Files::Seek(int32_t file, int64_t offset, int32_t from) {
    const auto descriptor = state_->Of(file);
    if (!descriptor) return -kBadFile;
    if (descriptor->file->stream()) return -kSeek;
    std::lock_guard hold(descriptor->lock);
    const int64_t base = from == 0 ? 0 : from == 1 ? descriptor->position : from == 2 ? int64_t(descriptor->file->Status().bytes) : -1;
    if (base < 0 || base + offset < 0) return -kInvalid;
    return descriptor->position = base + offset;
}

int32_t Files::ListInto(int32_t file, uint8_t *to, size_t bytes, int64_t *position) {
    const auto descriptor = state_->Of(file);
    if (!descriptor) return -kBadFile;
    if (!descriptor->file->Status().folder) return -kInvalid;
    std::lock_guard hold(descriptor->lock);
    if (!descriptor->listed) {
        descriptor->listed = true;
        descriptor->names = {{".", true}, {"..", true}};
        std::set<std::string> seen;
        std::string rest;
        for (const auto &volume : state_->Find(descriptor->path, &rest))
            volume->List(rest, [&](const std::string &name, bool folder) {
                if (seen.insert(name).second) descriptor->names.emplace_back(name, folder);
            });
    }
    if (position) *position = descriptor->position;
    size_t done = 0;
    for (; size_t(descriptor->position) < descriptor->names.size(); descriptor->position++) {
        const auto &[name, folder] = descriptor->names[size_t(descriptor->position)];
        const size_t length = (8 + name.size() + 1 + 3) & ~size_t(3);
        if (done + length > bytes) break;
        memset(to + done, 0, length);
        const uint32_t number = uint32_t(std::hash<std::string>{}(descriptor->path + "/" + name)) | 1;
        const auto size = uint16_t(length);
        memcpy(to + done, &number, 4);
        memcpy(to + done + 4, &size, 2);
        to[done + 6] = folder ? 4 : 8;
        to[done + 7] = uint8_t(name.size());
        memcpy(to + done + 8, name.data(), name.size());
        done += length;
    }
    if (!done && size_t(descriptor->position) < descriptor->names.size()) return -kInvalid;
    return int32_t(done);
}

} // namespace kernel

// --- What the game calls ------------------------------------------------------------------------

using namespace kernel;

namespace {

struct Stat {
    uint32_t device, inode;
    uint16_t mode, links;
    uint32_t user, group, special;
    int64_t accessed[2], modified[2], changed[2];
    int64_t bytes, blocks;
    uint32_t block, flags, generation;
    int32_t spare;
    int64_t born[2];
};
static_assert(sizeof(Stat) == 120);

void Fill(const FileStatus &from, Stat *to) {
    *to = {};
    to->mode = uint16_t((from.folder ? 0x4000 : 0x8000) | (from.writable ? 0777 : 0555));
    to->links = 1;
    to->accessed[0] = to->modified[0] = to->changed[0] = to->born[0] = from.changed;
    to->bytes = int64_t(from.bytes);
    to->blocks = int64_t((from.bytes + 511) / 512);
    to->block = 0x10000;
}

int64_t SceResult(int64_t result) { return result < 0 ? Sce(int32_t(-result)) : result; }
int64_t PosixResult(int64_t result) { return result < 0 ? Posix(int32_t(-result)) : result; }

int32_t StatusOf(const char *path, Stat *out) {
    FileStatus status;
    if (!path || !out) return kFault;
    if (const int32_t error = Files::Get().Status(path, &status)) return error;
    Fill(status, out);
    return kOk;
}

int64_t ReadAt(int32_t file, void *to, uint64_t bytes, int64_t offset) {
    const auto opened = Files::Get().Of(file);
    return !opened ? -kBadFile : offset < 0 ? -kInvalid : opened->Read(offset, to, bytes);
}

} // namespace

// The POSIX functions report through errno, the others by their result.
#define FILE_CALL(sce, posix, parameters, result)                                                                      \
    PS4(int64_t, sce, FILE_PARAMETERS parameters) { return SceResult(result); }                                        \
    PS4(int64_t, posix, FILE_PARAMETERS parameters) { return PosixResult(result); }
#define FILE_PARAMETERS(...) __VA_ARGS__
FILE_CALL(sceKernelOpen, open, (const char *path, int32_t flags, int32_t), path ? Files::Get().Open(path, flags) : -kFault)
FILE_CALL(sceKernelClose, close, (int32_t file), -Files::Get().Close(file))
FILE_CALL(sceKernelRead, read, (int32_t file, void *to, uint64_t bytes), Files::Get().Read(file, to, bytes))
FILE_CALL(sceKernelWrite, write, (int32_t file, const void *from, uint64_t bytes), Files::Get().Write(file, from, bytes))
FILE_CALL(sceKernelLseek, lseek, (int32_t file, int64_t offset, int32_t from), Files::Get().Seek(file, offset, from))
FILE_CALL(sceKernelStat, stat, (const char *path, Stat *out), -StatusOf(path, out))
FILE_CALL(sceKernelRmdir, rmdir, (const char *path), path ? -Files::Get().Remove(path, true) : -kFault)
#undef FILE_CALL
#undef FILE_PARAMETERS

PS4(int64_t, sceKernelPread, int32_t file, void *to, uint64_t bytes, int64_t offset) { return SceResult(ReadAt(file, to, bytes, offset)); }
PS4(int64_t, sceKernelPwrite, int32_t file, const void *from, uint64_t bytes, int64_t offset) {
    const auto opened = Files::Get().Of(file);
    return SceResult(!opened ? -kBadFile : offset < 0 ? -kInvalid : opened->Write(offset, from, bytes));
}
PS4(int32_t, sceKernelFstat, int32_t file, Stat *out) {
    const auto opened = Files::Get().Of(file);
    if (!opened || !out) return Sce(opened ? kFault : kBadFile);
    Fill(opened->Status(), out);
    return 0;
}
PS4(int32_t, sceKernelFsync, int32_t file) {
    const auto opened = Files::Get().Of(file);
    if (!opened) return Sce(kBadFile);
    opened->Sync();
    return 0;
}
static int32_t SetSizeOf(int32_t file, int64_t bytes) {
    const auto opened = Files::Get().Of(file);
    return opened ? opened->SetSize(bytes) : kBadFile;
}
PS4(int32_t, sceKernelFtruncate, int32_t file, int64_t bytes) { return Sce(SetSizeOf(file, bytes)); }
PS4(int32_t, ftruncate, int32_t file, int64_t bytes) { return Posix(SetSizeOf(file, bytes)); }
PS4(int32_t, truncate, const char *path, int64_t bytes) { return Posix(path ? Files::Get().SetSize(path, bytes) : kFault); }
PS4(int64_t, sceKernelGetdirentries, int32_t file, uint8_t *to, uint64_t bytes, int64_t *position) {
    return SceResult(Files::Get().ListInto(file, to, bytes, position));
}
PS4(int64_t, getdents, int32_t file, uint8_t *to, uint64_t bytes) { return PosixResult(Files::Get().ListInto(file, to, bytes, nullptr)); }
PS4(int32_t, mkdir, const char *path, int32_t) { return Posix(path ? Files::Get().MakeFolder(path) : kFault); }
PS4(int32_t, unlink, const char *path) { return Posix(path ? Files::Get().Remove(path, false) : kFault); }
PS4(int32_t, rename, const char *from, const char *to) { return Posix(from && to ? Files::Get().Rename(from, to) : kFault); }
PS4(int32_t, utimes, const char *path, const void *) {
    FileStatus status;
    return Posix(path ? Files::Get().Status(path, &status) : kFault);
}
PS4(int32_t, fcntl, int32_t file, int32_t command, int64_t) {
    if (!Files::Get().Of(file)) return Posix(kBadFile);
    return command == 3 ? 2 : 0; // F_GETFL: read and write
}

// --- Reading in the background

namespace {

struct ReadRequest {
    int64_t offset, bytes;
    uint64_t to, result;
    int32_t file, reserved;
};
static_assert(sizeof(ReadRequest) == 40);
struct ReadResult {
    int64_t value;
    uint32_t state, reserved;
};
enum RequestState : int32_t { kSubmitted = 1, kRunning, kDone, kAborted };

class BackgroundReads {
  public:
    static BackgroundReads &Get() {
        static auto *reads = new BackgroundReads;
        return *reads;
    }
    int32_t Submit(const ReadRequest *requests, int32_t count) {
        std::lock_guard hold(lock_);
        if (!threads_) {
            threads_ = 4;
            for (int i = 0; i < 4; i++) host::StartThread("Reading files", 512 << 10, 600, [](void *self) { static_cast<BackgroundReads *>(self)->Run(); }, this);
        }
        const int32_t id = next_ = next_ % 0x7FFFFFF + 1;
        states_[id] = {kSubmitted, count};
        for (int32_t i = 0; i < count; i++) {
            if (auto *result = guest::At<ReadResult>(requests[i].result)) result->state = kSubmitted;
            waiting_.emplace_back(id, requests[i]);
            latest_[asked_++ % kLatest] = {id, requests[i], host::Now()};
        }
        if (!count) states_[id].state = kDone;
        wake_.notify_all();
        return id;
    }
    int32_t State(int32_t id) {
        std::lock_guard hold(lock_);
        const auto found = states_.find(id);
        return found == states_.end() ? 0 : found->second.state;
    }
    bool Forget(int32_t id) {
        std::lock_guard hold(lock_);
        return states_.erase(id);
    }
    void Reset() {
        std::unique_lock hold(lock_);
        waiting_.clear();
        wake_.wait(hold, [&] { return !busy_; });
        states_.clear();
        next_ = 0;
        asked_ = finished_ = incomplete_ = 0;
    }

    void Tell(const std::function<void(const std::string &)> &tell) {
        std::vector<std::string> lines;
        {
            std::lock_guard hold(lock_);
            size_t kept = 0;
            for (const auto &[id, state] : states_) kept += state.state == kDone;
            char text[200];
            snprintf(text, sizeof text, "files: %llu reads asked for, %llu done, %llu of them not whole; %zu run, %zu wait; %zu done that the game did not take yet",
                     (unsigned long long)asked_, (unsigned long long)finished_, (unsigned long long)incomplete_, running_.size(), waiting_.size(), kept);
            lines.push_back(text);
            for (const Asked &each : running_) lines.push_back("  runs: " + Text(each));
            for (size_t i = 0; i < std::min<size_t>(waiting_.size(), 8); i++) lines.push_back("  waits: " + Text({waiting_[i].first, waiting_[i].second, 0}));
            for (uint64_t i = asked_ - std::min(asked_, kLatest); i < asked_; i++) lines.push_back("  asked for: " + Text(latest_[i % kLatest]));
        }
        for (const std::string &line : lines) tell(line);
    }
    uint64_t Last() {
        std::lock_guard hold(lock_);
        return asked_ ? latest_[(asked_ - 1) % kLatest].at : 0;
    }

  private:
    struct Asked {
        int32_t id = 0;
        ReadRequest request{};
        uint64_t at = 0;
    };
    static std::string Text(const Asked &asked) {
        char text[120];
        snprintf(text, sizeof text, "%d, %lld bytes at %lld", asked.id, (long long)asked.request.bytes, (long long)asked.request.offset);
        std::string line = text;
        if (asked.at) snprintf(text, sizeof text, ", %.3f s ago", double(host::Now() - asked.at) / 1e9), line += text;
        const std::string path = Files::Get().PathOf(asked.request.file);
        return line + " of " + (path.empty() ? "a closed file " + std::to_string(asked.request.file) : path);
    }
    // The game often asks for more than the rest of a file.
    static bool AtEnd(const ReadRequest &request, int64_t done) {
        const auto file = Files::Get().Of(request.file);
        return file && done >= 0 && uint64_t(request.offset + done) >= file->Status().bytes;
    }
    static void Incomplete(const ReadRequest &request, int64_t done) {
        static std::atomic<int> lines{0};
        if (lines++ < 30)
            HeatLog("files", "a read of %lld bytes at %lld of \"%s\" gives %lld", (long long)request.bytes, (long long)request.offset,
                    Files::Get().PathOf(request.file).c_str(), (long long)done);
    }

    static constexpr uint64_t kLatest = 24;
    struct State_ {
        int32_t state, left;
    };
    void Run() {
        std::unique_lock hold(lock_);
        for (;;) {
            wake_.wait(hold, [&] { return !waiting_.empty(); });
            const auto [id, request] = waiting_.front();
            waiting_.pop_front();
            if (const auto found = states_.find(id); found != states_.end()) found->second.state = kRunning;
            busy_++;
            running_.push_back({id, request, host::Now()});
            hold.unlock();
            int64_t done = ReadAt(request.file, guest::At(request.to), uint64_t(request.bytes), request.offset);
            if (auto *result = guest::At<ReadResult>(request.result)) {
                result->value = SceResult(done);
                std::atomic_ref(result->state).store(kDone, std::memory_order_release);
            }
            const bool whole = done == request.bytes || AtEnd(request, done);
            if (!whole) Incomplete(request, done);
            hold.lock();
            finished_++, incomplete_ += !whole;
            running_.erase(std::find_if(running_.begin(), running_.end(), [&, one = id](const Asked &each) { return each.id == one && each.request.to == request.to; }));
            const auto found = states_.find(id);
            if (found != states_.end() && !--found->second.left) found->second.state = kDone;
            if (!--busy_) wake_.notify_all();
        }
    }

    std::mutex lock_;
    std::condition_variable wake_;
    std::deque<std::pair<int32_t, ReadRequest>> waiting_;
    std::map<int32_t, State_> states_;
    int32_t next_ = 0, threads_ = 0, busy_ = 0;
    // For reports.
    std::vector<Asked> running_;
    Asked latest_[kLatest]; // by number, in turn
    uint64_t asked_ = 0, finished_ = 0, incomplete_ = 0;
};

} // namespace

void kernel::TellReads(const std::function<void(const std::string &line)> &tell) { BackgroundReads::Get().Tell(tell); }
uint64_t kernel::LastRead() { return BackgroundReads::Get().Last(); }

void Files::Reset() {
    BackgroundReads::Get().Reset();
    std::lock_guard hold(state_->lock);
    state_->open.clear(), state_->mounts.clear();
}
static const core::Reset reset([] { Files::Get().Reset(); });

PS4(int32_t, sceKernelAioSubmitReadCommands, const ReadRequest *requests, int32_t count, int32_t, int32_t *id) {
    if (!requests || !id) return Sce(kFault);
    if (count < 1) return Sce(kInvalid);
    *id = BackgroundReads::Get().Submit(requests, count);
    return 0;
}
PS4(int32_t, sceKernelAioPollRequest, int32_t id, int32_t *state) {
    if (!state) return Sce(kFault);
    const int32_t now = BackgroundReads::Get().State(id);
    if (!now) return Sce(kNoProcess);
    *state = now;
    return 0;
}
PS4(int32_t, sceKernelAioDeleteRequest, int32_t id, int32_t *result) {
    if (!result) return Sce(kFault);
    const int32_t now = BackgroundReads::Get().State(id);
    if (now == kSubmitted || now == kRunning) return Sce(kBusy);
    *result = 0;
    return BackgroundReads::Get().Forget(id) ? 0 : Sce(kNoProcess);
}
