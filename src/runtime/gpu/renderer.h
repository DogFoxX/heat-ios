// Our renderer: does with Metal what the game's command buffers ask the PS4's graphics chip for.
#pragma once
#import <Metal/Metal.h>

#include "command_reader.h"
#include "commands.h"
#include "draw_state.h"
#include "flicker.h"
#include "job_order.h"
#include "pipelines.h"
#include "shader_stage.h"
#include "submissions.h"
#include "texture_store.h"
#include "tile_memory.h"
#include "upscaler.h"
#include "world_scaling.h"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gpu {

// What the renderer leaves to the game's side.
class Host {
  public:
    virtual ~Host() = default;
    // All work before it is encoded; it takes effect once that is done.
    virtual void OnSignal(const Queue &queue, const Signal &signal) = 0;
};

class Renderer final : public CommandSink {
  public:
    Renderer(id<MTLDevice> device, GuestMemory memory, ReadGuest read, Host &host);
    ~Renderer() override;

    // The queue must stay where it is until Forget().
    void Run(Queue &queue, uint64_t address, uint32_t words);
    // Calls it once the queue has run everything before.
    void Then(Queue &queue, std::function<void()> work);
    // Looks again at what queues wait for, since work that is done has reached the game's memory.
    // `force`: one of these waits is given up. Returns whether any queue still waits.
    bool Continue(bool force);
    // The game started a ring anew.
    void Forget(Queue &queue);
    // The game itself wrote there.
    void MemoryChanged(uint64_t address, uint64_t bytes);
    // The game has other memory there now, or none.
    void MemoryMapped(uint64_t address, uint64_t bytes);
    void Present(uint64_t address);
    // MetalFX brings a smaller world to this part of the frame's size, 1: all of it. 0: it is off.
    void set_enlarges_to(double part) { enlarges_to_ = part; }
    // The world in the frame since the last call; zeros: it had none, such as films.
    struct World {
        uint32_t width = 0, height = 0;
        bool enlarged = false; // by MetalFX
        bool failed = false;   // it should have been
    };
    World TakeWorld() { return std::exchange(world_, {}); }
    // Draws a picture as the display would show it, in a PS4 `format` of display buffers. False:
    // nothing was drawn at this address.
    bool Show(uint64_t address, uint32_t format, id<MTLTexture> to);

    struct Counts {
        uint32_t draws = 0, dispatches = 0, passes = 0, patches = 0, rectangles = 0, jobs = 0, barriers = 0, copies = 0, moves = 0, waits = 0, unmet = 0;
        uint32_t splits = 0; // encoders ended for the numbers of an indirect dispatch
        double shader_seconds = 0, texture_seconds = 0;
        // Not done, by reason; see kReasons in renderer.mm.
        std::map<const char *, uint32_t> left_out;
    };
    Counts TakeCounts();

    Commands &commands() { return commands_; }
    TextureStore &textures() { return textures_; }
    Pipelines &pipelines() { return pipelines_; }
    ShaderLibrary &shaders() { return shaders_; }
    Submissions &submissions() { return submissions_; }
    uint64_t memory_bytes() const { return guest_.bytes(); }
    size_t memory_windows() const { return guest_.count(); }

  private:
    void OnDraw(Queue &queue, const DrawCall &draw) override;
    void OnDispatch(Queue &queue, const DispatchCall &dispatch) override;
    void OnSignal(Queue &queue, const Signal &signal) override;
    void OnWrite(Queue &queue, uint64_t address, const uint32_t *values, uint32_t count) override;
    void OnCopy(Queue &queue, const Copy &copy) override;
    bool OnWait(Queue &queue, const Wait &wait) override;

    enum Where { kVertex, kPixel, kCompute };
    struct Texture {
        uint32_t resource = 0; // of its program
        uint32_t slot = 0;
        id<MTLTexture> texture; // kept: finding the next picture can replace it
        Picture *picture = nullptr;
        bool written = false;
        uint32_t level = 0, layer = 0, layers = 1;
        gcn::ImageDescriptor description = {};
        MTLTextureType type = MTLTextureType2D;
        int only = -1; // the one level that is bound
    };
    // What is set in the open encoder, so as not to set it again.
    struct Bound {
        uint64_t encoder = 0;
        __unsafe_unretained id<MTLBuffer> buffer[3][31] = {};
        uint64_t offset[3][31] = {};
        __unsafe_unretained id<MTLTexture> texture[3][128] = {};
        __unsafe_unretained id<MTLSamplerState> sampler[3][16] = {};
        __unsafe_unretained id pipeline = nil, depth_test = nil;
        bool state = false; // the rest has been set
        Raster raster;
        uint32_t blend[4] = {}, stencil[2] = {};
        float bounds[2] = {0, 1}; // of the depth; Metal begins with these
    };
    struct Attachments {
        Picture *color[8] = {}, *depth = nullptr;
        uint32_t color_slice[8] = {}, depth_slice = 0;
        uint16_t color_format[8] = {};
    };

    // MetalFX before the program that brings it to the frame, see world_tables.h. Null: the program stays as it is.
    id<MTLTexture> EnlargeWorld(const ShaderStage &stage, const DispatchCall &call, WorldScaling *scaling);
    void BindWorld(const ShaderStage &stage, const WorldScaling &scaling, id<MTLTexture> large);
    void ReadsMemory(uint64_t program, uint64_t address, uint64_t bytes);
    // The game's moves of its memory. Whatever else the game asks for, FinishMove() comes first.
    bool Moves(const ShaderStage &stage, const uint32_t groups[3]);
    void FinishMove();
    // That program by ours, where nothing is left to filter.
    bool MakeFrame(const ShaderStage &stage, const WorldScaling &scaling, id<MTLTexture> large, id<MTLComputeCommandEncoder> compute);
    // See TextureStore::Packed().
    void FindTile(const ShaderStage &stage, const DispatchCall &call, const ShaderLibrary::Area &area);
    void MoveTile(const ShaderStage &stage, const ShaderLibrary::TileWrite &write);

    void TimeFrame();
    void WatchFlicker(uint64_t shown);

    // Counts it and returns false.
    bool LeaveOut(const char *reason);
    bool Ready(const std::vector<ShaderStage> &stages);
    void ClearTiles(const Targets &targets, const Attachments &to);
    bool NoteTileFill(const ShaderStage &stage);
    // Does again what a pair that failed should have copied: textures would stay broken for good.
    void Repair(const std::vector<Commands::Change> &changes);
    void ResolveTextures();
    void ResolveTexture(const ShaderStage &stage, uint32_t index, std::vector<Texture> *out);
    void AvoidFeedback(const Attachments &wanted);
    bool OpenPass(const Attachments &wanted);
    bool IsOpen(const Attachments &wanted, uint32_t *width, uint32_t *height) const; // the open pass will do
    // Sends off what there is, so that patches can be prepared after it and before what comes now.
    void CommitEarly();
    void KeepFound();
    // The program at hand uses this memory: notes whether writes that wait have to come first.
    // Before each dispatch of the encoder Compute(), once order_ knows what it uses.
    void KeepApart(id<MTLComputeCommandEncoder> compute);
    void Uses(uint64_t address, uint64_t bytes) { due_ |= commands_.Waits(address, bytes); }
    bool WaitsForPatches(const DrawCall &call) const;
    // The kinds of encoders that are open at the same time; those of the two stages of patches are apart from the rest.
    enum Open { kPass, kDispatches, kPatches, kPatchesSecond, kOpen };
    void Select(id encoder, uint64_t number, Open which);

    void SetBuffer(Where where, uint32_t slot, id<MTLBuffer> buffer, uint64_t offset);
    void SetBytes(Where where, uint32_t slot, const void *bytes, size_t length);
    void SetTexture(Where where, uint32_t slot, id<MTLTexture> texture);
    void SetSampler(Where where, uint32_t slot, id<MTLSamplerState> sampler);
    bool SetPipeline(const PipelineKey &key);
    // Everything that a program reads and writes.
    void Bind(const ShaderStage &stage, const std::vector<Texture> &textures, Where where, const Registers &registers);
    void SetState(const Registers &registers, const Raster &raster, const DepthTest &test);

    void Draw(const DrawCall &call, uint32_t primitive, const PipelineKey &key, uint32_t first_vertex);
    void DrawRectangles(const DrawCall &call, uint32_t first_vertex);
    bool PreparePatches(const DrawCall &call, const Registers &registers, uint32_t first_vertex);
    void DrawPatches(PipelineKey &key, uint32_t kind, uint32_t instances);
    // The indices of a draw at a place that Metal takes, those of quads and fans as triangles.
    Slice Indices(const DrawCall &call, uint32_t primitive, uint32_t *count, bool *wide);
    bool FindRectangleArguments(uint64_t address, Slice *out);
    void KeepOrder(); // before any encoder is opened

    id<MTLSamplerState> Sampler(const uint32_t descriptor[4], bool compares);
    id<MTLDepthStencilState> DepthState(const DepthTest &test);

    id<MTLDevice> device_;
    GuestMemory memory_;
    Commands commands_;
    GuestBuffers guest_;
    TextureStore textures_;
    ShaderLibrary shaders_;
    Pipelines pipelines_;
    Submissions submissions_;
    Host &host_;

    std::vector<ShaderStage> stages_;
    std::vector<Texture> bindings_[4]; // of each stage
    std::vector<uint32_t> available_, table_;
    struct Resolved {
        Picture *picture;
        __unsafe_unretained id<MTLTexture> texture;
        uint64_t version;
        gcn::ImageDescriptor description;
        const char *why; // there is no texture
    };
    struct WordsHash {
        template <size_t kCount>
        size_t operator()(const std::array<uint32_t, kCount> &words) const {
            uint64_t hash = 0xCBF29CE484222325;
            for (uint32_t word : words) hash = (hash ^ word) * 0x100000001B3;
            return size_t(hash ^ hash >> 32);
        }
    };
    std::unordered_map<std::array<uint32_t, 10>, Resolved, WordsHash> resolved_; // descriptor, type, level
    std::unordered_map<std::array<uint32_t, 5>, id<MTLSamplerState>, WordsHash> samplers_;
    std::unordered_map<std::array<uint32_t, 16>, id<MTLDepthStencilState>, WordsHash> depth_tests_;

    __unsafe_unretained id encoder_ = nil; // that `bound_` is about
    Bound bounds_[kOpen], *bound_ = bounds_; // of the last encoder of each kind

    Attachments pass_;
    __unsafe_unretained id<MTLTexture> pass_textures_[9] = {};
    uint64_t pass_number_ = 0; // its encoder
    uint32_t pass_width_ = 0, pass_height_ = 0;
    uint16_t pass_written_ = 0; // bit per colour target, 8: depth, 9: only the stencil
    bool due_ = false;          // see Uses()
    JobOrder order_;
    MemoryMove moving_;      // not with the chip yet; 0 bytes: none
    uint64_t moving_program_ = 0;
    bool ordered_ = false;      // Bind() tells it what it binds
    bool send_ = false;         // enough for a pair: off with it before the next pass
    // Passes that patches were drawn in, by their targets, and the last frame in which.
    static uint64_t KeyOf(const Attachments &a);
    std::unordered_map<uint64_t, uint32_t> patched_;
    __unsafe_unretained id<MTLRenderCommandEncoder> pass_encoder_ = nil;

    struct {
        Picture *to = nullptr; // null: the open dispatch writes where it says
        uint32_t width = 0, height = 0;
        id<MTLTexture> texture;
    } tile_;
    TileMemory tiles_;
    Upscaler upscaler_;
    double enlarges_to_ = 0;
    bool said_frame_ = false;
    uint32_t anisotropy_ = 0; // of this frame, see graphics_settings.h
    World world_;
    std::unordered_set<uint64_t> labels_; // values that queues or the game wait for

    id<MTLBuffer> empty_, shared_data_;
    struct Arguments {
        Slice slice;
        uint64_t pair, address, number;
    };
    std::vector<Arguments> arguments_;
    Slice rectangle_draw_; // of the indirect draw at hand
    uint64_t writes_ = 0; // by programs and copies, to memory

    struct Patches {
        gcn::DrawNumbers numbers;
        Slice memory, factors;
        uint64_t memory_bytes = 0, factor_bytes = 0; // of one instance
        uint32_t count = 0;
    } patches_;

    Counts counts_;
    std::map<std::string, uint32_t> said_;
    std::atomic<uint32_t> repaired_{0};
    uint32_t frame_ = 0;
    uint64_t timed_pair_ = 0;
    double timed_at_ = 0;
    // For the log: what the pictures of each frame look like, read by the processor once it is done.
    struct Watched {
        Flicker flicker;
        struct Read {
            id<MTLBuffer> buffer;
            std::atomic<bool> busy{false};
        } reads[6];
    };
    std::shared_ptr<Watched> watched_;
    uint64_t watched_number_ = 0;
};

} // namespace gpu
