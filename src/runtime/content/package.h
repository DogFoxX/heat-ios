// A PS4 package (.pkg), read in place: nothing is unpacked to the disk. docs/PKG.md has the format.
#pragma once
#include "crypto.h"

#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace host {
class File;
}

namespace content {

// The values of a param.sfo.
struct Parameters {
    std::map<std::string, std::string> texts;
    std::map<std::string, uint32_t> numbers;

    static Parameters Read(const uint8_t *data, size_t bytes);
    std::string Text(const char *key) const { return texts.contains(key) ? texts.at(key) : ""; }
};

class Package {
  public:
    enum ItemId : uint32_t { kParameters = 0x1000, kChunks = 0x1001, kIcon = 0x1200 };
    // Readable in every package, whoever made it. Empty: not there.
    std::vector<uint8_t> Item(uint32_t id) const;

    struct Entry {
        uint64_t offset = 0, bytes = 0; // in the image
        bool folder = false;
    };

    // Reads the head only. Null and why if it is none.
    static std::unique_ptr<Package> Open(const std::string &path, std::string *why);
    ~Package();

    const std::string &path() const { return path_; }
    const std::string &content_id() const { return content_id_; }
    const Parameters &parameters() const { return parameters_; }
    // The category is "gd" for a game, "gp" for an update, "ac" for a DLC.
    std::string category() const { return parameters_.Text("CATEGORY"); }
    std::string title_id() const { return parameters_.Text("TITLE_ID"); }
    std::string version() const { return parameters_.Text("APP_VER"); }
    std::vector<uint8_t> icon() const;

    // Opens the image with the files. False and why if that takes keys that only a console has.
    bool OpenImage(std::string *why);

    // Path without a slash in front, as in "Data/layout.toc".
    const std::map<std::string, Entry> &files() const { return files_; }
    // Up to bytes from offset; how many came. Any thread.
    size_t Read(const Entry &entry, uint64_t offset, void *to, size_t bytes) const;

  private:
    struct Inode {
        uint16_t mode;
        uint64_t bytes;
        uint32_t blocks, first;
    };
    using Reader = bool (Package::*)(uint64_t offset, void *to, size_t bytes) const;
    struct FileSystem {
        uint32_t block;
        uint64_t root;
        std::vector<Inode> inodes;
    };
    struct Name {
        uint32_t inode;
        bool folder;
        std::string name;
    };

    bool ReadOuter(uint64_t offset, void *to, size_t bytes) const; // decrypted
    bool ReadInner(uint64_t offset, void *to, size_t bytes) const; // unpacked
    bool ReadFileSystem(Reader reader, const uint8_t *head, FileSystem *out) const;
    std::vector<Name> ReadFolder(Reader reader, const FileSystem &system, uint64_t inode) const;
    void Walk(const FileSystem &system, uint64_t inode, const std::string &path, int depth);
    std::shared_ptr<const std::vector<uint8_t>> Block(uint64_t number) const;

    std::string path_, content_id_;
    std::unique_ptr<host::File> file_;
    std::vector<uint8_t> head_;
    Parameters parameters_;
    uint64_t image_ = 0, image_bytes_ = 0;
    std::optional<XtsDecryptor> decryptor_;
    uint64_t packed_ = 0, packed_block_ = 0; // of the packed file system in the image
    std::vector<uint64_t> places_;           // of its blocks
    std::map<std::string, Entry> files_;

    // Unpacked blocks that were read last: small reads come next to each other.
    static constexpr size_t kKeep = 32;
    using Kept = std::list<std::pair<uint64_t, std::shared_ptr<const std::vector<uint8_t>>>>;
    mutable std::mutex lock_;
    mutable Kept kept_;
    mutable std::unordered_map<uint64_t, Kept::iterator> where_;
};

} // namespace content
