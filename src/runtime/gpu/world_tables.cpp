#include "world_tables.h"

#include <cmath>
#include <cstring>
#include <numbers>

namespace gpu {
namespace {

constexpr uint32_t kGroup = 64; // pixels in a row that a group makes

// A weight is 14 bits, from -1 to 1. 0 lies between two of them: one of each cancels out.
constexpr uint32_t kOne = 0x3FFF, kBelowZero = 0x1FFF, kAboveZero = 0x2000;

uint32_t Weight(double value) { return uint32_t(std::lround((value + 1) * 0.5 * kOne)); }

double Lanczos(double x) {
    if (std::abs(x) >= 2) return 0;
    if (std::abs(x) < 1e-9) return 1;
    x *= std::numbers::pi;
    return 2 * std::sin(x) * std::sin(x / 2) / (x * x);
}

// The four pixels of `size` that make pixel `i` of `to`: the first one, and the weights of three. The
// fourth gets what is left of 1.
struct Taps {
    int32_t first;
    uint32_t weights[3];
    Taps(uint32_t i, uint32_t size, uint32_t to) {
        const double at = (i + 0.5) * size / to - 0.5, pixel = std::floor(at + 1e-6);
        first = int32_t(pixel) - 1;
        if (std::abs(at - pixel) < 1e-6) { // in the middle of one
            weights[0] = kBelowZero, weights[1] = kOne, weights[2] = kAboveZero;
            return;
        }
        double sum = 0;
        for (int n = 0; n < 4; n++) sum += Lanczos(at - (first + n));
        for (int n = 0; n < 3; n++) weights[n] = Weight(Lanczos(at - (first + n)) / sum);
    }
    void Put(std::vector<uint32_t> *table, int32_t from) const {
        table->push_back(weights[0] | weights[1] << 14);
        table->push_back((uint32_t(first - from) & 0xFFFF) | weights[2] << 16);
    }
};

} // namespace

bool NumbersFor(const WorldScaling &s, uint64_t place_bytes, FrameNumbers *numbers) {
    const uint32_t *c = s.constant_words;
    if (s.constant_count < 26 || c[17] & 1) return false;
    memcpy(numbers, c + 12, 12);
    numbers->across = c[16], numbers->has_menus = c[17] & 8, numbers->places = uint32_t(place_bytes / 4);
    return true;
}

WorldTables TablesFor(const WorldScaling &s, uint32_t width, uint32_t height) {
    WorldTables t;
    for (uint32_t x = 0; x < s.to_width; x += kGroup) {
        // The columns that a group reads; its weights count from the first of them.
        const int32_t first = Taps(x, width, s.to_width).first;
        t.columns.push_back(uint32_t(first));
        t.columns.push_back(uint32_t(Taps(x + kGroup - 1, width, s.to_width).first + 3));
        for (uint32_t i = x; i < x + kGroup && i < s.to_width; i++) Taps(i, width, s.to_width).Put(&t.weights, first);
    }
    for (uint32_t y = 0; y < s.to_height; y++) Taps(y, height, s.to_height).Put(&t.rows, 0);
    t.constants.assign(s.constant_words, s.constant_words + s.constant_count);
    const float w = float(width), h = float(height);
    // Its size, a pixel, where the third and fourth rows are, half a pixel.
    const float values[8] = {w, h, 1 / w, 1 / h, 2 / h, 3 / h, 0.5f / w, 0.5f / h};
    memcpy(t.constants.data(), values, sizeof values);
    return t;
}

} // namespace gpu
