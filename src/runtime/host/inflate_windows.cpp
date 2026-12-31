// Raw deflate for the test host; iOS brings its own (host_apple.cpp).
#include "host.h"

#include <cstring>

namespace host {
namespace {

struct Bits {
    const uint8_t *at, *end;
    uint64_t held = 0;
    int count = 0, missing = 0;

    void Fill() {
        while (count <= 56) {
            if (at < end) held |= uint64_t(*at++) << count;
            else missing += 8;
            count += 8;
        }
    }
    uint32_t Take(int n) {
        Fill();
        const auto value = uint32_t(held & ((1ull << n) - 1));
        held >>= n, count -= n;
        return value;
    }
    bool Over() const { return missing > count; }
};

struct Codes {
    uint16_t counts[16], symbols[288];

    void Make(const uint8_t *lengths, int n) {
        memset(counts, 0, sizeof counts);
        for (int i = 0; i < n; i++) counts[lengths[i]]++;
        counts[0] = 0;
        uint16_t starts[16] = {};
        for (int i = 1; i < 15; i++) starts[i + 1] = uint16_t(starts[i] + counts[i]);
        for (int i = 0; i < n; i++)
            if (lengths[i]) symbols[starts[lengths[i]]++] = uint16_t(i);
    }
    int Next(Bits &bits) const {
        bits.Fill();
        int code = 0, first = 0, index = 0;
        for (int length = 1; length < 16; length++) {
            code |= int(bits.held & 1);
            bits.held >>= 1, bits.count--;
            if (code - counts[length] < first) return symbols[index + code - first];
            index += counts[length], first = (first + counts[length]) << 1, code <<= 1;
        }
        return -1;
    }
};

} // namespace

bool Inflate(const void *from, size_t bytes, void *to, size_t to_bytes) {
    static constexpr uint16_t kLength[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint16_t kDistance[] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kOrder[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    Bits bits{static_cast<const uint8_t *>(from), static_cast<const uint8_t *>(from) + bytes};
    auto *out = static_cast<uint8_t *>(to);
    size_t at = 0;
    for (bool last = false; !last;) {
        last = bits.Take(1);
        const uint32_t kind = bits.Take(2);
        if (kind == 3) return false;
        if (kind == 0) {
            bits.Take(bits.count & 7);
            const uint32_t length = bits.Take(16);
            if ((length ^ bits.Take(16)) != 0xFFFF || at + length > to_bytes) return false;
            for (uint32_t i = 0; i < length; i++) out[at++] = uint8_t(bits.Take(8));
            if (bits.Over()) return false;
            continue;
        }
        uint8_t lengths[320] = {};
        int literals = 288, distances = 30;
        if (kind == 1) {
            for (int i = 0; i < 288; i++) lengths[i] = uint8_t(i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8);
            memset(lengths + 288, 5, 30);
        } else {
            literals = int(bits.Take(5)) + 257, distances = int(bits.Take(5)) + 1;
            const int count = int(bits.Take(4)) + 4;
            uint8_t small[19] = {};
            for (int i = 0; i < count; i++) small[kOrder[i]] = uint8_t(bits.Take(3));
            Codes codes;
            codes.Make(small, 19);
            for (int i = 0; i < literals + distances;) {
                const int symbol = codes.Next(bits);
                if (symbol < 0 || bits.Over()) return false;
                if (symbol < 16) {
                    lengths[i++] = uint8_t(symbol);
                    continue;
                }
                const uint8_t value = symbol == 16 && i ? lengths[i - 1] : 0;
                const int times = symbol == 16 ? 3 + int(bits.Take(2)) : symbol == 17 ? 3 + int(bits.Take(3)) : 11 + int(bits.Take(7));
                if (i + times > literals + distances) return false;
                memset(lengths + i, value, size_t(times));
                i += times;
            }
        }
        Codes literal, distance;
        literal.Make(lengths, literals);
        distance.Make(lengths + literals, distances);
        for (;;) {
            const int symbol = literal.Next(bits);
            if (symbol < 0 || symbol > 285 || bits.Over()) return false;
            if (symbol == 256) break;
            if (symbol < 256) {
                if (at == to_bytes) return false;
                out[at++] = uint8_t(symbol);
                continue;
            }
            const int s = symbol - 257;
            const size_t length = kLength[s] + bits.Take(s < 8 || s == 28 ? 0 : (s - 4) >> 2);
            const int d = distance.Next(bits);
            if (d < 0 || d > 29) return false;
            const size_t back = kDistance[d] + bits.Take(d < 4 ? 0 : (d - 2) >> 1);
            if (back > at || at + length > to_bytes) return false;
            for (size_t i = 0; i < length; i++, at++) out[at] = out[at - back];
        }
    }
    return at == to_bytes;
}

} // namespace host
