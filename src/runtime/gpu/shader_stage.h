// The shader programs of a draw or dispatch, as text for Metal, and the memory they use.
#pragma once
#include "../gcn/descriptors.h"
#include "../gcn/metal.h"
#include "command_reader.h"
#include "memory_moves.h"
#include "surface.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace gpu {

using ReadGuest = gcn::ReadMemory;

struct BoundBuffer {
    uint64_t address = 0, bytes = 0;
    bool written = false;
};

struct BoundImage {
    uint64_t address = 0;
    gcn::ImageDescriptor description = {};
    Surface surface;
    bool written = false;
};

// One version of a program: Metal needs to know things when it compiles that the PS4 looks up while
// it draws, such as the kind of a picture.
struct ShaderProgram {
    gcn::Program *program = nullptr; // what all its versions share
    gcn::Stage stage = gcn::Stage::kVertex;
    uint64_t address = 0;
    gcn::State state;
    std::vector<uint32_t> shape;
    gcn::Metal metal;                // its text goes once it is compiled
    std::string error;               // not empty: could not be translated
    void *functions = nullptr;       // the renderer's, see pipelines.h
    const std::vector<gcn::Resource> &resources() const { return program->resources; }
    std::vector<std::vector<uint32_t>> met; // what ShaderLibrary::Marks() gave when it was this version
    int slot(size_t resource) const { return metal.slots[resource]; }
};

// One program with the values the game set for it.
struct ShaderStage {
    ShaderProgram *program = nullptr;
    uint32_t user[16] = {};
    std::vector<uint32_t> words; // these and what they lead to in memory: the descriptors
};

class ShaderLibrary {
  public:
    ShaderLibrary(ReadGuest read, void *context) : read_(read), context_(context) {}

    // The stages that a draw or a dispatch runs, in order. Those that cannot be translated are there
    // too, with an error.
    void ForDraw(const Registers &registers, std::vector<ShaderStage> *stages);
    void ForDispatch(const Registers &registers, std::vector<ShaderStage> *stages);

    // What a stage reads and writes in memory.
    static void Resources(const ShaderStage &stage, std::vector<BoundBuffer> *buffers, std::vector<BoundImage> *images);
    // A descriptor as the game wrote it.
    static void Words(const ShaderStage &stage, size_t resource, uint32_t words[8]);
    // False: nothing is bound, or it is a resource of another kind.
    static bool Buffer(const ShaderStage &stage, size_t resource, gcn::BufferDescriptor *buffer);
    static bool Image(const ShaderStage &stage, size_t resource, gcn::ImageDescriptor *image);

    // The game moves textures and meshes about in its memory with one program that copies words. If
    // the stage is that one: what it copies. The graphics chip may lose its work (Renderer::Repair).
    // `numbers`: where it reads what to move.
    bool Moves(const ShaderStage &stage, uint64_t groups, MemoryMove *move, uint64_t *numbers) const;
    // The game puts tiles into large pictures with two programs. Which part of the picture that the stage
    // writes it changes, in texels; false: it may be any.
    struct Area {
        uint32_t x = 0, y = 0, width = 0, height = 0;
    };
    struct TileWrite {
        Area area;
        bool packs = false;     // it writes the blocks of a compressed picture, and needs the place for nothing else
        size_t resource = 0;    // its constants
        uint32_t at[2] = {};    // the words of them that say where the area begins
    };
    bool Tile(const ShaderStage &stage, const uint32_t groups[3], TileWrite *write) const;
    // The bits of a stage's descriptors that gcn::ShapeOf() looks at: with the same ones it says the same.
    // Much cheaper than asking it for each draw.
    static void Marks(const gcn::Program &program, const std::vector<uint32_t> &words, std::vector<uint32_t> *marks);
    // Whether it does nothing but fill one buffer with a value. `source`: where that is; 0: it is 0.
    static bool Fills(const ShaderStage &stage, gcn::BufferDescriptor *target, uint64_t *source);

    uint64_t CodeHash(const ShaderProgram &program) const { return programs_.at(program.address | uint64_t(program.stage)).front()->hash; }

    // Those translated since the last call.
    void TakeNew(std::vector<ShaderProgram *> *programs) { programs->swap(new_), new_.clear(); }
    void Each(const std::function<void(ShaderProgram &)> &each) const;
    size_t programs() const { return programs_.size(); }
    size_t versions() const { return versions_; }

  private:
    struct Code { // what the game has at one address, as one kind of stage
        uint32_t mark[7] = {}; // the end of its file, which names it; the game puts other programs in its place
        uint64_t mark_at = 0;  // 0: it has none
        uint64_t hash = 0;
        bool fills = false;
        // What gcn::Evaluate() does, prepared: the words that are always the same, and which are the game's scalars.
        std::vector<uint32_t> words;
        std::vector<std::array<uint16_t, 2>> user; // word, scalar
        std::unique_ptr<gcn::Program> program;
        std::vector<std::unique_ptr<ShaderProgram>> versions;
    };
    void Add(const Registers &registers, gcn::Stage stage, ShaderStage *found);
    bool Unchanged(const Code &code, uint64_t address) const;
    static void Prepare(Code *code, uint64_t address);
    void Evaluate(const Code &code, const uint32_t user[16], std::vector<uint32_t> *words) const;

    ReadGuest read_;
    void *context_;
    std::unordered_map<uint64_t, std::vector<std::unique_ptr<Code>>> programs_; // address | stage; the one used last comes first
    size_t versions_ = 0;
    std::vector<uint32_t> marks_; // of the stage at hand
    std::vector<ShaderProgram *> new_;
};

// What a picture's descriptor says about its place in memory; false: not a picture.
bool Describe(const gcn::ImageDescriptor &description, Surface *surface);

} // namespace gpu
