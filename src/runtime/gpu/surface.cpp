#include "surface.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace gpu {
namespace {

constexpr uint32_t kPipes = 8, kPipeBytes = 256; // consecutive bytes in one pipe
constexpr uint32_t kRowBytes = 1024;             // of the memory chips; no tile is split coarser

enum class Order { kDepth, kDisplay, kThin, kThick };       // of the pixels within a tile
enum class Tiling { kRows, kSmall, kSpread, kSpreadVolume }; // kSpreadVolume: pipes turn with the depth

struct TileMode {
    Order order;
    Tiling tiling;
    uint32_t thickness;  // slices in one tile
    uint32_t split;      // depth: most bytes of a tile in one place
    bool partial;        // for textures that are only partly in memory
    bool narrow_pipes;   // the pipes repeat after 8 rows instead of 16
};

bool Decode(uint32_t mode, TileMode *out) {
    constexpr Order Z = Order::kDepth, D = Order::kDisplay, T = Order::kThin, K = Order::kThick;
    constexpr Tiling R = Tiling::kRows, S = Tiling::kSmall, P = Tiling::kSpread, V = Tiling::kSpreadVolume;
    static constexpr TileMode kModes[] = {
        {Z, P, 1, 64, false, false},  {Z, P, 1, 128, false, false}, {Z, P, 1, 256, false, false},
        {Z, P, 1, 512, false, false}, {Z, P, 1, 1024, false, false}, {Z, S, 1, 64, false, false},
        {Z, P, 1, 256, true, false},  {Z, P, 1, 1024, true, false},
        {D, R, 1, 0, false, false},   {D, S, 1, 0, false, false},   {D, P, 1, 0, false, false},
        {D, P, 1, 0, true, true},     {D, P, 1, 0, true, false},
        {T, S, 1, 0, false, false},   {T, P, 1, 0, false, false},   {T, V, 1, 0, false, true},
        {T, P, 1, 0, true, true},     {T, P, 1, 0, true, false},    {T, V, 1, 0, true, false},
        {K, S, 4, 0, false, false},   {K, P, 4, 0, false, false},   {K, V, 4, 0, false, true},
        {K, P, 4, 0, true, true},     {K, P, 4, 0, true, false},    {K, V, 4, 0, true, true},
        {K, P, 8, 0, false, false},   {K, V, 8, 0, false, true},
    };
    if (mode < std::size(kModes)) *out = kModes[mode];
    else if (mode == 31) *out = kModes[8];
    else return false;
    return true;
}

// The arrangement of banks for a tile of so many bytes. A large tile is `width` by `height` tiles of
// 8x8 and holds one tile of every pipe and bank (`stacked` of them).
struct Banks {
    uint32_t split;            // bytes of a tile in one place
    uint32_t banks, stacked;
    uint32_t width, height;
};

Banks BanksFor(const TileMode &mode, uint32_t element_bytes, uint32_t samples) {
    const uint32_t tile = 64 * mode.thickness * element_bytes;
    Banks b;
    b.split = std::min(kRowBytes, mode.order == Order::kDepth ? mode.split : std::max(256u, 2 * tile));
    const uint32_t size = std::bit_width(std::min(b.split, samples * tile) / 64) - 1; // 0: 64 bytes ... 4: 1024
    static constexpr uint8_t kStacked[5] = {4, 2, 1, 1, 1}, kAcross[5] = {4, 2, 2, 2, 1};
    // Partial textures keep every large tile at 64 KiB.
    static constexpr uint8_t kStackedPartial[5] = {8, 4, 2, 1, 1}, kAcrossPartial[5] = {4, 4, 2, 2, 1};
    b.banks = size == 4 ? 8 : 16;
    b.stacked = mode.partial ? kStackedPartial[size] : kStacked[size];
    const uint32_t across = mode.partial ? kAcrossPartial[size] : kAcross[size];
    b.width = kPipes * across;
    b.height = b.banks * b.stacked / across;
    return b;
}

uint32_t Up(uint32_t value, uint32_t to) { return (value + to - 1) / to * to; }

uint32_t Bit(uint32_t value, uint32_t bit) { return value >> bit & 1; }

// Number of a pixel within its tile.
uint32_t PixelNumber(Order order, uint32_t element_bytes, uint32_t thickness, uint32_t x, uint32_t y, uint32_t z) {
    const uint32_t x0 = Bit(x, 0), x1 = Bit(x, 1), x2 = Bit(x, 2), y0 = Bit(y, 0), y1 = Bit(y, 1), y2 = Bit(y, 2);
    const auto number = [](auto... bit) {
        uint32_t value = 0, shift = 0;
        ((value |= bit << shift++), ...);
        return value;
    };
    if (order == Order::kDisplay) {
        switch (element_bytes) {
            case 1: return number(x0, x1, x2, y1, y0, y2);
            case 2: return number(x0, x1, x2, y0, y1, y2);
            case 4: return number(x0, x1, y0, x2, y1, y2);
            case 8: return number(x0, y0, x1, x2, y1, y2);
            default: return number(x0, y0, x1, y1, x2, y2);
        }
    }
    if (order != Order::kThick) return number(x0, y0, x1, y1, x2, y2);
    const uint32_t z0 = Bit(z, 0), z1 = Bit(z, 1), z2 = thickness == 8 ? Bit(z, 2) : 0;
    switch (element_bytes) {
        case 1:
        case 2: return number(x0, y0, x1, y1, z0, z1, x2, y2, z2);
        case 4: return number(x0, y0, x1, z0, y1, z1, x2, y2, z2);
        default: return number(x0, y0, z0, x1, y1, z1, x2, y2, z2);
    }
}

// Pipe (3 bits) and bank (4 bits above) of the tile in column x and row y.
uint32_t PipeAndBank(const TileMode &mode, const Banks &banks, uint32_t x, uint32_t y) {
    if (mode.partial) x %= banks.width, y %= banks.height;
    const uint32_t x0 = Bit(x, 0), x1 = Bit(x, 1), x2 = Bit(x, 2), y0 = Bit(y, 0), y1 = Bit(y, 1), y2 = Bit(y, 2);
    const uint32_t pipe = mode.narrow_pipes ? (x1 ^ y0 ^ x2) | (x0 ^ y1) << 1 | (x2 ^ y2) << 2
                                            : (x0 ^ y0 ^ x1) | (x1 ^ y1) << 1 | (x2 ^ y2) << 2;
    const uint32_t c = x / kPipes, r = y / banks.stacked;
    const uint32_t bank = banks.banks == 8
        ? (Bit(c, 0) ^ Bit(r, 2)) | (Bit(c, 1) ^ Bit(r, 1) ^ Bit(r, 2)) << 1 | (Bit(c, 2) ^ Bit(r, 0)) << 2
        : (Bit(c, 0) ^ Bit(r, 3)) | (Bit(c, 1) ^ Bit(r, 2) ^ Bit(r, 3)) << 1 | (Bit(c, 2) ^ Bit(r, 1)) << 2 |
              (Bit(c, 3) ^ Bit(r, 0)) << 3;
    return pipe | bank << 3;
}

template <uint32_t kBytes>
void CopyTile(const uint8_t *const pieces[], const uint16_t *order, uint8_t *out, size_t row_bytes, uint32_t width,
              uint32_t height) {
    for (uint32_t y = 0; y < height; y++, out += row_bytes)
        for (uint32_t x = 0; x < width; x++) {
            const uint32_t at = order[y * 8 + x];
            memcpy(out + x * kBytes, pieces[at / kPipeBytes] + at % kPipeBytes, kBytes);
        }
}

constexpr uint32_t kMostPieces = 64 * 8 * 16 / kPipeBytes; // of a tile

// Calls visit(column, row, at, count, bytes) for each tile that the picture reaches: where its `count`
// pieces of `bytes` each begin. `order`: the byte in the tile of each of its 64 elements.
template <typename Visit>
bool EachTile(const Surface &s, const TileMode &mode, const SurfaceLevel &level, uint32_t slice, uint16_t order[64], Visit visit) {
    const uint32_t size = s.element_bytes;
    if (!std::has_single_bit(size)) return false;
    const uint32_t thickness = level.spread ? mode.thickness : std::min(mode.thickness, 4u);
    const uint32_t tile_bytes = 64 * thickness * size;
    const Banks banks = BanksFor(mode, size, 1);
    if (level.spread && thickness == 1 && tile_bytes > banks.split) return false;

    for (uint32_t i = 0; i < 64; i++)
        order[i] = uint16_t(PixelNumber(mode.order, size, thickness, i % 8, i / 8, slice) * size);

    const uint32_t stack = slice / thickness;
    // Later slices start at another bank, those of volumes at another pipe too.
    uint32_t turn = 0;
    if (level.spread && !mode.partial) {
        const uint32_t steps = (kPipes / 2 - 1) * stack;
        turn = mode.tiling == Tiling::kSpreadVolume ? steps % kPipes | steps / kPipes % banks.banks << 3
                                                    : (banks.banks / 2 - 1) * stack % banks.banks << 3;
    }
    const uint64_t slice_bytes = uint64_t(level.pitch) * level.rows * thickness * size;
    for (uint32_t row = 0; row * 8 < level.height; row++) {
        for (uint32_t column = 0; column * 8 < level.width; column++) {
            uint64_t pieces[kMostPieces];
            uint64_t at;
            uint32_t place = 0, count = 0;
            if (level.spread) {
                // Byte in one pipe and bank, if that were all the memory there is.
                const uint64_t large = uint64_t(row / banks.height) * (level.pitch / 8 / banks.width) + column / banks.width;
                at = slice_bytes / (kPipes * banks.banks) * stack +
                     (large * banks.stacked + row % banks.stacked) * tile_bytes;
                place = PipeAndBank(mode, banks, column, row) ^ turn;
            } else {
                at = slice_bytes * stack + (uint64_t(row) * (level.pitch / 8) + column) * tile_bytes;
            }
            const uint32_t first = uint32_t(at % kPipeBytes);
            for (; count * kPipeBytes < tile_bytes; count++) {
                const uint64_t piece = at / kPipeBytes + count;
                pieces[count] = level.offset + first +
                    (level.spread ? (piece * (kPipes * banks.banks) | place) : piece) * kPipeBytes;
            }
            visit(column, row, pieces, count, std::min(tile_bytes, kPipeBytes));
        }
    }
    return true;
}

} // namespace

uint32_t ElementBytes(uint32_t data_format, bool *blocks) {
    *blocks = data_format >= 35 && data_format <= 41;
    switch (data_format) {
        case 1: return 1;
        case 2: case 3: case 16: case 17: case 18: case 19: case 32: case 33: return 2;
        case 4: case 5: case 6: case 7: case 8: case 9: case 10: case 20: case 21: case 34: return 4;
        case 11: case 12: case 22: case 35: case 38: return 8;
        case 13: return 12;
        case 14: case 36: case 37: case 39: case 40: case 41: return 16;
        default: return 0;
    }
}

bool LayOut(const Surface &s, SurfaceLayout *layout) {
    TileMode mode;
    *layout = {};
    if (!Decode(s.tile_mode, &mode) || !s.levels || s.levels > kMostLevels || !s.element_bytes ||
        s.element_bytes > 16 || !std::has_single_bit(s.samples) || s.samples > 8 || !s.width || !s.height ||
        !s.depth || !s.pitch || !s.layers)
        return false;
    // 12-byte elements exist only in plain rows; the chip sizes their tiles as for 8 bytes.
    const Banks banks = BanksFor(mode, std::bit_floor(s.element_bytes), s.samples);
    const uint32_t bytes = s.element_bytes * s.samples;
    layout->levels = s.levels;
    for (uint32_t i = 0; i < s.levels; i++) {
        SurfaceLevel &level = layout->level[i];
        const auto elements = [&](uint32_t pixels) {
            return std::max(1u, s.blocks ? ((pixels >> i) + 3) / 4 : pixels >> i);
        };
        level.width = std::max(1u, s.blocks ? (std::max(1u, s.width >> i) + 3) / 4 : s.width >> i);
        level.height = std::max(1u, s.blocks ? (std::max(1u, s.height >> i) + 3) / 4 : s.height >> i);
        uint32_t pitch = elements(s.pitch), rows = elements(s.height), depth = std::max(1u, s.depth >> i);
        if (s.power_of_two) pitch = std::bit_ceil(pitch), rows = std::bit_ceil(rows), depth = std::bit_ceil(depth);

        uint32_t thickness = 1;
        const bool spreads = mode.tiling == Tiling::kSpread || mode.tiling == Tiling::kSpreadVolume;
        level.spread = spreads && (i == 0 || (pitch >= banks.width * 8 && rows >= banks.height * 8));
        if (level.spread) {
            thickness = mode.thickness;
            pitch = Up(pitch, banks.width * 8);
            rows = Up(rows, banks.height * 8);
        } else if (mode.tiling == Tiling::kRows) {
            // Mode 31 has no padding at all. Otherwise rows of 64 bytes, and slices of 256.
            if (s.tile_mode != 31) {
                const uint32_t step = std::max(8u, 64 / s.element_bytes);
                pitch = Up(pitch, step);
                while (uint64_t(pitch) * rows * s.samples % std::max(64u, 256 / s.element_bytes)) pitch += step;
            }
        } else {
            thickness = std::min(mode.thickness, 4u);
            pitch = Up(pitch, 8);
            rows = Up(rows, 8);
            while (uint64_t(pitch) * rows * bytes * thickness % kPipeBytes) pitch += 8;
        }
        level.pitch = pitch;
        level.rows = rows;
        level.slices = Up(depth * s.layers, thickness);
        level.offset = layout->bytes;
        level.bytes = uint64_t(pitch) * rows * bytes * level.slices;
        layout->bytes += level.bytes;
    }
    return true;
}

bool ReadLevel(const Surface &s, const SurfaceLayout &layout, uint32_t index, uint32_t slice, const uint8_t *memory,
               uint64_t memory_bytes, uint8_t *out, size_t row_bytes) {
    TileMode mode;
    if (index >= layout.levels || slice >= layout.level[index].slices || s.samples != 1 || !Decode(s.tile_mode, &mode))
        return false;
    const SurfaceLevel &level = layout.level[index];
    const uint32_t size = s.element_bytes;
    if (mode.tiling == Tiling::kRows) {
        const uint64_t row = uint64_t(level.pitch) * size, used = uint64_t(level.width) * size;
        uint64_t at = level.offset + uint64_t(slice) * level.rows * row;
        for (uint32_t y = 0; y < level.height; y++, at += row, out += row_bytes) {
            const uint64_t there = at >= memory_bytes ? 0 : std::min(used, memory_bytes - at);
            memcpy(out, memory + at, there);
            memset(out + there, 0, used - there);
        }
        return true;
    }
    uint16_t order[64];
    const auto copy = size == 1 ? CopyTile<1> : size == 2 ? CopyTile<2> : size == 4 ? CopyTile<4>
                    : size == 8 ? CopyTile<8> : CopyTile<16>;
    static const uint8_t kNothing[kPipeBytes] = {};
    return EachTile(s, mode, level, slice, order, [&](uint32_t column, uint32_t row, const uint64_t *at, uint32_t count, uint32_t bytes) {
        const uint8_t *pieces[kMostPieces];
        for (uint32_t i = 0; i < count; i++) pieces[i] = at[i] + bytes <= memory_bytes ? memory + at[i] : kNothing;
        copy(pieces, order, out + uint64_t(row) * 8 * row_bytes + uint64_t(column) * 8 * size, row_bytes,
             std::min(8u, level.width - column * 8), std::min(8u, level.height - row * 8));
    });
}

size_t TilePieces(const Surface &s, const SurfaceLayout &layout, uint32_t index) {
    const SurfaceLevel &level = layout.level[index];
    return size_t((level.width + 7) / 8) * ((level.height + 7) / 8) * ((64 * s.element_bytes + kPipeBytes - 1) / kPipeBytes);
}

bool FindTiles(const Surface &s, const SurfaceLayout &layout, uint32_t index, uint32_t slice, uint64_t memory_bytes,
               TileTable *table, uint32_t *piece, size_t most_pieces) {
    TileMode mode;
    if (index >= layout.levels || slice >= layout.level[index].slices || s.samples != 1 || !Decode(s.tile_mode, &mode) ||
        mode.tiling == Tiling::kRows || mode.thickness != 1 || layout.bytes > UINT32_MAX || TilePieces(s, layout, index) > most_pieces)
        return false;
    const SurfaceLevel &level = layout.level[index];
    table->across = (level.width + 7) / 8;
    table->pieces = (64 * s.element_bytes + kPipeBytes - 1) / kPipeBytes;
    return EachTile(s, mode, level, slice, table->order, [&](uint32_t, uint32_t, const uint64_t *at, uint32_t count, uint32_t bytes) {
        for (uint32_t i = 0; i < count; i++) *piece++ = at[i] + bytes <= memory_bytes ? uint32_t(at[i]) : TileTable::kNoPiece;
    });
}

} // namespace gpu
