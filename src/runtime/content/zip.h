// A .zip, as DLC come in: what is in it, and taking a file out. Stored or deflated, also over 4 GB.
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

} // namespace content
