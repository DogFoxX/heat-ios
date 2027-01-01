// The game's programs as Metal functions, and pipelines made of them.
#pragma once
#import <Metal/Metal.h>

#include "pipeline_key.h"
#include "pipeline_list.h"
#include "shader_stage.h"

#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace gpu {

// What of a program is in Metal.
struct Functions {
    id<MTLFunction> main;
    id<MTLComputePipelineState> dispatch;
    bool tried = false, tried_dispatch = false;
};

// What was compiled, for as long as the app runs, and the lists of it (pipeline_list.h). Any thread.
class PipelineCache {
  public:
    static PipelineCache &Shared();

    // Builds what the lists of this phone and of the app have, and from then on adds to that of the
    // phone. `step` is called on several threads.
    void Build(id<MTLDevice> device, const std::string &own, const std::string &shipped,
               const std::function<void(uint32_t done, uint32_t all)> &step);
    void Cancel(bool on) { cancelled_ = on; } // Build() then leaves out what is not begun

    id<MTLFunction> Function(id<MTLDevice> device, const std::string &msl, NSString *name, NSError **error);
    id<MTLComputePipelineState> Dispatch(id<MTLDevice> device, id<MTLFunction> function, uint32_t threads, NSError **error);
    id<MTLRenderPipelineState> Draw(id<MTLDevice> device, const PipelineKey &key, NSError **error);
    struct Use {
        uint32_t built = 0, found = 0; // since the start of the game: compiled, or there already
        double longest = 0;            // of one pipeline, in seconds
    };
    Use TakeUse();

    struct Hash {
        size_t operator()(const PipelineKey &key) const;
    };
    struct Same {
        bool operator()(const PipelineKey &a, const PipelineKey &b) const { return !memcmp(&a, &b, sizeof a); }
    };

  private:
    uint64_t HashOf(const void *function);
    void Count(bool found, double seconds);

    std::mutex lock_;
    std::unordered_map<uint64_t, id<MTLFunction>> functions_; // by their text
    std::unordered_map<const void *, uint64_t> hashes_;
    std::map<std::pair<const void *, uint32_t>, id<MTLComputePipelineState>> dispatches_;
    std::unordered_map<PipelineKey, id<MTLRenderPipelineState>, Hash, Same> draws_;
    PipelineListWriter writer_;
    std::atomic<bool> cancelled_{false};
    Use use_;
};

class Pipelines {
  public:
    explicit Pipelines(id<MTLDevice> device);

    // Compiles all of them on several threads; `step` is called on any of these.
    void Prepare(const std::vector<ShaderProgram *> &programs, const std::function<void()> &step);

    Functions &Get(ShaderProgram &program); // `main` is null if it does not compile
    id<MTLComputePipelineState> Dispatch(ShaderProgram &program);
    id<MTLRenderPipelineState> Draw(const PipelineKey &key);
    // Makes these on several threads, now that their programs are compiled. Returns how many were new.
    size_t Prepare(std::vector<ComingDraw> &draws);
    // Turns the arguments of indirect draws of rectangles into Metal's and a gcn::DrawNumbers, 12 words each.
    id<MTLComputePipelineState> RectangleArguments();
    // Copies words from one buffer to another in the middle of other dispatches.
    id<MTLComputePipelineState> CopyWords();
    // Copies elements out of tiles, see TileTable in surface.h.
    id<MTLComputePipelineState> Untile();
    // How bright each of 16 x 9 parts of a picture is, and how much of it is no number; see flicker.h.
    id<MTLComputePipelineState> Brightness();
    // The last program of a frame where nothing is to be filtered, see world_tables.h.
    id<MTLComputePipelineState> Frame();
    // Puts a whole picture on the display's: a triangle over all of it.
    id<MTLRenderPipelineState> Show(MTLPixelFormat format);

    void LogUse() const;

  private:
    id<MTLFunction> Compile(const std::string &text, const char *name, uint64_t address);
    // `threads` in a group, 0: not known.
    id<MTLComputePipelineState> MakeDispatch(id<MTLFunction> function, uint64_t address, uint32_t threads = 0);

    id<MTLDevice> device_;
    std::vector<std::unique_ptr<Functions>> functions_;
    std::unordered_map<PipelineKey, id<MTLRenderPipelineState>, PipelineCache::Hash, PipelineCache::Same> draws_;
    id<MTLComputePipelineState> rectangle_arguments_, copy_words_, untile_, brightness_, frame_;
    bool untile_tried_ = false, frame_tried_ = false;
    std::map<uint32_t, id<MTLRenderPipelineState>> show_;
    std::mutex lock_;
    std::atomic<uint32_t> failed_{0}, compiled_{0};
    double library_seconds_ = 0, pipeline_seconds_ = 0;
};

} // namespace gpu
