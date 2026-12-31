#include "crypto.h"

#include <bit>
#include <cstring>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#else
#include <wmmintrin.h>
#endif

namespace content {
namespace {

// The constants of both come from the definitions: nothing to mistype.
constexpr uint8_t Times2(uint8_t a) { return uint8_t(a << 1 ^ (a & 0x80 ? 0x1B : 0)); }

constexpr std::array<uint8_t, 256> kSubstitute = [] {
    std::array<uint8_t, 256> box{};
    uint8_t p = 1, q = 1; // q is always p's inverse
    do {
        p = uint8_t(p ^ Times2(p));
        q = uint8_t(q ^ q << 1), q = uint8_t(q ^ q << 2), q = uint8_t(q ^ q << 4);
        if (q & 0x80) q ^= 0x09;
        box[p] = uint8_t(q ^ std::rotl(q, 1) ^ std::rotl(q, 2) ^ std::rotl(q, 3) ^ std::rotl(q, 4) ^ 0x63);
    } while (p != 1);
    box[0] = 0x63;
    return box;
}();
static_assert(kSubstitute[0x53] == 0xED && kSubstitute[0xFF] == 0x16);

void Expand(const uint8_t key[16], uint8_t keys[11][16]) {
    memcpy(keys[0], key, 16);
    uint8_t round = 1;
    for (int i = 1; i < 11; i++, round = Times2(round)) {
        const uint8_t *last = keys[i - 1];
        uint8_t word[4] = {uint8_t(kSubstitute[last[13]] ^ round), kSubstitute[last[14]], kSubstitute[last[15]], kSubstitute[last[12]]};
        for (int b = 0; b < 16; b++) keys[i][b] = word[b & 3] = uint8_t(last[b] ^ word[b & 3]);
    }
}

#if defined(__aarch64__)
using Block = uint8x16_t;
Block Load(const uint8_t *p) { return vld1q_u8(p); }
void Store(uint8_t *p, Block b) { vst1q_u8(p, b); }
Block Xor(Block a, Block b) { return veorq_u8(a, b); }
Block Inverse(Block key) { return vaesimcq_u8(key); }
Block Encrypt(Block b, const uint8_t keys[11][16]) {
    for (int i = 0; i < 9; i++) b = vaesmcq_u8(vaeseq_u8(b, Load(keys[i])));
    return Xor(vaeseq_u8(b, Load(keys[9])), Load(keys[10]));
}
#else
using Block = __m128i;
Block Load(const uint8_t *p) { return _mm_loadu_si128(reinterpret_cast<const Block *>(p)); }
void Store(uint8_t *p, Block b) { _mm_storeu_si128(reinterpret_cast<Block *>(p), b); }
Block Xor(Block a, Block b) { return _mm_xor_si128(a, b); }
Block Inverse(Block key) { return _mm_aesimc_si128(key); }
Block Encrypt(Block b, const uint8_t keys[11][16]) {
    b = Xor(b, Load(keys[0]));
    for (int i = 1; i < 10; i++) b = _mm_aesenc_si128(b, Load(keys[i]));
    return _mm_aesenclast_si128(b, Load(keys[10]));
}
#endif

constexpr uint32_t kPrimes[64] = {2,   3,   5,   7,   11,  13,  17,  19,  23,  29,  31,  37,  41,  43,  47,  53,  59,  61,  67,  71,  73,  79,
                                  83,  89,  97,  101, 103, 107, 109, 113, 127, 131, 137, 139, 149, 151, 157, 163, 167, 173, 179, 181, 191, 193,
                                  197, 199, 211, 223, 227, 229, 233, 239, 241, 251, 257, 263, 269, 271, 277, 281, 283, 293, 307, 311};

// The first 32 bits behind the point of the square (2) or cube (3) root.
constexpr uint32_t Root(uint32_t n, int power) {
    unsigned __int128 low = 0, high = (unsigned __int128)1 << 37; // the root times 2^32
    while (high - low > 1) {
        const unsigned __int128 middle = (low + high) / 2;
        const bool below = power == 2 ? middle * middle <= (unsigned __int128)n << 64
                                      : middle * middle * middle <= (unsigned __int128)n << 96;
        (below ? low : high) = middle;
    }
    return uint32_t(low);
}
constexpr std::array<uint32_t, 64> kRound = [] {
    std::array<uint32_t, 64> k{};
    for (int i = 0; i < 64; i++) k[i] = Root(kPrimes[i], 3);
    return k;
}();
static_assert(kRound[0] == 0x428A2F98 && kRound[63] == 0xC67178F2);

// Filled up to whole blocks of 64 bytes, with the length at the end.
std::vector<uint8_t> Padded(const void *data, size_t bytes) {
    std::vector<uint8_t> text(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + bytes);
    text.push_back(0x80);
    text.resize((text.size() + 8 + 63) & ~size_t(63));
    for (int i = 0; i < 8; i++) text[text.size() - 1 - i] = uint8_t(uint64_t(bytes) * 8 >> 8 * i);
    return text;
}

} // namespace

XtsDecryptor::XtsDecryptor(const uint8_t tweak_key[16], const uint8_t data_key[16]) {
    Expand(tweak_key, tweak_keys_);
    uint8_t keys[11][16];
    Expand(data_key, keys);
    for (int i = 0; i < 11; i++) {
        const Block key = Load(keys[10 - i]);
        Store(data_keys_[i], i % 10 ? Inverse(key) : key);
    }
}

void XtsDecryptor::Decrypt(uint8_t *data, size_t bytes, uint64_t sector) const {
    Block keys[11];
    for (int i = 0; i < 11; i++) keys[i] = Load(data_keys_[i]);
    for (; bytes >= kSector; bytes -= kSector, data += kSector, sector++) {
        alignas(16) uint64_t tweak[2] = {sector, 0};
        Store(reinterpret_cast<uint8_t *>(tweak), Encrypt(Load(reinterpret_cast<uint8_t *>(tweak)), tweak_keys_));
        for (size_t at = 0; at < kSector; at += 64) {
            Block t[4], b[4];
            for (int i = 0; i < 4; i++) {
                t[i] = Load(reinterpret_cast<uint8_t *>(tweak));
                const uint64_t carry = tweak[1] >> 63;
                tweak[1] = tweak[1] << 1 | tweak[0] >> 63;
                tweak[0] = tweak[0] << 1 ^ (carry ? 0x87 : 0);
                b[i] = Xor(Load(data + at + 16 * i), t[i]);
            }
#if defined(__aarch64__)
            for (int r = 0; r < 9; r++)
                for (Block &x : b) x = vaesimcq_u8(vaesdq_u8(x, keys[r]));
            for (Block &x : b) x = Xor(vaesdq_u8(x, keys[9]), keys[10]);
#else
            for (Block &x : b) x = Xor(x, keys[0]);
            for (int r = 1; r < 10; r++)
                for (Block &x : b) x = _mm_aesdec_si128(x, keys[r]);
            for (Block &x : b) x = _mm_aesdeclast_si128(x, keys[10]);
#endif
            for (int i = 0; i < 4; i++) Store(data + at + 16 * i, Xor(b[i], t[i]));
        }
    }
}

Digest Sha256(const void *data, size_t bytes) {
    uint32_t h[8];
    for (int i = 0; i < 8; i++) h[i] = Root(kPrimes[i], 2);
    const std::vector<uint8_t> text = Padded(data, bytes);
    for (size_t at = 0; at < text.size(); at += 64) {
        uint32_t w[64], s[8];
        for (int i = 0; i < 16; i++) memcpy(&w[i], &text[at + 4 * i], 4), w[i] = __builtin_bswap32(w[i]);
        for (int i = 16; i < 64; i++)
            w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 7) ^ std::rotr(w[i - 15], 18) ^ w[i - 15] >> 3) +
                   (std::rotr(w[i - 2], 17) ^ std::rotr(w[i - 2], 19) ^ w[i - 2] >> 10);
        memcpy(s, h, sizeof s);
        for (int i = 0; i < 64; i++) {
            const uint32_t a = s[7] + (std::rotr(s[4], 6) ^ std::rotr(s[4], 11) ^ std::rotr(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + kRound[i] + w[i];
            const uint32_t b = (std::rotr(s[0], 2) ^ std::rotr(s[0], 13) ^ std::rotr(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            memmove(s + 1, s, 28);
            s[0] = a + b, s[4] += a;
        }
        for (int i = 0; i < 8; i++) h[i] += s[i];
    }
    Digest digest;
    for (int i = 0; i < 32; i++) digest[i] = uint8_t(h[i / 4] >> (24 - 8 * (i % 4)));
    return digest;
}

std::array<uint8_t, 20> Sha1(const void *data, size_t bytes) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const std::vector<uint8_t> text = Padded(data, bytes);
    for (size_t at = 0; at < text.size(); at += 64) {
        uint32_t w[80], s[5];
        for (int i = 0; i < 16; i++) memcpy(&w[i], &text[at + 4 * i], 4), w[i] = __builtin_bswap32(w[i]);
        for (int i = 16; i < 80; i++) w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        memcpy(s, h, sizeof s);
        for (int i = 0; i < 80; i++) {
            const uint32_t f = i < 20 ? ((s[1] & s[2]) | (~s[1] & s[3])) + 0x5A827999
                               : i < 40 ? (s[1] ^ s[2] ^ s[3]) + 0x6ED9EBA1
                               : i < 60 ? ((s[1] & s[2]) | (s[1] & s[3]) | (s[2] & s[3])) + 0x8F1BBCDC
                                        : (s[1] ^ s[2] ^ s[3]) + 0xCA62C1D6;
            const uint32_t next = std::rotl(s[0], 5) + f + s[4] + w[i];
            s[4] = s[3], s[3] = s[2], s[2] = std::rotl(s[1], 30), s[1] = s[0], s[0] = next;
        }
        for (int i = 0; i < 5; i++) h[i] += s[i];
    }
    std::array<uint8_t, 20> digest;
    for (int i = 0; i < 20; i++) digest[i] = uint8_t(h[i / 4] >> (24 - 8 * (i % 4)));
    return digest;
}

Digest HmacSha256(const void *key, size_t key_bytes, const void *data, size_t bytes) {
    uint8_t pad[64] = {};
    if (key_bytes > 64) memcpy(pad, Sha256(key, key_bytes).data(), 32);
    else memcpy(pad, key, key_bytes);
    std::vector<uint8_t> inner(64 + bytes), outer(96);
    for (int i = 0; i < 64; i++) inner[i] = pad[i] ^ 0x36, outer[i] = pad[i] ^ 0x5C;
    memcpy(&inner[64], data, bytes);
    memcpy(&outer[64], Sha256(inner.data(), inner.size()).data(), 32);
    return Sha256(outer.data(), outer.size());
}

} // namespace content
