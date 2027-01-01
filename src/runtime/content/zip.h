// A .zip, as DLC and profiles come in: what is in it, and taking a file out. Stored or deflated, also over
// 4 GB. And making one, for profiles.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace host {
class File;
}

namespace content {

class Zip {
  public:
    struct Entry {
        std::string path; // with slashes; no folders among them
        uint16_t method = 0;
        uint32_t crc = 0;
        uint64_t stored = 0, bytes = 0, at = 0;
        int64_t changed = 0; // seconds since 1970, if it says so
        std::string name() const { return path.substr(path.rfind('/') + 1); }
    };

    static std::unique_ptr<Zip> Open(const std::string &path, std::string *why); // null and why if it is none
    ~Zip();
    const std::vector<Entry> &entries() const { return entries_; }
    // Writes it to a file. False and why; the file may be there in part then.
    bool Extract(const Entry &entry, const std::string &to, std::string *why) const;

  private:
    Zip() = default;
    std::unique_ptr<host::File> file_;
    uint64_t size_ = 0;
    std::vector<Entry> entries_;
};

struct ZipFile {
    std::string path, from; // in the .zip, and the file it is
    int64_t changed = 0;    // seconds since 1970
};
// Stored, not packed, and less than 4 GB in all. False and why: the file may be there in part then.
bool WriteZip(const std::string &to, const std::vector<ZipFile> &files, std::string *why);

} // namespace content
