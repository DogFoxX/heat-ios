#include "texture_store.h"

#include "../core/log.h"
#include "memory_hash.h"
#include "metal_formats.h"
#include "shader_stage.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <os/proc.h>

namespace gpu {
namespace {

uint64_t Newest(const Picture &p) {
    uint64_t newest = 0;
    for (const Picture::Part &part : p.parts) newest = std::max(newest, part.number);
    return newest;
}

constexpr uint64_t kBudget = 1500ull << 20; // above it, what is only a copy of memory goes first
constexpr uint64_t kAtLeast = 600ull << 20; // a frame needs about so much, even if others leave us less
constexpr uint64_t kSayEach = 512ull << 20; // that the textures grow
constexpr uint64_t kLeaveFree = 500ull << 20; // of what iOS gives the app
constexpr uint64_t kPage = 4096, kSpot = 64;  // looking for changes
constexpr uint32_t kSpots = 16;
constexpr uint64_t kWhole = 8 << 10;          // smaller than this is compared as a whole
constexpr uint64_t kFilm = 32 << 10;          // a picture that the game keeps writing to: at least so large
constexpr uint64_t kFilmUnused = 120;         // presents
constexpr uint64_t kSpareBytes = 128ull << 20, kSpareUnused = 10;
constexpr uint64_t kSpareCopyBytes = 32ull << 20, kSpareCopyUnused = 120;
constexpr uint64_t kSweepEach = 30;           // presents: looks for copies whose memory has something else
constexpr size_t kMostAreas = 256;            // of one picture that are remembered
constexpr uint64_t kReadOnChip = 64 << 10;    // what the graphics chip wrote and is at least so large, it reads itself
constexpr uint64_t kPruneEach = 256;          // presents
constexpr uint64_t kSurelySame = 3;           // presents: so soon the game does not write over what its chip has just made

// Compressed formats can be seen as nothing else, except with or without sRGB: neighbours in Metal's list.
bool SameBlocks(MTLPixelFormat a, MTLPixelFormat b) {
    const bool colors = (a >= MTLPixelFormatBC1_RGBA && a <= MTLPixelFormatBC3_RGBA_sRGB) ||
                        a == MTLPixelFormatBC7_RGBAUnorm || a == MTLPixelFormatBC7_RGBAUnorm_sRGB;
    return a == b || (colors && a >> 1 == b >> 1);
}

uint32_t AtLevel(uint32_t size, uint32_t level) { return std::max(1u, size >> level); }

uint32_t MostLevels(const Surface &s) {
    uint32_t levels = 1;
    for (uint32_t size = std::max({s.width, s.height, s.depth}); size > 1; size >>= 1) levels++;
    return levels;
}

MTLSize SizeAt(const Surface &s, uint32_t level) {
    return MTLSizeMake(AtLevel(s.width, level), AtLevel(s.height, level), AtLevel(s.depth, level));
}

bool SamePlace(const Picture &p, const Surface &s, const SurfaceLayout &layout) {
    return p.surface.width == s.width && p.surface.height == s.height && p.surface.depth == s.depth && p.surface.volume == s.volume &&
           p.layout.level[0].pitch == layout.level[0].pitch;
}

MTLPixelFormat FormatOf(const gcn::ImageDescriptor &d, uint8_t swizzle[4]) {
    const TexelFormat t = DecodeTexelFormat(d.data_format, d.num_format, d.dst_sel);
    memcpy(swizzle, t.swizzle, 4);
    return PixelFormat(t.format, t.number);
}

uint64_t Hash(const uint8_t *from, uint64_t bytes) {
    MemoryHash hash;
    hash.Add(from, bytes);
    return hash.Value();
}

// Of a few places in a picture's memory, others each turn.
uint64_t HashSpots(const uint8_t *from, uint64_t bytes, uint32_t turn) {
    const uint64_t step = (bytes - kSpot) / (kSpots * Picture::Look::kTurns);
    for (uint32_t i = 0; i < kSpots; i++) __builtin_prefetch(from + (i * Picture::Look::kTurns + turn) * step);
    MemoryHash hash;
    for (uint32_t i = 0; i < kSpots; i++) hash.Add(from + (i * Picture::Look::kTurns + turn) * step, kSpot);
    return hash.Value();
}

} // namespace

TextureStore::TextureStore(id<MTLDevice> device, Commands &commands, GuestBuffers &guest, Pipelines &pipelines, GuestMemory memory)
    : device_(device), commands_(commands), guest_(guest), pipelines_(pipelines), memory_(memory), last_(memory.size) {}

// --- The game's own writes ------------------------------------------------------------------------

const EarlyCopy *TextureStore::Early(const Picture &p) const {
    if (!early_ || (p.surface.tile_mode != 8 && p.surface.tile_mode != 31)) return nullptr;
    const auto at = early_->find(p.address);
    // What the graphics chip wrote there since is not in it.
    if (at == early_->end() || at->second.bytes < p.layout.bytes || writes_.Newer(p.address, p.layout.bytes, 0).by_gpu) return nullptr;
    return &at->second;
}

// The game's processor can read them as they are; everything else is in tiles.
static bool PlainRows(const Surface &s) { return s.tile_mode == 8 || s.tile_mode == 31; }

bool TextureStore::TakeFilms(std::map<uint64_t, uint64_t> *films) {
    if (!std::exchange(films_changed_, false)) return false;
    films->clear();
    for (const auto &[address, film] : films_) (*films)[address] = film.bytes;
    return true;
}

void TextureStore::StartLook(Picture &p) {
    p.look = {};
    for (const Picture::Part &part : p.parts)
        if (part.drawn) return; // memory does not say what it holds
    if (p.read_late > commands_.done()) {
        p.look.later = true;
        p.look.present = present_;
        return;
    }
    if (const EarlyCopy *early = Early(p)) {
        p.look.bytes = p.layout.bytes;
        p.look.copy = early->number;
        return;
    }
    const uint64_t bytes = memory_.Readable(p.address, p.layout.bytes);
    const uint8_t *memory = memory_.base + p.address;
    if (!bytes) return;
    p.look.present = present_;
    p.look.bytes = bytes;
    // Pictures in plain rows are those that the game fills itself.
    p.look.whole = bytes <= kWhole || p.surface.tile_mode == 8 || p.surface.tile_mode == 31;
    if (p.look.whole) {
        p.look.spots[0] = Hash(memory, bytes);
        return;
    }
    for (uint32_t turn = 0; turn < Picture::Look::kTurns; turn++) p.look.spots[turn] = HashSpots(memory, bytes, turn);
    p.look.pages.resize(size_t((bytes + kPage - 1) / kPage));
    for (size_t i = 0; i < p.look.pages.size(); i++) p.look.pages[i] = Hash(memory + i * kPage, std::min(kPage, bytes - i * kPage));
}

// Once for each picture that the game presents.
void TextureStore::Look(Picture &p) {
    auto &look = p.look;
    if (look.later && p.read_late <= commands_.done()) {
        // What memory held when the chip read it, nobody has seen. Taken from memory now, something new would count as
        // known, and the old picture stay: pieces of ground had the heights of another place.
        if (PlainRows(p.surface) || present_ - look.present > kSurelySame) {
            look = {}, unsure_++;
            return MemoryChanged(p.address, p.layout.bytes, false);
        }
        StartLook(p);
        // The chip copied it there, and could not see that it is one to replace.
        if (icons_ && look.bytes && LikeIcon(p) && IsIcon(p, *icons_)) return look.bytes = 0, MemoryChanged(p.address, p.layout.bytes, false);
    }
    const EarlyCopy *early = Early(p);
    if (!look.bytes || (!early && look.present == present_)) return;
    look.present = present_;
    if (early ? look.copy == early->number : !look.copy && memory_.Readable(p.address, look.bytes) != look.bytes) return; // given back since; MemoryMapped() tells
    const uint8_t *memory = memory_.base + p.address;
    bool same = false;
    if (early || look.copy) {
        // It is another one than before, or the film is over.
    } else if (look.whole) {
        same = Hash(memory, look.bytes) == look.spots[0];
        looked_bytes_ += look.bytes;
    } else {
        const uint32_t turn = present_ % Picture::Look::kTurns;
        const uint64_t at = uint64_t(look.page) * kPage;
        same = HashSpots(memory, look.bytes, turn) == look.spots[turn] &&
               Hash(memory + at, std::min(kPage, look.bytes - at)) == look.pages[look.page];
        look.page = (look.page + 1) % uint32_t(look.pages.size());
        looked_bytes_ += kPage + kSpots * kSpot;
    }
    if (same) return;
    changes_++;
    if (look.whole && look.bytes >= kFilm && ++p.changes >= 2) {
        Film &film = films_[p.address];
        films_changed_ |= film.bytes < p.layout.bytes;
        film = {std::max(film.bytes, p.layout.bytes), present_};
    }
    look.bytes = 0; // until it is read again
    MemoryChanged(p.address, p.layout.bytes, false);
}

// One level of 64x64 or 128x128, compressed.
bool TextureStore::LikeIcon(const Picture &p) {
    return (p.surface.width == 64 || p.surface.width == 128) && p.surface.height == p.surface.width && p.surface.levels == 1 && p.surface.layers == 1 &&
           (p.format == MTLPixelFormatBC3_RGBA_sRGB || p.format == MTLPixelFormatBC3_RGBA) && !p.volume();
}

bool TextureStore::IsIcon(const Picture &p, const ButtonIcons &icons) {
    const uint64_t readable = memory_.Readable(p.address, p.layout.bytes);
    const SurfaceLevel &l = p.layout.level[0];
    const size_t row = size_t(l.width) * p.surface.element_bytes, bytes = row * l.height;
    rows_.resize(bytes);
    return readable && ReadLevel(p.surface, p.layout, 0, 0, memory_.base + p.address, readable, rows_.data(), row) && icons.Find(rows_.data(), bytes);
}

// Another controller is used: its icons are filled anew.
void TextureStore::ChangeIcons() {
    const ButtonIcons *now = wanted_icons.load();
    if (now == icons_) return;
    const ButtonIcons &known = now ? *now : *icons_;
    icons_ = now;
    std::vector<std::pair<uint64_t, uint64_t>> found;
    for (const auto &[address, picture] : pictures_)
        if (!picture->drawn && LikeIcon(*picture) && IsIcon(*picture, known)) found.emplace_back(address, picture->layout.bytes);
    for (const auto &[address, bytes] : found) MemoryChanged(address, bytes, false);
    HeatLog("render", "buttons: %s, %zu pictures changed", now ? "Xbox's" : "the game's", found.size());
}

void TextureStore::Happened(uint64_t address, uint64_t end) {
    events_[++number_ % kEvents] = {address, end};
    last_.Add(address, end, number_);
}

// Whether nothing happened to its memory since it was last up to date.
bool TextureStore::Untouched(Picture &p) {
    if (p.checked == number_) return true;
    if (!p.checked) return false;
    // The last few writes are looked at faster than each piece of a large picture.
    if (number_ - p.checked > kFewEvents && !last_.After(p.address, p.end, p.checked)) {
        p.checked = number_;
        return true;
    }
    if (number_ - p.checked >= kEvents) return false;
    for (uint64_t number = p.checked + 1; number <= number_; number++) {
        const Event &event = events_[number % kEvents];
        if (event.address < p.end && event.end > p.address) return false;
    }
    p.checked = number_;
    return true;
}

void TextureStore::NoteDone() {
    for (; !encoded_.empty() && encoded_.front().first <= commands_.done(); encoded_.pop_front())
        finished_ = encoded_.front().second;
}

bool TextureStore::Pending(uint64_t number) {
    NoteDone();
    return !encoded_.empty() && number > finished_;
}

// Until the graphics chip has written what the processor is about to read.
void TextureStore::WaitFor(const Picture &p) {
    if (said_waits_++ < 12)
        HeatLog("render", "picture 0x%llx (%ux%u) is read from memory that the graphics chip writes: waits for it", p.address,
                p.surface.width, p.surface.height);
    const auto start = std::chrono::steady_clock::now();
    commands_.Wait();
    waited_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    waits_++;
}

void TextureStore::Count(Picture &p) {
    const uint64_t bytes = p.texture.allocatedSize + p.copy.allocatedSize + p.as_depth.allocatedSize;
    bytes_ += bytes - p.bytes;
    p.bytes = bytes;
}

// Whether a depth picture and a plain one share its address: then Read() says which is the newer one.
bool TextureStore::Alone(Picture &p) {
    if (p.alone_known) return p.alone;
    p.alone_known = true;
    uint32_t plain = 0, depth = 0;
    const auto range = pictures_.equal_range(p.address);
    for (auto at = range.first; at != range.second; ++at) (at->second->depth ? depth : plain)++;
    p.alone = !depth || (depth == 1 && !plain);
    return p.alone;
}

void TextureStore::NeighboursChanged(uint64_t address) {
    const auto range = pictures_.equal_range(address);
    for (auto at = range.first; at != range.second; ++at) at->second->alone_known = false;
}

// --- Making and filling ---------------------------------------------------------------------------

std::array<uint32_t, 9> TextureStore::KindOf(const Picture &p) const {
    return {uint32_t(p.format), uint32_t(p.usage), p.surface.width, p.surface.height, p.surface.depth, p.surface.layers,
            p.surface.levels, p.volume(), p.shared};
}

void TextureStore::DropSpares(uint64_t most_bytes, uint64_t unused) {
    std::erase_if(spare_, [&](const Spare &spare) { // the oldest come first
        if (spare_bytes_ <= most_bytes && present_ - spare.present <= unused) return false;
        spare_bytes_ -= spare.texture.allocatedSize;
        return true;
    });
    if (present_ % kSpareUnused && most_bytes) return;
    std::erase_if(spare_copies_, [&](auto &kind) {
        std::erase_if(kind.second, [&](const Spare &spare) {
            if (most_bytes && present_ - spare.present <= kSpareCopyUnused) return false;
            spare_copy_bytes_ -= spare.texture.allocatedSize;
            return true;
        });
        return kind.second.empty();
    });
}

void TextureStore::Spared(const Picture &p) {
    const uint64_t bytes = p.texture.allocatedSize;
    if (!p.texture || spare_copy_bytes_ + bytes > kSpareCopyBytes) return;
    spare_copy_bytes_ += bytes;
    spare_copies_[KindOf(p)].push_back({KindOf(p), p.texture, p.used, present_});
}

id<MTLTexture> TextureStore::NewTexture(const Picture &p) {
    if (p.surface.width > 16384 || p.surface.height > 16384 || p.surface.depth > 2048 || p.surface.layers > 2048) return nil;
    // What Metal does not have; asking for it ends the app.
    if (p.volume() && std::max(p.surface.width, p.surface.height) > 2048) return nil;
    if (p.surface.blocks && p.usage & MTLTextureUsageShaderWrite) return nil;
    if (p.shared) {
        const auto at = spare_copies_.find(KindOf(p));
        if (at != spare_copies_.end())
            for (size_t i = 0; i < at->second.size(); i++) {
                if (at->second[i].used > commands_.done()) continue;
                id<MTLTexture> texture = at->second[i].texture;
                at->second.erase(at->second.begin() + ptrdiff_t(i));
                spare_copy_bytes_ -= texture.allocatedSize;
                reused_++;
                return texture;
            }
    }
    const std::array<uint32_t, 9> kind = KindOf(p);
    if (!p.shared)
        for (size_t i = 0; i < spare_.size(); i++) {
            // Not while the open pair uses it: what fills the new picture may come before all of that.
            if (spare_[i].used >= commands_.pair() || spare_[i].kind != kind) continue;
            id<MTLTexture> texture = spare_[i].texture;
            spare_.erase(spare_.begin() + ptrdiff_t(i));
            spare_bytes_ -= texture.allocatedSize;
            reused_++;
            texture.label = [NSString stringWithFormat:@"0x%llx", p.address];
            return texture;
        }
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    // Always with layers: a view of one is what a program sees.
    d.textureType = p.volume() ? MTLTextureType3D : MTLTextureType2DArray;
    d.pixelFormat = p.format;
    d.width = p.surface.width;
    d.height = p.surface.height;
    d.depth = p.surface.depth;
    d.arrayLength = p.volume() ? 1 : p.surface.layers;
    d.mipmapLevelCount = p.surface.levels;
    d.usage = p.usage;
    d.storageMode = p.shared ? MTLStorageModeShared : MTLStorageModePrivate;
    id<MTLTexture> texture = [device_ newTextureWithDescriptor:d];
    texture.label = [NSString stringWithFormat:@"0x%llx", p.address];
    return texture;
}

Picture *TextureStore::Find(uint64_t address, const Surface &surface, const SurfaceLayout &layout, MTLPixelFormat format, bool depth) {
    const auto range = pictures_.equal_range(address);
    for (auto at = range.first; at != range.second; ++at) {
        Picture &p = *at->second;
        if (p.depth == depth && p.surface.element_bytes == surface.element_bytes && p.surface.blocks == surface.blocks &&
            SamePlace(p, surface, layout) && (!surface.blocks || SameBlocks(p.format, format)))
            return &p;
    }
    return nullptr;
}

Picture *TextureStore::Add(uint64_t address, const Surface &surface, const SurfaceLayout &layout, MTLPixelFormat format,
                           MTLTextureUsage usage, bool depth, bool shared) {
    std::unique_ptr<Picture> picture;
    if (unused_.empty()) picture = std::make_unique<Picture>();
    else picture = std::move(unused_.back()), unused_.pop_back();
    Picture &p = *picture;
    p.serial = p.version = ++serials_;
    p.address = address;
    p.end = address + layout.bytes;
    p.surface = surface;
    p.surface.levels = std::min(std::max(1u, surface.levels), MostLevels(surface));
    p.surface.layers = p.volume() ? 1 : std::max(1u, surface.layers);
    p.layout = layout;
    p.format = format;
    p.usage = usage;
    p.depth = depth;
    p.shared = shared;
    p.texture = NewTexture(p);
    if (!p.texture) {
        why_ = "picture that Metal has no texture for";
        if (++refused_ <= 20)
            HeatLog("render", "no texture for 0x%llx: %ux%ux%u, %u levels, %u layers, format %lu", address, surface.width,
                    surface.height, surface.depth, surface.levels, surface.layers, (unsigned long)format);
        unused_.push_back(std::move(picture));
        return nullptr;
    }
    p.parts.resize(size_t(p.surface.levels) * p.surface.layers);
    Count(p);
    Picture *const added = pictures_.emplace(address, std::move(picture))->second.get();
    NeighboursChanged(address);
    return added;
}

void TextureStore::NoteDrawn(Picture &p) {
    if (p.drawn) return;
    p.drawn = true;
    drawn_.push_back({p.address, p.end, &p});
}

// Gives a picture a texture with more levels, layers or uses, and what was in the old one.
void TextureStore::Replace(Picture &p, const Surface &surface, MTLTextureUsage usage) {
    FinishClears(p);
    const Surface before = p.surface;
    id<MTLTexture> old = p.texture;
    const std::vector<Picture::Part> parts = p.parts;
    // Levels depend on the padding that comes with having several.
    const Surface &wider = surface.levels > before.levels ? surface : before;
    p.surface = wider;
    p.surface.levels = std::min(std::max(surface.levels, before.levels), MostLevels(wider));
    p.surface.layers = p.volume() ? 1 : std::max(surface.layers, before.layers);
    LayOut(p.surface, &p.layout);
    p.end = p.address + p.layout.bytes;
    p.usage = usage;
    p.shared = false;
    id<MTLTexture> texture = NewTexture(p);
    if (!texture) {
        if (++refused_ <= 20) HeatLog("render", "no larger texture for 0x%llx", p.address);
        p.surface = before;
        LayOut(before, &p.layout);
        p.end = p.address + p.layout.bytes;
        return;
    }
    for (DrawnPlace &d : drawn_)
        if (d.picture == &p) d.end = p.end;
    p.texture = texture;
    p.views.clear();
    p.copy = nil;
    p.parts.assign(size_t(p.surface.levels) * p.surface.layers, {});
    p.checked = 0;
    replaced_++;
    p.version = ++serials_, remade_++;
    id<MTLBlitCommandEncoder> blit = nil;
    for (uint32_t level = 0; level < before.levels; level++)
        for (uint32_t layer = 0; layer < before.layers; layer++) {
            const Picture::Part &part = parts[level * before.layers + layer];
            if (!part.number) continue;
            if (!blit) blit = commands_.Blit(@"enlarged pictures");
            [blit copyFromTexture:old
                      sourceSlice:layer
                      sourceLevel:level
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:SizeAt(before, level)
                        toTexture:texture
                 destinationSlice:layer
                 destinationLevel:level
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            p.part(level, layer) = part;
        }
    Count(p);
    Use(p);
}

// Whether `picture` has a part that begins at `start` and has the pitch of the wanted one.
bool TextureStore::FindPart(const Picture &p, uint64_t start, const Picture &wanted, uint32_t wanted_level, uint32_t *level,
                            uint32_t *layer) const {
    // Programs write compressed pictures as plain ones with a pixel for each block, so only elements count.
    if (start < p.address || start >= p.end || p.surface.element_bytes != wanted.surface.element_bytes ||
        p.volume() != wanted.volume())
        return false;
    const uint64_t offset = start - p.address;
    for (uint32_t i = 0; i < p.surface.levels; i++) {
        const SurfaceLevel &l = p.layout.level[i];
        if (offset < l.offset || offset >= l.offset + l.bytes || !l.slices) continue;
        const uint64_t slice = p.volume() ? l.bytes : l.bytes / l.slices;
        if (!slice || (offset - l.offset) % slice || l.pitch != wanted.layout.level[wanted_level].pitch) return false;
        *level = i;
        *layer = uint32_t((offset - l.offset) / slice);
        return *layer < p.surface.layers;
    }
    return false;
}

bool TextureStore::FindChanges(Picture &from, uint32_t from_level, uint32_t from_layer, Picture &to, uint32_t level, uint32_t layer,
                               std::vector<Picture::Area> *changes) const {
    changes->clear();
    const Picture::Part &had = to.part(level, layer);
    const SurfaceLevel &a = from.layout.level[from_level], &b = to.layout.level[level];
    if (had.source != from.serial || from.surface.blocks || from.volume() || a.width != b.width || a.height != b.height) return false;
    // Each write knows the one before it; another change in between breaks the chain.
    uint64_t number = from.part(from_level, from_layer).number, texels = 0;
    for (size_t i = from.areas.size(); i-- > 0 && number != had.number;) {
        const Picture::Area &area = from.areas[i];
        if (area.number != number) continue;
        number = area.before;
        if (area.x >= a.width || area.y >= a.height) continue; // such writes do nothing
        changes->push_back(area);
        changes->back().width = std::min(area.width, a.width - area.x);
        changes->back().height = std::min(area.height, a.height - area.y);
        texels += uint64_t(changes->back().width) * changes->back().height;
    }
    return number == had.number && texels < uint64_t(a.width) * a.height / 2;
}

void TextureStore::CopyPart(Picture &from, uint32_t from_level, uint32_t from_layer, Picture &to, uint32_t level,
                            uint32_t layer) {
    FinishClears(from);
    const SurfaceLevel &a = from.layout.level[from_level], &b = to.layout.level[level];
    const uint32_t depth = MIN(AtLevel(from.surface.depth, from_level), AtLevel(to.surface.depth, level));
    // The game changes a few tiles of pictures with 64 MiB in each frame.
    const bool tiles = FindChanges(from, from_level, from_layer, to, level, layer, &changed_);
    if (!tiles) changed_.assign(1, {0, 0, 0, 0, std::min(a.width, b.width), std::min(a.height, b.height)}); // elements
    id<MTLBlitCommandEncoder> blit = commands_.Blit(@"copies between pictures");
    for (const Picture::Area &area : changed_) {
        if (!area.width || !area.height) continue;
        const auto origin = [&](const Surface &s) { return MTLOriginMake(area.x * (s.blocks ? 4 : 1), area.y * (s.blocks ? 4 : 1), 0); };
        const auto size = [&](const Surface &s, uint32_t of_level) {
            MTLSize pixels = SizeAt(s, of_level);
            const uint32_t each = s.blocks ? 4 : 1;
            pixels.width = MIN(pixels.width - area.x * each, NSUInteger(area.width) * each);
            pixels.height = MIN(pixels.height - area.y * each, NSUInteger(area.height) * each);
            pixels.depth = depth;
            return pixels;
        };
        const NSUInteger row = NSUInteger(area.width) * from.surface.element_bytes, image = row * area.height;
        copied_bytes_ += image * depth;
        if (from.format == to.format) {
            [blit copyFromTexture:from.texture
                      sourceSlice:from_layer
                      sourceLevel:from_level
                     sourceOrigin:origin(from.surface)
                       sourceSize:size(from.surface, from_level)
                        toTexture:to.texture
                 destinationSlice:layer
                 destinationLevel:level
                destinationOrigin:origin(to.surface)];
            continue;
        }
        // Between formats only through a buffer.
        const Slice slice = commands_.TakePrivate(image * depth);
        const auto plane = [](const Picture &p) {
            return p.format == MTLPixelFormatDepth32Float_Stencil8 ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone;
        };
        [blit copyFromTexture:from.texture
                         sourceSlice:from_layer
                         sourceLevel:from_level
                        sourceOrigin:origin(from.surface)
                          sourceSize:size(from.surface, from_level)
                            toBuffer:slice.buffer
                   destinationOffset:slice.offset
              destinationBytesPerRow:row
            destinationBytesPerImage:image
                             options:plane(from)];
        [blit copyFromBuffer:slice.buffer
                   sourceOffset:slice.offset
              sourceBytesPerRow:row
            sourceBytesPerImage:image
                     sourceSize:size(to.surface, level)
                      toTexture:to.texture
               destinationSlice:layer
               destinationLevel:level
              destinationOrigin:origin(to.surface)
                        options:plane(to)];
    }
    copies_++;
    tiles_ += tiles;
    Use(from);
    Use(to);
    from.unpacked |= from.surface.blocks && !to.surface.blocks;
    // Only of a copy of the whole part is it known what the rest of it holds.
    const bool whole = a.width == b.width && a.height == b.height;
    to.part(level, layer) = {from.part(from_level, from_layer).number, true, whole ? from.serial : 0};
    to.look = {}; // what memory held before does not matter any more: a change since then is older than the drawing
    NoteDrawn(to);
}

void TextureStore::Upload(Picture &p, uint32_t level, uint32_t layer) {
    const SurfaceLevel &l = p.layout.level[level];
    const size_t row = size_t(l.width) * p.surface.element_bytes, image = row * l.height;
    const uint32_t slices = p.volume() ? AtLevel(p.surface.depth, level) : 1;
    const MTLSize size = SizeAt(p.surface, level);
    // The game may not have loaded all levels: what is missing becomes 0.
    uint64_t readable = memory_.Readable(p.address, p.layout.bytes);
    const uint8_t *memory = readable ? memory_.base + p.address : nullptr;
    if (const EarlyCopy *early = Early(p)) {
        early_saved_ += memory && readable == p.layout.bytes && !CopyEarly::Same(early->contents->data(), memory, readable, false);
        memory = early->contents->data(), readable = p.layout.bytes;
        if (const auto film = films_.find(p.address); film != films_.end()) film->second.present = present_;
    }
    Slice staging;
    uint8_t *out;
    if (p.shared) {
        rows_.resize(image * slices);
        out = rows_.data();
    } else {
        staging = commands_.Take(image * slices, 256);
        out = staging.bytes;
    }
    if (!out) return;
    for (uint32_t i = 0; i < slices; i++)
        if (!memory || !ReadLevel(p.surface, p.layout, level, p.volume() ? i : layer, memory, readable, out + i * image, row)) {
            memset(out + i * image, 0, image);
            if (++unreadable_ <= 20)
                HeatLog("render", "picture 0x%llx (tile mode %u) can't be read from memory", p.address, p.surface.tile_mode);
        }
    if (icons_ && LikeIcon(p))
        if (const uint8_t *ours = icons_->Find(out, image)) memcpy(out, ours, image);
    if (p.shared) {
        [p.texture replaceRegion:MTLRegionMake3D(0, 0, 0, size.width, size.height, size.depth)
                     mipmapLevel:level
                           slice:layer
                       withBytes:out
                     bytesPerRow:row
                   bytesPerImage:p.volume() ? image : 0];
    } else {
        id<MTLBlitCommandEncoder> blit = p.used == commands_.pair() ? commands_.Blit(@"uploads") : commands_.BlitBefore();
        p.filled = commands_.pair();
        [blit copyFromBuffer:staging.buffer
                   sourceOffset:staging.offset
              sourceBytesPerRow:row
            sourceBytesPerImage:image
                     sourceSize:size
                      toTexture:p.texture
               destinationSlice:layer
               destinationLevel:level
              destinationOrigin:MTLOriginMake(0, 0, 0)
                        options:p.format == MTLPixelFormatDepth32Float_Stencil8 ? MTLBlitOptionDepthFromDepthStencil
                                                                                 : MTLBlitOptionNone];
    }
    uploads_++;
    upload_bytes_ += image * slices;
}

// `unsent`: the open pair writes some of it. Else this can go before everything in that pair, where it does not cut
// a pass in two. The game moves textures about in its memory with the graphics chip, many in a frame: in the phone's
// log of 0.2.0-1 a frame was cut 28 times for them. So with a pass open the pair goes off, once, and the rest fits.
bool TextureStore::UploadOnChip(Picture &p, const std::vector<LevelAndLayer> &parts, bool unsent, bool pending) {
    if (p.depth || p.volume()) return false;
    const GuestBuffers::Place place = guest_.At(p.address, p.layout.bytes);
    if (!place.buffer) return false;
    if (guest_.TakeReplaced()) commands_.Order(); // before anything is taken for the open pair
    if (commands_.Waits(p.address, p.layout.bytes)) unsent = true;
    if (unsent && commands_.draws()) commands_.Commit(), unsent = false;
    else if (commands_.Waits(p.address, p.layout.bytes)) commands_.Settle();
    const bool before = !unsent && p.used != commands_.pair();
    const uint64_t there = std::min(place.available, p.layout.bytes);
    const uint32_t bytes = p.surface.element_bytes;
    const bool rows = p.surface.tile_mode == 8 || p.surface.tile_mode == 31;
    id<MTLComputePipelineState> untile = rows ? nil : pipelines_.Untile();
    if (!rows && !untile) return false;
    struct Job {
        Slice table, out;
        TileTable tiles;
        uint64_t row = 0;
    };
    std::vector<Job> jobs(parts.size());
    for (size_t i = 0; i < parts.size(); i++) {
        const SurfaceLevel &l = p.layout.level[parts[i].level];
        Job &job = jobs[i];
        if (rows) {
            job.row = uint64_t(l.pitch) * bytes;
            job.out = {place.buffer, place.offset + l.offset + parts[i].layer * l.rows * job.row, nullptr};
            if (l.offset + parts[i].layer * l.rows * job.row + l.height * job.row > there) return false;
            continue;
        }
        const size_t pieces = TilePieces(p.surface, p.layout, parts[i].level);
        job.table = commands_.Take(pieces * 4);
        if (!job.table.bytes || !FindTiles(p.surface, p.layout, parts[i].level, parts[i].layer, there, &job.tiles,
                                           reinterpret_cast<uint32_t *>(job.table.bytes), pieces))
            return false;
        job.row = (uint64_t(l.width) * bytes + 3) & ~3ull;
        job.out = commands_.TakePrivate(job.row * l.height);
        if (!job.out.buffer) return false;
    }
    if (!rows) {
        id<MTLComputeCommandEncoder> compute = before ? commands_.ComputeBefore() : commands_.Compute(); // the copies end it, so nobody misses what it had set
        if (!before) [compute memoryBarrierWithScope:MTLBarrierScopeBuffers]; // dispatches of the game could have made what this reads
        [compute setComputePipelineState:untile];
        [compute setBuffer:place.buffer offset:place.offset atIndex:0];
        for (size_t i = 0; i < parts.size(); i++) {
            const SurfaceLevel &l = p.layout.level[parts[i].level];
            const Job &job = jobs[i];
            const uint32_t about[5] = {l.width, job.tiles.across, job.tiles.pieces, bytes, uint32_t(job.row / 4)};
            [compute setBuffer:job.out.buffer offset:job.out.offset atIndex:1];
            [compute setBuffer:job.table.buffer offset:job.table.offset atIndex:2];
            [compute setBytes:about length:sizeof about atIndex:3];
            [compute setBytes:job.tiles.order length:sizeof job.tiles.order atIndex:4];
            [compute dispatchThreads:MTLSizeMake(job.row / 4, l.height, 1) threadsPerThreadgroup:MTLSizeMake(16, 8, 1)];
        }
    }
    id<MTLBlitCommandEncoder> blit = before ? commands_.BlitBefore() : commands_.Blit(@"pictures from memory");
    for (size_t i = 0; i < parts.size(); i++)
        [blit copyFromBuffer:jobs[i].out.buffer
                   sourceOffset:jobs[i].out.offset
              sourceBytesPerRow:jobs[i].row
            sourceBytesPerImage:jobs[i].row * p.layout.level[parts[i].level].height
                     sourceSize:SizeAt(p.surface, parts[i].level)
                      toTexture:p.texture
               destinationSlice:parts[i].layer
               destinationLevel:parts[i].level
              destinationOrigin:MTLOriginMake(0, 0, 0)];
    p.filled = commands_.pair();
    p.read_late = pending ? commands_.pair() : 0; // else StartLook() can see now what it will read
    on_chip_ += parts.size();
    Use(p);
    return true;
}

// Of a texture that the processor writes: everything at once.
void TextureStore::Fill(Picture &p) {
    p.read_late = 0;
    if (p.used) {
        Spared(p);
        p.texture = NewTexture(p);
        Count(p);
        p.views.clear();
        p.version = ++serials_, remade_++;
        p.used = 0;
    }
    for (uint32_t level = 0; level < p.surface.levels; level++)
        for (uint32_t layer = 0; layer < p.surface.layers; layer++) {
            Upload(p, level, layer);
            p.part(level, layer) = {number_, false};
        }
    StartLook(p);
}

// Of a picture that is about to be drawn: what the game's memory holds there was never this picture,
// unless something writes all of it later.
void TextureStore::Blank(Picture &p) {
    for (Picture::Part &part : p.parts) part = {1, true};
}

void TextureStore::Refresh(Picture &p, bool replaced) {
    Look(p);
    if (Untouched(p)) return;
    // Drawn pictures in the same memory.
    std::vector<Picture *> near;
    for (const DrawnPlace &d : drawn_)
        if (d.address < p.end && d.end > p.address && d.picture != &p) near.push_back(d.picture);
    std::vector<LevelAndLayer> on_chip;
    bool some_pending = false, some_unsent = false;

    if (p.shared) {
        uint64_t oldest = UINT64_MAX;
        for (const Picture::Part &part : p.parts) oldest = std::min(oldest, part.number);
        bool from_drawn = false;
        for (Picture *q : near)
            for (uint32_t level = 0; level < p.surface.levels && !from_drawn; level++)
                for (uint32_t layer = 0; layer < p.surface.layers && !from_drawn; layer++) {
                    const SurfaceLevel &l = p.layout.level[level];
                    uint32_t their_level, their_layer;
                    from_drawn = FindPart(*q, p.address + l.offset + (p.volume() ? 0 : layer * (l.bytes / l.slices)), p, level,
                                          &their_level, &their_layer) &&
                                 q->part(their_level, their_layer).number > std::max<uint64_t>(oldest, 1);
                }
        if (from_drawn) {
            Replace(p, p.surface, p.usage);
        } else {
            const MemoryWrites::Found found = last_.After(p.address, p.address + p.layout.bytes, oldest) ? writes_.Newer(p.address, p.layout.bytes, oldest) : MemoryWrites::Found{};
            if (!oldest || found.number) {
                const bool pending = found.by_gpu && Pending(found.number);
                const bool on_it = pending || (found.by_gpu && p.layout.bytes >= kReadOnChip);
                for (uint32_t level = 0; on_it && level < p.surface.levels; level++)
                    for (uint32_t layer = 0; layer < p.surface.layers; layer++) on_chip.push_back({level, layer});
                if (on_it && UploadOnChip(p, on_chip, Unsent(found.number), pending)) {
                    for (Picture::Part &part : p.parts) part = {number_, false};
                    StartLook(p);
                } else {
                    if (pending) WaitFor(p);
                    Fill(p);
                }
            }
            p.checked = number_;
            return;
        }
    }
    bool uploaded = false;
    for (uint32_t level = 0; level < p.surface.levels; level++)
        for (uint32_t layer = 0; layer < p.surface.layers; layer++) {
            Picture::Part &part = p.part(level, layer);
            const SurfaceLevel &l = p.layout.level[level];
            if (!l.slices) continue;
            const uint64_t bytes = p.volume() ? l.bytes : l.bytes / l.slices;
            const uint64_t start = p.address + l.offset + (p.volume() ? 0 : layer * bytes);
            Picture *best = nullptr;
            uint32_t best_level = 0, best_layer = 0;
            uint64_t newest = part.number;
            for (Picture *q : near) {
                uint32_t their_level, their_layer;
                if (!FindPart(*q, start, p, level, &their_level, &their_layer)) continue;
                const Picture::Part &theirs = q->part(their_level, their_layer);
                if (!theirs.drawn || theirs.number <= newest) continue;
                best = q, best_level = their_level, best_layer = their_layer, newest = theirs.number;
            }
            const MemoryWrites::Found found = last_.After(start, start + bytes, newest) ? writes_.Newer(start, bytes, newest) : MemoryWrites::Found{};
            bool from_memory = !newest || (found.number && !part.drawn && !best);
            if (!from_memory && found.number) {
                // Something else that the game keeps next to a drawn picture shares its pages.
                const uint64_t visible = uint64_t(l.width) * l.height * p.surface.element_bytes *
                                         (p.volume() ? AtLevel(p.surface.depth, level) : 1);
                from_memory = found.bytes >= visible;
                ignored_writes_ += !from_memory;
            }
            if (from_memory && (p.depth || (replaced && found.by_gpu))) {
                // The game used the memory for something else in between, or mapped it anew. Depth only
                // ever comes from drawing.
                part = {std::max<uint64_t>(found.number, 1), true};
            } else if (from_memory) {
                const bool pending = found.by_gpu && Pending(found.number);
                some_pending |= pending, some_unsent |= found.by_gpu && Unsent(found.number);
                if (pending || (found.by_gpu && bytes >= kReadOnChip)) on_chip.push_back({level, layer});
                else Upload(p, level, layer);
                uploaded = true;
                part = {std::max<uint64_t>(found.number, 1), false};
            } else if (best) {
                CopyPart(*best, best_level, best_layer, p, level, layer);
            }
        }
    if (!on_chip.empty() && !UploadOnChip(p, on_chip, some_unsent, some_pending)) {
        if (some_pending) WaitFor(p);
        for (const LevelAndLayer &part : on_chip) Upload(p, part.level, part.layer);
    }
    p.checked = number_;
    if (uploaded) StartLook(p);
}

void TextureStore::Lost(uint64_t pair) {
    uint32_t pictures = 0;
    for (const auto &[address, picture] : pictures_) {
        Picture &p = *picture;
        if (p.filled < pair) continue;
        for (Picture::Part &part : p.parts)
            if (!part.drawn) part = {};
        p.checked = p.filled = 0;
        p.look = {};
        pictures++;
    }
    if (lost_++ < 12) HeatLog("render", "work of the graphics chip was thrown away: %u pictures are filled again", pictures);
}

Picture *TextureStore::Read(const gcn::ImageDescriptor &description, bool written) {
    Surface surface;
    SurfaceLayout layout;
    uint8_t swizzle[4];
    const uint64_t address = description.base_address;
    const MTLPixelFormat format = FormatOf(description, swizzle);
    if (!Describe(description, &surface) || surface.samples > 1 || format == MTLPixelFormatInvalid || !LayOut(surface, &layout)) {
        why_ = "picture of an unknown kind";
        if (++refused_ <= 20)
            HeatLog("render", "picture 0x%llx: %ux%u, format %u/%u, %u samples, tile mode %u is not supported", address,
                    description.width, description.height, description.data_format, description.num_format,
                    description.num_samples, description.tiling_index);
        return nullptr;
    }
    Picture *exact = Find(address, surface, layout, format, false);
    if (!written && surface.levels == 1 && !surface.blocks) {
        // A depth target, or the stencil values of one.
        for (const DrawnPlace &d : drawn_) {
            Picture *q = d.picture;
            if (!q->depth) continue;
            const bool is_depth = q->address == address && q->surface.element_bytes == surface.element_bytes;
            const bool is_stencil = q->stencil_address == address && surface.element_bytes == 1;
            if (!(is_depth || is_stencil) || q->surface.layers < surface.layers || !SamePlace(*q, surface, layout)) continue;
            if (exact && exact->parts[0].number > q->parts[0].number) continue;
            FinishClears(*q);
            Refresh(*q);
            Use(*q);
            return q;
        }
    }
    const MTLTextureUsage usage = MTLTextureUsageShaderRead | (written ? MTLTextureUsageShaderWrite : 0);
    if (!exact) {
        bool shared = !written;
        for (const DrawnPlace &d : drawn_) shared &= d.address >= address + layout.bytes || d.end <= address;
        exact = Add(address, surface, layout, format, usage, false, shared);
        if (!exact) return nullptr;
    }
    Picture &p = *exact;
    MTLTextureUsage wanted = p.usage | usage;
    if (!SameTexels(p.format, format)) wanted |= MTLTextureUsagePixelFormatView;
    if (wanted != p.usage || p.surface.levels < std::min(surface.levels, MostLevels(surface)) ||
        (!p.volume() && p.surface.layers < surface.layers))
        Replace(p, surface, wanted);
    FinishClears(p);
    Refresh(p, written);
    Use(p);
    return &p;
}

bool TextureStore::Update(Picture &p) {
    // Which of two pictures is the newer one is for Read() to say.
    if (!Alone(p) || (p.depth && !p.drawn)) return false;
    if (!p.depth && p.surface.element_bytes == 1 && std::find(stencils_.begin(), stencils_.end(), p.address) != stencils_.end())
        return false;
    if (!p.clears.empty()) FinishClears(p);
    Refresh(p);
    Use(p);
    return true;
}

// Brings a target up to date that is about to be drawn to.
Picture *TextureStore::Again(Picture *p, uint32_t slice, const DepthTarget *depth) {
    Refresh(*p, true);
    // Still nothing in it: begin with black.
    if (p->part(0, slice).number <= 1) {
        Picture::Clear clear;
        clear.layer = slice;
        clear.color = !depth;
        clear.depth = clear.stencil = depth;
        clear.depth_value = depth ? depth->clear_depth : 0;
        clear.stencil_value = depth ? depth->clear_stencil : 0;
        AddClear(*p, clear);
    }
    Use(*p);
    return p;
}

Picture *TextureStore::Target(const ColorTarget &target) {
    KnownTarget &known = known_targets_[(target.address >> 16 ^ target.address >> 21 ^ target.slice) % std::size(known_targets_)];
    if (known.picture && !memcmp(&known.target, &target, sizeof target) &&
        known.version == known.picture->version)
        return Again(known.picture, target.slice, nullptr);
    const Surface surface = SurfaceOf(target);
    SurfaceLayout layout;
    const uint8_t plain[4] = {4, 5, 6, 7};
    const TexelFormat texels = DecodeTexelFormat(target.format, target.number, plain);
    const MTLPixelFormat format = PixelFormat(texels.format, texels.number);
    if (target.samples > 1 || format == MTLPixelFormatInvalid || !LayOut(surface, &layout)) {
        if (++refused_ <= 20)
            HeatLog("render", "target 0x%llx: format %u/%u, %u samples is not supported", target.address, target.format,
                    target.number, target.samples);
        return nullptr;
    }
    constexpr MTLTextureUsage kUsage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    Picture *p = Find(target.address, surface, layout, format, false);
    if (!p) {
        p = Add(target.address, surface, layout, format, kUsage, false, false);
        if (!p) return nullptr;
        Blank(*p);
    }
    MTLTextureUsage wanted = p->usage | kUsage;
    if (!SameTexels(p->format, format)) wanted |= MTLTextureUsagePixelFormatView;
    if (wanted != p->usage || p->shared || p->surface.layers <= target.slice) Replace(*p, surface, wanted);
    Again(p, target.slice, nullptr);
    memcpy(static_cast<void *>(&known.target), &target, sizeof target); // with what lies between its fields
    known.picture = p, known.version = p->version;
    return p;
}

Picture *TextureStore::Target(const DepthTarget &target) {
    const Surface surface = SurfaceOf(target);
    SurfaceLayout layout;
    const uint64_t address = target.address ? target.address : target.stencil_address;
    if (!LayOut(surface, &layout) || (target.bits == 16 && target.has_stencil)) {
        if (++refused_ <= 20) HeatLog("render", "depth target 0x%llx is not supported", address);
        return nullptr;
    }
    const MTLPixelFormat format = target.bits == 16 ? MTLPixelFormatDepth16Unorm : MTLPixelFormatDepth32Float_Stencil8;
    Picture *p = Find(address, surface, layout, format, true);
    if (!p) {
        p = Add(address, surface, layout, format,
                MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, true, false);
        if (!p) return nullptr;
        Blank(*p);
    }
    if (target.stencil_address && target.stencil_address != p->stencil_address) {
        p->stencil_address = target.stencil_address;
        if (std::find(stencils_.begin(), stencils_.end(), p->stencil_address) == stencils_.end()) stencils_.push_back(p->stencil_address);
    }
    if (p->surface.layers <= target.slice) Replace(*p, surface, p->usage);
    return Again(p, target.slice, &target);
}

id<MTLTexture> TextureStore::View(Picture &p, const gcn::ImageDescriptor &description, MTLTextureType type, int level, bool copied) {
    uint8_t swizzle[4];
    MTLPixelFormat format = FormatOf(description, swizzle);
    bool stencil = false;
    if (p.depth) {
        stencil = description.base_address == p.stencil_address && p.stencil_address != p.address;
        format = stencil ? MTLPixelFormatX32_Stencil8 : p.format;
        if (stencil && !(p.usage & MTLTextureUsagePixelFormatView)) Replace(p, p.surface, p.usage | MTLTextureUsagePixelFormatView);
    }
    if (level >= 0)
        for (uint8_t i = 0; i < 4; i++) swizzle[i] = 4 + i;
    const uint32_t first = std::min(level >= 0 ? uint32_t(level) : description.base_level, p.surface.levels - 1);
    uint32_t last = level >= 0 ? first : std::clamp(description.last_level, first, p.surface.levels - 1);
    const uint32_t layer = p.volume() ? 0 : std::min(description.base_array, p.surface.layers - 1);
    const uint32_t layers = p.volume() || type == MTLTextureType2D
                                ? 1 : std::clamp(description.last_array, layer, p.surface.layers - 1) - layer + 1;
    uint32_t packed;
    memcpy(&packed, swizzle, 4);
    if (copied) Copy(p, stencil);
    if (p.volume() != (type == MTLTextureType3D)) {
        why_ = "picture with other dimensions than its program expects";
        return nil;
    }
    if (type == MTLTextureTypeCubeArray && (layers % 6 || p.surface.width != p.surface.height)) {
        why_ = "cube that has not all of its sides";
        return nil;
    }
    if (p.surface.blocks && !SameBlocks(p.format, format)) {
        why_ = "compressed picture in another format";
        if (++unseen_ <= 20) HeatLog("render", "0x%llx: format %lu is asked for as %lu", p.address, (unsigned long)p.format, (unsigned long)format);
        return nil;
    }
    for (const Picture::View &view : p.views)
        if (view.format == format && view.type == type && view.level == first && view.levels == last - first + 1 &&
            view.layer == layer && view.layers == layers && view.swizzle == packed && view.copied == copied)
            return view.texture;
    id<MTLTexture> texture = [(copied ? p.copy : p.texture) newTextureViewWithPixelFormat:format
                                                          textureType:type
                                                               levels:NSMakeRange(first, last - first + 1)
                                                               slices:NSMakeRange(layer, layers)
                                                              swizzle:Swizzle(swizzle)];
    if (!texture) why_ = "picture that Metal gives no view of";
    if (!texture && ++unseen_ <= 20)
        HeatLog("render", "no view of 0x%llx: format %lu as %lu", p.address, (unsigned long)p.format, (unsigned long)format);
    p.views.push_back({format, type, first, last - first + 1, layer, layers, packed, copied, texture});
    return texture;
}

id<MTLTexture> TextureStore::AsDepth(Picture &p, const gcn::ImageDescriptor &description, MTLTextureType type) {
    const MTLPixelFormat format = p.format == MTLPixelFormatR32Float   ? MTLPixelFormatDepth32Float
                                  : p.format == MTLPixelFormatR16Unorm ? MTLPixelFormatDepth16Unorm
                                                                       : MTLPixelFormatInvalid;
    if (p.volume() || format == MTLPixelFormatInvalid) return nil;
    const uint32_t layer = std::min(description.base_array, p.surface.layers - 1);
    const uint64_t newest = Newest(p);
    if (!p.as_depth || p.as_depth_number != newest || p.as_depth.arrayLength != p.surface.layers) {
        FinishClears(p);
        MTLTextureDescriptor *d = [MTLTextureDescriptor new];
        d.textureType = MTLTextureType2DArray;
        d.pixelFormat = format;
        d.width = p.surface.width;
        d.height = p.surface.height;
        d.arrayLength = p.surface.layers;
        d.usage = MTLTextureUsageShaderRead;
        d.storageMode = MTLStorageModePrivate;
        p.as_depth = [device_ newTextureWithDescriptor:d];
        Count(p);
        p.as_depth_view = nil;
        p.as_depth_number = newest;
        // Between formats only through a buffer.
        const NSUInteger row = NSUInteger(p.surface.width) * p.surface.element_bytes, image = row * p.surface.height;
        const Slice slice = commands_.TakePrivate(image * p.surface.layers);
        if (!p.as_depth || !slice.buffer) return nil;
        id<MTLBlitCommandEncoder> blit = commands_.Blit(@"pictures as depth");
        const MTLSize size = SizeAt(p.surface, 0);
        for (uint32_t i = 0; i < p.surface.layers; i++) {
            [blit copyFromTexture:p.texture
                             sourceSlice:i
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:size
                                toBuffer:slice.buffer
                       destinationOffset:slice.offset + i * image
                  destinationBytesPerRow:row
                destinationBytesPerImage:image];
            [blit copyFromBuffer:slice.buffer
                       sourceOffset:slice.offset + i * image
                  sourceBytesPerRow:row
                sourceBytesPerImage:image
                         sourceSize:size
                          toTexture:p.as_depth
                   destinationSlice:i
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
        }
        Use(p);
    }
    if (type == MTLTextureType2DArray) return p.as_depth;
    if (!p.as_depth_view || p.as_depth_view.parentRelativeSlice != layer)
        p.as_depth_view = [p.as_depth newTextureViewWithPixelFormat:format
                                                        textureType:type
                                                             levels:NSMakeRange(0, 1)
                                                             slices:NSMakeRange(layer, 1)];
    return p.as_depth_view;
}

id<MTLTexture> TextureStore::TargetView(Picture &p, MTLPixelFormat format) {
    if (format == p.format) return p.texture;
    for (const Picture::View &view : p.views)
        if (view.format == format && !view.swizzle) return view.texture;
    id<MTLTexture> texture = [p.texture newTextureViewWithPixelFormat:format
                                                          textureType:p.texture.textureType
                                                               levels:NSMakeRange(0, p.surface.levels)
                                                               slices:NSMakeRange(0, p.surface.layers)];
    p.views.push_back({format, p.texture.textureType, 0, 0, 0, 0, 0, false, texture});
    return texture;
}

// The copy stands in for the picture where a program reads it: same kind, all levels and layers.
id<MTLTexture> TextureStore::Copy(Picture &p, bool stencil) {
    const uint64_t newest = Newest(p);
    if (p.copy && (p.depth && !stencil ? p.copy_depth_number : p.copy_number) == newest) return p.copy;
    FinishClears(p);
    id<MTLBlitCommandEncoder> blit = commands_.Blit(@"copies of targets in use");
    if (!p.copy) p.copy = NewTexture(p), Count(p);
    [blit copyFromTexture:p.texture toTexture:p.copy];
    p.copy_number = p.copy_depth_number = newest;
    copies_++;
    Use(p);
    return p.copy;
}

id<MTLTexture> TextureStore::Empty(MTLTextureType type, bool integer, bool depth, bool written) {
    const uint32_t key = uint32_t(type) << 3 | integer << 2 | depth << 1 | written;
    __strong id<MTLTexture> &texture = empty_[key];
    if (texture) return texture;
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = type;
    d.pixelFormat = depth ? MTLPixelFormatDepth32Float : integer ? MTLPixelFormatRGBA32Uint : MTLPixelFormatRGBA8Unorm;
    d.usage = MTLTextureUsageShaderRead | (written ? MTLTextureUsageShaderWrite : 0) | (depth ? MTLTextureUsageRenderTarget : 0);
    d.storageMode = depth ? MTLStorageModePrivate : MTLStorageModeShared;
    texture = [device_ newTextureWithDescriptor:d];
    if (depth) {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        pass.depthAttachment.texture = texture;
        pass.depthAttachment.loadAction = MTLLoadActionClear;
        pass.depthAttachment.storeAction = MTLStoreActionStore;
        pass.depthAttachment.clearDepth = 0;
        commands_.Render(pass, @"empty depth");
        commands_.End();
    } else {
        const uint32_t zero[4] = {};
        for (NSUInteger side = 0; side < (type == MTLTextureTypeCubeArray ? 6 : 1); side++)
            [texture replaceRegion:MTLRegionMake3D(0, 0, 0, 1, 1, 1) mipmapLevel:0 slice:side withBytes:zero bytesPerRow:integer ? 16 : 4 bytesPerImage:0];
    }
    return texture;
}

void TextureStore::Wrote(Picture &p, uint32_t level, uint32_t layer, const ShaderLibrary::Area *area, bool stencil) {
    if (level >= p.surface.levels || (!p.volume() && layer >= p.surface.layers)) return;
    const bool checked = Untouched(p);
    const bool depth_copied = stencil && p.copy && p.copy_depth_number == Newest(p);
    Happened(p.address, p.end);
    Picture::Part &part = p.part(level, layer);
    if (area) {
        if (p.areas.size() >= kMostAreas) p.areas.erase(p.areas.begin(), p.areas.begin() + kMostAreas / 2);
        p.areas.push_back({part.number, number_, area->x, area->y, area->width, area->height});
    }
    part = {number_, true};
    if (depth_copied) p.copy_depth_number = number_;
    p.look.bytes = 0;
    if (checked) p.checked = number_;
    p.written_in = commands_.encoder();
    NoteDrawn(p);
    if (!PlainRows(p.surface) || p.surface.blocks || p.depth || p.volume() || p.surface.samples > 1) return;
    for (const Owed &known : owed_)
        if (known.picture == &p && known.level == level && known.layer == layer) return;
    owed_.push_back({&p, level, layer});
}

void TextureStore::GiveBack() {
    for (const Owed &owed : std::exchange(owed_, {})) {
        Picture &p = *owed.picture;
        const SurfaceLevel &l = p.layout.level[owed.level];
        const uint64_t row = uint64_t(l.pitch) * p.surface.element_bytes, start = l.offset + owed.layer * l.rows * row;
        const uint64_t bytes = l.height * row;
        const GuestBuffers::Place place = guest_.At(p.address + start, bytes);
        if (!place.buffer || place.available < bytes) continue; // the game gave the memory back
        if (guest_.TakeReplaced()) commands_.Order();
        FinishClears(p);
        [commands_.Blit(@"pictures for the game") copyFromTexture:p.texture
                                                       sourceSlice:owed.layer
                                                       sourceLevel:owed.level
                                                      sourceOrigin:MTLOriginMake(0, 0, 0)
                                                        sourceSize:SizeAt(p.surface, owed.level)
                                                          toBuffer:place.buffer
                                                 destinationOffset:place.offset
                                            destinationBytesPerRow:row
                                          destinationBytesPerImage:bytes];
        Use(p);
        given_back_++, given_back_bytes_ += bytes;
        if (!given_sizes_[{l.width, l.height}]++)
            HeatLog("render", "what is drawn to picture 0x%llx (%ux%u, %u bytes each) goes to the game's memory", p.address, l.width, l.height, p.surface.element_bytes);
    }
}

Picture *TextureStore::Packed(const gcn::ImageDescriptor &description, const ShaderLibrary::Area &area) {
    Surface surface;
    SurfaceLayout layout;
    if (!Describe(description, &surface) || surface.blocks || surface.volume || surface.samples > 1 || surface.layers != 1 ||
        description.base_level || description.base_array || !LayOut(surface, &layout))
        return nullptr;
    const SurfaceLevel &plain = layout.level[0];
    if (!area.width || !area.height || area.x >= plain.width || area.y >= plain.height || area.width > plain.width - area.x ||
        area.height > plain.height - area.y)
        return nullptr;
    Picture *found = nullptr;
    for (const DrawnPlace &d : drawn_) {
        if (d.address != description.base_address || !d.picture->surface.blocks) continue;
        const Picture &p = *d.picture;
        const SurfaceLevel &l = p.layout.level[0];
        // One that others need as a plain picture, too, or that is there in two kinds, gets its tiles by way of that.
        if (found || p.unpacked || p.shared || p.volume() || p.surface.layers != 1 || l.offset || plain.offset ||
            p.surface.element_bytes != surface.element_bytes || p.surface.tile_mode != surface.tile_mode || l.pitch != plain.pitch ||
            l.width != plain.width || l.height != plain.height)
            return nullptr;
        found = d.picture;
    }
    if (found) Refresh(*found); // what was written to the plain one before
    return found;
}

id<MTLTexture> TextureStore::Tile(const gcn::ImageDescriptor &description, MTLTextureType type, uint32_t width, uint32_t height) {
    uint8_t swizzle[4];
    const MTLPixelFormat format = FormatOf(description, swizzle);
    if (tile_ && tile_.pixelFormat == format && tile_.textureType == type && tile_.width >= width && tile_.height >= height) return tile_;
    MTLTextureDescriptor *d = [MTLTextureDescriptor new];
    d.textureType = type;
    d.pixelFormat = format;
    d.width = width;
    d.height = height;
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    d.storageMode = MTLStorageModePrivate;
    tile_ = [device_ newTextureWithDescriptor:d];
    tile_.label = @"tile";
    return tile_;
}

void TextureStore::PutTile(id<MTLTexture> tile, Picture &to, const ShaderLibrary::Area &area) {
    // A picture's edge may be in the middle of a block.
    const uint32_t x = area.x * 4, y = area.y * 4;
    const MTLSize size = MTLSizeMake(MIN(area.width * 4, to.surface.width - x), MIN(area.height * 4, to.surface.height - y), 1);
    const NSUInteger row = NSUInteger(area.width) * to.surface.element_bytes, image = row * area.height;
    const Slice slice = commands_.TakePrivate(image);
    id<MTLBlitCommandEncoder> blit = commands_.Blit(@"tiles into compressed pictures");
    [blit copyFromTexture:tile
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(area.width, area.height, 1)
                        toBuffer:slice.buffer
               destinationOffset:slice.offset
          destinationBytesPerRow:row
        destinationBytesPerImage:image];
    [blit copyFromBuffer:slice.buffer
               sourceOffset:slice.offset
          sourceBytesPerRow:row
        sourceBytesPerImage:image
                 sourceSize:size
                  toTexture:to.texture
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:MTLOriginMake(x, y, 0)];
    packed_++;
    copied_bytes_ += image;
    Wrote(to, 0, 0);
    Use(to);
}

void TextureStore::MemoryChanged(uint64_t address, uint64_t bytes, bool by_gpu) {
    Happened(address, address + bytes);
    writes_.Add(address, bytes, number_, by_gpu);
    if (!by_gpu) return;
    if (encoded_.empty() || encoded_.back().first != commands_.pair()) encoded_.emplace_back(commands_.pair(), number_);
    else encoded_.back().second = number_;
}

void TextureStore::MemoryMapped(uint64_t address, uint64_t bytes) {
    MemoryChanged(address, bytes, false);
    films_changed_ |= std::erase_if(films_, [&](const auto &film) {
        return film.first < address + bytes && film.first + film.second.bytes > address;
    }) != 0;
    if (films_changed_) early_ = nullptr;
}

void TextureStore::AddClear(Picture &p, const Picture::Clear &clear) {
    Picture::Clear *into = nullptr;
    for (Picture::Clear &known : p.clears)
        if (known.level == clear.level && known.layer == clear.layer) into = &known;
    if (!into) {
        p.clears.push_back(clear);
    } else {
        if (clear.color) into->color = true, memcpy(into->rgba, clear.rgba, sizeof clear.rgba);
        if (clear.depth) into->depth = true, into->depth_value = clear.depth_value;
        if (clear.stencil) into->stencil = true, into->stencil_value = clear.stencil_value;
    }
    Wrote(p, clear.level, clear.layer, nullptr, p.depth && !clear.depth);
    p.written_in = 0;
    clears_++;
}

bool TextureStore::TakeClear(Picture &p, uint32_t layer, Picture::Clear *clear) {
    for (size_t i = 0; i < p.clears.size(); i++) {
        if (p.clears[i].level || p.clears[i].layer != layer) continue;
        *clear = p.clears[i];
        p.clears.erase(p.clears.begin() + ptrdiff_t(i));
        return true;
    }
    return false;
}

void TextureStore::FinishClears(Picture &p) {
    for (const Picture::Clear &clear : p.clears) {
        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
        const auto attach = [&](MTLRenderPassAttachmentDescriptor *to, bool cleared) {
            to.texture = p.texture;
            to.level = clear.level;
            to.slice = clear.layer;
            to.loadAction = cleared ? MTLLoadActionClear : MTLLoadActionLoad;
            to.storeAction = MTLStoreActionStore;
        };
        if (p.depth) {
            attach(pass.depthAttachment, clear.depth);
            pass.depthAttachment.clearDepth = clear.depth_value;
            if (p.format == MTLPixelFormatDepth32Float_Stencil8) {
                attach(pass.stencilAttachment, clear.stencil);
                pass.stencilAttachment.clearStencil = clear.stencil_value;
            }
        } else {
            attach(pass.colorAttachments[0], true);
            pass.colorAttachments[0].clearColor = MTLClearColorMake(clear.rgba[0], clear.rgba[1], clear.rgba[2], clear.rgba[3]);
        }
        commands_.Render(pass, @"clear");
        commands_.End();
        Use(p);
    }
    p.clears.clear();
}

Picture *TextureStore::Drawn(uint64_t address) {
    Picture *found = nullptr;
    uint64_t newest = 0;
    // Of a compressed picture and its plain form, which the game draws, both can be the newest.
    for (const DrawnPlace &d : drawn_) {
        if (d.address != address) continue;
        Picture *p = d.picture;
        if (const uint64_t number = p->parts[0].number;
            number && (number > newest || (number == newest && found->surface.blocks && !p->surface.blocks)))
            found = p, newest = number;
    }
    return found;
}

Picture *TextureStore::DrawnIn(uint64_t address, uint64_t bytes) {
    for (const DrawnPlace &d : drawn_)
        if (d.address < address + bytes && d.end > address && !writes_.Newer(address, bytes, d.picture->parts[0].number).number)
            return d.picture;
    return nullptr;
}

std::vector<Picture *> TextureStore::DrawnSince(uint64_t number) {
    std::vector<Picture *> all;
    for (const DrawnPlace &d : drawn_)
        if (d.picture->parts[0].drawn && d.picture->parts[0].number > number && d.picture->clears.empty()) all.push_back(d.picture);
    std::sort(all.begin(), all.end(), [](const Picture *a, const Picture *b) { return a->parts[0].number < b->parts[0].number; });
    return all;
}

void TextureStore::Forget(Picture *picture) {
    bytes_ -= picture->bytes;
    std::erase_if(drawn_, [&](const DrawnPlace &d) { return d.picture == picture; });
    std::erase_if(owed_, [&](const Owed &o) { return o.picture == picture; });
    // Not those that programs write to: nothing makes such a picture black at first.
    if (picture->drawn && !picture->shared && picture->texture && !(picture->usage & MTLTextureUsageShaderWrite)) {
        spare_bytes_ += picture->texture.allocatedSize;
        spare_.push_back({KindOf(*picture), picture->texture, picture->used, present_});
    }
    if (!picture->drawn && picture->shared) Spared(*picture);
    const uint64_t address = picture->address;
    const auto range = pictures_.equal_range(address);
    for (auto at = range.first; at != range.second; ++at)
        if (at->second.get() == picture) {
            *picture = {};
            picture->version = ++serials_;
            unused_.push_back(std::move(at->second));
            pictures_.erase(at);
            break;
        }
    NeighboursChanged(address);
}

void TextureStore::Presented() {
    present_++;
    NoteDone();
    ChangeIcons();
    // iOS closes the app at its limit, whatever we planned with.
    uint64_t budget = kBudget;
    const uint64_t left = os_proc_available_memory();
    if (left < kLeaveFree) budget = std::max(bytes_ - std::min(bytes_, kLeaveFree - left), kAtLeast);
    else budget = std::min(budget, bytes_ + left - kLeaveFree);
    budget = std::min(budget, kBudget);
    const bool short_of_memory = left < kLeaveFree;
    std::vector<Picture *> pictures;
    std::vector<KeptPicture> kept;
    const auto keep = [&](Picture &p) {
        KeptPicture k{p.address, p.end, p.bytes, 0, present_ - p.present, p.drawn, false};
        if (p.drawn) {
            for (const Picture::Part &part : p.parts) k.newest = std::max(k.newest, part.number);
            if (k.unused > PictureBudget::kDead) k.replaced = writes_.Newer(p.address, p.end - p.address, k.newest).bytes >= p.end - p.address;
        }
        pictures.push_back(&p), kept.push_back(k);
    };
    // There are thousands of copies of memory, so they are not looked at each time.
    const bool sweep = present_ % kSweepEach == 0;
    if (bytes_ > budget || sweep)
        for (const auto &[address, picture] : pictures_) keep(*picture);
    else
        for (const DrawnPlace &d : drawn_) keep(*d.picture);
    if (sweep) {
        const std::vector<size_t> gone = PictureBudget::Replaced(kept);
        for (size_t i : gone) Forget(pictures[i]);
        replaced_copies_ += gone.size();
        for (size_t n = gone.size(); n-- > 0;) { // the largest index first
            kept[gone[n]] = kept.back(), kept.pop_back();
            pictures[gone[n]] = pictures.back(), pictures.pop_back();
        }
    }
    for (size_t i : PictureBudget::ToForget(kept, bytes_, budget, short_of_memory)) {
        (kept[i].drawn ? forgotten_drawn_ : forgotten_)++;
        Forget(pictures[i]);
    }
    DropSpares(short_of_memory ? 0 : kSpareBytes, kSpareUnused);
    films_changed_ |= std::erase_if(films_, [&](const auto &film) { return present_ - film.second.present > kFilmUnused; }) != 0;
    if (present_ % kPruneEach == 0) {
        std::vector<std::pair<uint64_t, uint64_t>> ranges;
        for (const auto &[address, picture] : pictures_) ranges.emplace_back(picture->address, picture->end);
        writes_.Prune(std::move(ranges), encoded_.empty() ? number_ : finished_);
    }
    if (bytes_ >= say_at_) {
        LogUse();
        say_at_ = (bytes_ / kSayEach + 1) * kSayEach;
    }
}

void TextureStore::LogUse() const {
    uint64_t drawn_bytes = 0;
    for (const DrawnPlace &d : drawn_) drawn_bytes += d.picture->bytes;
    HeatLog("render",
            "textures: %zu with %llu MiB, %zu of them drawn (%llu MiB); %llu uploads (%llu MiB), %llu copies (%llu MiB, %llu of only the "
            "tiles that changed), %llu tiles put in place, %llu replaced, "
            "%llu clears, %llu waits, %llu partial writes ignored, %u refused, "
            "%llu changed by the game (%llu MiB compared), %llu given up as their memory has another, %llu and %llu drawn for want of room, %llu read on the graphics chip (%llu of them once more), %llu textures "
            "used again (%llu MiB wait for that), %zu films (%llu pictures were overwritten before we came to them), %zu writes known, %llu given to the game (%llu KiB)",
            pictures_.size(), bytes_ >> 20, drawn_.size(), drawn_bytes >> 20, uploads_, upload_bytes_ >> 20, copies_,
            copied_bytes_ >> 20, tiles_, packed_, replaced_,
            clears_, waits_, ignored_writes_, refused_, changes_, looked_bytes_ >> 20, replaced_copies_, forgotten_, forgotten_drawn_,
            on_chip_, unsure_, reused_, (spare_bytes_ + spare_copy_bytes_) >> 20, films_.size(), early_saved_, writes_.size(), given_back_, given_back_bytes_ >> 10);
}

} // namespace gpu
