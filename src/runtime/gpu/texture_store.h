// All pictures of the renderer. A picture of the PS4 is a piece of the game's memory; Metal needs a
// texture for it. The store makes them, fills them from memory, and when the game uses the same
// memory as another picture, copies what was drawn last. It is the only owner of textures.
#pragma once
#import <Metal/Metal.h>

#include "button_icons.h"
#include "commands.h"
#include "draw_state.h"
#include "early_copies.h"
#include "memory_writes.h"
#include "picture_budget.h"
#include "pipelines.h"
#include "shader_stage.h"

#include <deque>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gpu {

struct Picture {
    // One level of one layer (of a 3D picture: one level).
    struct Part {
        uint64_t number = 0; // of the write its contents come from; 0: empty
        bool drawn = false;  // that write was not to memory
        uint64_t source = 0; // `serial` of the picture that all of it was copied from; 0: something else was done to it
    };
    // Cleared, but not yet in the texture.
    struct Clear {
        uint32_t level = 0, layer = 0;
        bool color = false, depth = false, stencil = false;
        double rgba[4] = {};
        double depth_value = 0;
        uint32_t stencil_value = 0;
    };
    struct View {
        MTLPixelFormat format;
        MTLTextureType type;
        uint32_t level, levels, layer, layers, swizzle;
        bool copied;
        id<MTLTexture> texture;
    };

    // A write that changed only a part of a Part, in texels.
    struct Area {
        uint64_t before = 0, number = 0; // of the write before it, and its own
        uint32_t x = 0, y = 0, width = 0, height = 0;
    };

    uint64_t serial = 0; // no two pictures have the same
    uint64_t address = 0, stencil_address = 0, end = 0;
    Surface surface;
    SurfaceLayout layout;
    MTLPixelFormat format = MTLPixelFormatInvalid;
    MTLTextureUsage usage = 0;
    bool depth = false;         // a depth target; `stencil_address` is its second part
    bool shared = false;        // filled by the processor, which can do it only while nothing uses it
    bool drawn = false;         // the graphics chip wrote it
    id<MTLTexture> texture;
    std::vector<Part> parts;
    std::vector<Area> areas;    // the last ones
    std::vector<Clear> clears;
    std::vector<View> views;
    uint64_t checked = 0;       // no write after this one that it lacks
    uint64_t used = 0;          // the pair of command buffers that last used it
    uint64_t written_in = 0;    // the encoder that last wrote it
    uint64_t present = 0;       // when it was last used, in pictures presented
    uint64_t version = 0;       // another one each time its texture is replaced; no two pictures ever have the same
    uint64_t bytes = 0;         // of its textures, as counted
    uint64_t filled = 0;        // the pair that last copied something into it on the graphics chip
    uint64_t read_late = 0;     // the pair in which the chip writes what it then reads for it from the game's memory
    bool alone_known = false;   // until a picture at its address comes or goes
    bool alone = false;         // no other picture at its address may be the newer one
    uint32_t changes = 0;       // how often the game itself wrote to it
    bool unpacked = false;      // a compressed one that something reads as a plain picture with a texel for each block
    // What memory held when it was last read, to notice when the game writes there itself.
    struct Look {
        static constexpr uint32_t kTurns = 8;
        uint64_t present = 0;     // when it was last compared
        uint64_t bytes = 0;       // of the memory; 0: not looked at
        bool later = false;       // once the graphics chip has done the pair `read_late`
        uint64_t copy = 0;        // number of the EarlyCopy that it has instead
        bool whole = false;       // all of it each time, else spots that change each time
        uint64_t spots[kTurns] = {};
        std::vector<uint64_t> pages; // one more of them each time
        uint32_t page = 0;
    } look;
    id<MTLTexture> copy;        // for programs that read what they draw to
    uint64_t copy_number = 0;
    uint64_t copy_depth_number = 0; // the same of its depth, which stays when only the stencil changes
    // Its values as depth, see AsDepth().
    id<MTLTexture> as_depth, as_depth_view;
    uint64_t as_depth_number = 0;

    bool volume() const { return surface.volume; }
    bool has_clear(uint32_t layer) const {
        for (const Clear &clear : clears)
            if (!clear.level && clear.layer == layer) return true;
        return false;
    }
    Part &part(uint32_t level, uint32_t layer) { return parts[level * (volume() ? 1 : surface.layers) + (volume() ? 0 : layer)]; }
};

class TextureStore {
  public:
    // `watch`: the game runs meanwhile and writes to its memory without telling.
    TextureStore(id<MTLDevice> device, Commands &commands, GuestBuffers &guest, Pipelines &pipelines, GuestMemory memory);

    // The picture that a descriptor names, up to date. Null if Metal has no such texture.
    Picture *Read(const gcn::ImageDescriptor &description, bool written);
    // Brings one up to date again that Read() gave before; false: ask Read() for it.
    bool Update(Picture &picture);
    // Targets, up to date unless a clear is due (see TakeClear).
    Picture *Target(const ColorTarget &target);
    Picture *Target(const DepthTarget &target);

    // What to bind for a program that expects `type`. `level` >= 0: only that one, to write to.
    // `copied`: of Copy() instead of the picture.
    id<MTLTexture> View(Picture &picture, const gcn::ImageDescriptor &description, MTLTextureType type, int level,
                        bool copied = false);
    // For programs that compare with depth what was never drawn as depth, such as the 1x1 pictures that
    // the game sets where there is no shadow. Null if the format has no such texture.
    id<MTLTexture> AsDepth(Picture &picture, const gcn::ImageDescriptor &description, MTLTextureType type);
    id<MTLTexture> TargetView(Picture &picture, MTLPixelFormat format);
    // A copy of a target that the open pass draws to. `stencil`: whether that is what will be read of it.
    id<MTLTexture> Copy(Picture &picture, bool stencil);
    // A black one, for programs that read what the game has not set.
    id<MTLTexture> Empty(MTLTextureType type, bool integer, bool depth, bool written);

    // By the open encoder. `area`: it changed nothing else. `stencil`: only that, not the depth.
    void Wrote(Picture &picture, uint32_t level, uint32_t layer, const ShaderLibrary::Area *area = nullptr, bool stencil = false);
    // Whether the graphics chip has yet to write some of it.
    bool ChipWrites(uint64_t address, uint64_t bytes) {
        NoteDone();
        return last_.After(address, address + bytes, finished_) && writes_.Newer(address, bytes, finished_).by_gpu;
    }
    // Pictures in plain rows are what the game's own code reads: where plants may grow, how bright the world is. It
    // has the chip copy them there, waits for that and looks at its memory. So what was drawn to such a picture
    // goes there too, before the game is told that the chip is done.
    void GiveBack();
    bool owes() const { return !owed_.empty(); } // whether that has something to do
    // The game compresses tiles into a plain picture with a texel for each block, and draws with the compressed
    // one in the same memory. Both take up to 64 MiB. So once there is the compressed one, a tile goes into a
    // small texture and from there to its place. Packed(): the compressed picture that `description` writes to,
    // up to date; null if the plain one is needed. PutTile(): after the program, what Tile() gave is copied.
    Picture *Packed(const gcn::ImageDescriptor &description, const ShaderLibrary::Area &area);
    id<MTLTexture> Tile(const gcn::ImageDescriptor &description, MTLTextureType type, uint32_t width, uint32_t height);
    void PutTile(id<MTLTexture> tile, Picture &to, const ShaderLibrary::Area &area);
    void MemoryChanged(uint64_t address, uint64_t bytes, bool by_gpu);
    void MemoryMapped(uint64_t address, uint64_t bytes); // anew
    // What iOS threw away from this pair on is filled again.
    void Lost(uint64_t pair);
    // Contents of films as they were when the game submitted what comes now.
    void set_early(std::shared_ptr<const EarlyCopies> copies) { early_ = std::move(copies); }
    // The pictures to keep such copies of, if these are others than at the last call.
    bool TakeFilms(std::map<uint64_t, uint64_t> *films);
    // Why the last Read() or View() gave nothing.
    const char *why() const { return why_; }
    void AddClear(Picture &picture, const Picture::Clear &clear);
    bool TakeClear(Picture &picture, uint32_t layer, Picture::Clear *clear);
    void Use(Picture &picture) { picture.used = commands_.pair(), picture.present = present_; }

    // The newest picture drawn at an address; null if there is none.
    Picture *Drawn(uint64_t address);
    // One that was drawn in this memory, for programs that read it as plain bytes.
    Picture *DrawnIn(uint64_t address, uint64_t bytes);
    // Those whose first part was drawn after the write `number`, in that order.
    std::vector<Picture *> DrawnSince(uint64_t number);
    uint64_t number() const { return number_; }

    void Presented(); // one more; forgets what has not been used for long
    void FinishClears(Picture &picture);
    void LogUse() const;
    uint64_t early_saved() const { return early_saved_; } // films already overwritten when we needed them
    double TakeWaited() { return std::exchange(waited_, 0); } // seconds for the graphics chip, since the last call
    uint64_t bytes() const { return bytes_; }
    // A Picture stays where it is even when it is forgotten: with the same `version` it is the one that was found.
    // Grows when any picture gets another texture or other views: look up again what is about to be bound.
    uint64_t remade() const { return remade_; }

  private:
    Picture *Find(uint64_t address, const Surface &surface, const SurfaceLayout &layout, MTLPixelFormat format, bool depth);
    Picture *Again(Picture *picture, uint32_t slice, const DepthTarget *depth); // a target, before it is drawn to
    Picture *Add(uint64_t address, const Surface &surface, const SurfaceLayout &layout, MTLPixelFormat format,
                 MTLTextureUsage usage, bool depth, bool shared);
    id<MTLTexture> NewTexture(const Picture &picture);
    void Replace(Picture &picture, const Surface &surface, MTLTextureUsage usage);
    void Blank(Picture &picture);
    // `replaced`: all of it is about to be drawn, or written by a program.
    void Refresh(Picture &picture, bool replaced = false);
    bool Untouched(Picture &picture);
    void Happened(uint64_t address, uint64_t end); // to the memory or a picture in it: number_ goes up
    bool Pending(uint64_t number); // the graphics chip may still have to write what the processor would read
    // The open pair writes it. What a pair before it writes is there for all of this one: Metal sees to that.
    bool Unsent(uint64_t number) const {
        if (encoded_.empty() || encoded_.back().first != commands_.pair()) return false;
        return number > (encoded_.size() > 1 ? encoded_[encoded_.size() - 2].second : finished_);
    }
    void WaitFor(const Picture &picture);
    void NoteDone();
    void Count(Picture &picture); // after its textures changed
    bool Alone(Picture &picture);
    const EarlyCopy *Early(const Picture &picture) const;
    void StartLook(Picture &picture);
    void Look(Picture &picture);
    // The game's pictures of buttons, some of which are replaced (button_icons.h).
    static bool LikeIcon(const Picture &picture);
    bool IsIcon(const Picture &picture, const ButtonIcons &icons); // by what memory holds now
    void ChangeIcons();
    void Fill(Picture &picture);
    void Upload(Picture &picture, uint32_t level, uint32_t layer);
    // The same by the graphics chip, after all it has been given so far. False: that can't be done.
    struct LevelAndLayer {
        uint32_t level, layer;
    };
    bool UploadOnChip(Picture &picture, const std::vector<LevelAndLayer> &parts, bool unsent, bool pending);
    void CopyPart(Picture &from, uint32_t from_level, uint32_t from_layer, Picture &to, uint32_t level, uint32_t layer);
    // What changed in `from` since `to` was copied from it; false: that isn't known, or it is about all.
    bool FindChanges(Picture &from, uint32_t from_level, uint32_t from_layer, Picture &to, uint32_t level, uint32_t layer,
                     std::vector<Picture::Area> *changes) const;
    bool FindPart(const Picture &picture, uint64_t start, const Picture &wanted, uint32_t wanted_level, uint32_t *level,
                  uint32_t *layer) const;
    void Forget(Picture *picture);
    void NoteDrawn(Picture &picture);

    id<MTLDevice> device_;
    Commands &commands_;
    GuestBuffers &guest_;
    Pipelines &pipelines_;
    GuestMemory memory_;
    std::unordered_multimap<uint64_t, std::unique_ptr<Picture>> pictures_; // by address
    std::vector<std::unique_ptr<Picture>> unused_; // empty ones: whoever still points to one sees another version
    struct DrawnPlace {
        uint64_t address, end;
        Picture *picture;
    };
    std::vector<DrawnPlace> drawn_;
    struct Owed {
        Picture *picture;
        uint32_t level, layer;
    };
    std::vector<Owed> owed_; // drawn since the last GiveBack()
    uint64_t given_back_ = 0, given_back_bytes_ = 0;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> given_sizes_; // for the log: a line for the first of each
    std::vector<uint64_t> stencils_; // addresses of stencil values, few
    LastWrites last_;
    uint64_t serials_ = 0;
    std::vector<Picture::Area> changed_;
    // Targets of the last draws, so as not to work out again which picture they are.
    struct KnownTarget {
        ColorTarget target;
        Picture *picture = nullptr;
        uint64_t version = 0;
    } known_targets_[16];
    // Textures of drawn pictures that went, for the next ones of the same kind.
    struct Spare {
        std::array<uint32_t, 9> kind;
        id<MTLTexture> texture;
        uint64_t used, present; // the pair that last used it, and when it went
    };
    std::vector<Spare> spare_;
    uint64_t spare_bytes_ = 0;
    // The same of copies of memory, many and small. The processor fills them, so the graphics chip must be done with them.
    std::map<std::array<uint32_t, 9>, std::vector<Spare>> spare_copies_;
    uint64_t spare_copy_bytes_ = 0;
    void Spared(const Picture &picture); // its texture, which nothing else has
    void NeighboursChanged(uint64_t address);
    std::array<uint32_t, 9> KindOf(const Picture &picture) const;
    void DropSpares(uint64_t most_bytes, uint64_t unused);
    struct Film {
        uint64_t bytes, present;
    };
    std::map<uint64_t, Film> films_;
    bool films_changed_ = false;
    std::shared_ptr<const EarlyCopies> early_;
    const char *why_ = "";
    MemoryWrites writes_;
    uint64_t number_ = 2; // of the last write: 1 is what memory held at the start
    static constexpr uint64_t kEvents = 4096;
    static constexpr uint64_t kFewEvents = 32;
    struct Event {
        uint64_t address = 0, end = 0;
    } events_[kEvents]; // where the last writes were, by number
    std::deque<std::pair<uint64_t, uint64_t>> encoded_; // pairs that write to memory, and the last number in each
    uint64_t finished_ = 0;                             // the last number in those that are done
    uint64_t present_ = 0, bytes_ = 0;
    std::map<uint32_t, id<MTLTexture>> empty_;
    id<MTLTexture> tile_; // for Tile()
    std::vector<uint8_t> rows_;
    const ButtonIcons *icons_ = nullptr; // those in use
    // Counted for the log.
    double waited_ = 0;
    uint64_t say_at_ = 1024ull << 20, forgotten_ = 0, forgotten_drawn_ = 0;
    uint64_t remade_ = 0, changes_ = 0, looked_bytes_ = 0;
    uint64_t uploads_ = 0, upload_bytes_ = 0, copies_ = 0, copied_bytes_ = 0, tiles_ = 0, packed_ = 0, replaced_ = 0, ignored_writes_ = 0, waits_ = 0, clears_ = 0;
    uint64_t on_chip_ = 0, unsure_ = 0, reused_ = 0, replaced_copies_ = 0, early_saved_ = 0;
    uint32_t refused_ = 0, unreadable_ = 0, unseen_ = 0, said_waits_ = 0, lost_ = 0;
};

} // namespace gpu
