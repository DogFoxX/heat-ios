// The Metal programs and pipelines that the game needed, in a file: they are built before the game
// starts the next time, so that it need not wait for them. Programs go by a hash of their text, for the
// game loads the same ones to other places each time.
//
//   "HEATPIPE", version, translator (which made the texts: others would never be asked for), then
//   records: Record, `stored` bytes. New ones are added at the end; one that was cut off ends the list.
//
// tools/pipeline_list.py puts the lists of several phones together for the app.
#pragma once
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gpu {

uint64_t ListHash(const void *data, size_t bytes); // the same on every machine

class PipelineList {
  public:
    struct Draw {
        uint64_t vertex = 0, pixel = 0; // hashes of texts, 0: none
        std::string state;              // the rest of a PipelineKey
    };
    struct Dispatch {
        uint64_t program = 0;
        uint32_t threads = 0; // in a group; 0: not known
    };
    std::unordered_map<uint64_t, std::string> programs;
    std::unordered_map<uint64_t, Draw> draws; // by a hash of all of it
    std::unordered_map<uint64_t, Dispatch> dispatches;

    // Adds what the file has. False: there is none, or it is another version's or translator's.
    // `good`: where its whole records end.
    bool Read(const std::string &path, uint32_t translator, uint64_t *good = nullptr);
    size_t size() const { return draws.size() + dispatches.size(); }
};

// Adds records to a file, each once. Any thread may call.
class PipelineListWriter {
  public:
    ~PipelineListWriter() { Close(); }
    // Goes on with the file if it is good so far, else begins it. `known`: not to be added again.
    bool Open(const std::string &path, uint32_t translator, const PipelineList &known);
    void Close();
    void Program(uint64_t hash, const std::string &text);
    void Draw(const PipelineList::Draw &draw);
    void Dispatch(const PipelineList::Dispatch &dispatch);
    uint32_t added() const { return added_; } // pipelines

  private:
    void Add(uint32_t kind, uint64_t hash, const std::string &data, bool pack);

    std::mutex lock_;
    FILE *file_ = nullptr;
    std::unordered_set<uint64_t> known_;
    uint32_t added_ = 0;
};

} // namespace gpu
