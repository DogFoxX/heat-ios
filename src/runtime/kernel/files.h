// The files the game sees: PS4 paths like /app0/Data/layout.toc, each served by a folder or a package.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace content {
class Package;
}

namespace kernel {

struct FileStatus {
    uint64_t bytes = 0;
    int64_t changed = 0; // seconds since 1970
    bool folder = false, writable = false;
};

enum OpenFlag : int32_t {
    kWriteOnly = 1, kReadWrite = 2, kAccessMask = 3, kAppend = 8, kCreate = 0x200, kTruncate = 0x400, kExclusive = 0x800, kDirectory = 0x20000,
};

class OpenFile {
  public:
    virtual ~OpenFile() = default;
    // Bytes done, or minus an error. Any thread.
    virtual int64_t Read(int64_t offset, void *to, size_t bytes) = 0;
    virtual int64_t Write(int64_t, const void *, size_t) { return -9; }
    virtual int32_t SetSize(int64_t) { return 22; }
    virtual void Sync() {}
    virtual bool stream() const { return false; } // has no position
    virtual FileStatus Status() const = 0;
};

// Where files come from. Paths have no slash in front; "" is the volume itself. Errors as numbers.
class Volume {
  public:
    virtual ~Volume() = default;
    virtual int32_t Status(const std::string &path, FileStatus *status) const = 0;
    virtual int32_t Open(const std::string &path, int32_t flags, std::unique_ptr<OpenFile> *file) = 0;
    virtual void List(const std::string &path, const std::function<void(const std::string &name, bool folder)> &each) const = 0;
    virtual int32_t MakeFolder(const std::string &) { return 30; }
    virtual int32_t Remove(const std::string &, bool /*folder*/) { return 30; }
    virtual int32_t Rename(const std::string &, const std::string &) { return 30; }
};

std::unique_ptr<Volume> FolderVolume(std::string folder, bool writable);
std::unique_ptr<Volume> PackageVolume(std::shared_ptr<const content::Package> package);

class Files {
  public:
    static Files &Get();

    // The volume shows at the place ("/app0"). One mounted there before stays and is asked for what
    // the new one does not have: an update over the game.
    void Mount(const std::string &place, std::unique_ptr<Volume> volume);
    void Unmount(const std::string &place); // all of it
    void Reset(); // nothing is mounted or open; what is being read in the background is waited for

    // A descriptor, or minus an error.
    int32_t Open(const char *path, int32_t flags);
    int32_t Close(int32_t file);
    std::shared_ptr<OpenFile> Of(int32_t file);
    std::string PathOf(int32_t file); // "" if it is closed

    int32_t Status(const char *path, FileStatus *status);
    int32_t MakeFolder(const char *path);
    int32_t Remove(const char *path, bool folder);
    int32_t Rename(const char *from, const char *to);
    int32_t SetSize(const char *path, int64_t bytes);

    int64_t Read(int32_t file, void *to, size_t bytes);
    int64_t Write(int32_t file, const void *from, size_t bytes);
    int64_t Seek(int32_t file, int64_t offset, int32_t from);
    // Entries in FreeBSD's form. Bytes, or minus an error.
    int32_t ListInto(int32_t file, uint8_t *to, size_t bytes, int64_t *position);

  private:
    struct Descriptor;
    struct State;
    Files();
    std::unique_ptr<State> state_;
};

// What the game reads in the background, for reports: counts, what is not done yet, and the last ones it asked for.
void TellReads(const std::function<void(const std::string &line)> &tell);
uint64_t LastRead(); // host::Now() when it last asked for one; 0: never

} // namespace kernel
