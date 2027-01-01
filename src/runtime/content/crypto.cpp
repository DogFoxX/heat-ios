#include "crypto.h"

#include <bit>
#include <cmath>
#include <cstring>
#include <utility>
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

// The same of SHA-512: 64 bits, of the first 80 primes.
constexpr uint64_t kRound512[80] = {
    0x428A2F98D728AE22, 0x7137449123EF65CD, 0xB5C0FBCFEC4D3B2F, 0xE9B5DBA58189DBBC, 0x3956C25BF348B538, 0x59F111F1B605D019,
    0x923F82A4AF194F9B, 0xAB1C5ED5DA6D8118, 0xD807AA98A3030242, 0x12835B0145706FBE, 0x243185BE4EE4B28C, 0x550C7DC3D5FFB4E2,
    0x72BE5D74F27B896F, 0x80DEB1FE3B1696B1, 0x9BDC06A725C71235, 0xC19BF174CF692694, 0xE49B69C19EF14AD2, 0xEFBE4786384F25E3,
    0x0FC19DC68B8CD5B5, 0x240CA1CC77AC9C65, 0x2DE92C6F592B0275, 0x4A7484AA6EA6E483, 0x5CB0A9DCBD41FBD4, 0x76F988DA831153B5,
    0x983E5152EE66DFAB, 0xA831C66D2DB43210, 0xB00327C898FB213F, 0xBF597FC7BEEF0EE4, 0xC6E00BF33DA88FC2, 0xD5A79147930AA725,
    0x06CA6351E003826F, 0x142929670A0E6E70, 0x27B70A8546D22FFC, 0x2E1B21385C26C926, 0x4D2C6DFC5AC42AED, 0x53380D139D95B3DF,
    0x650A73548BAF63DE, 0x766A0ABB3C77B2A8, 0x81C2C92E47EDAEE6, 0x92722C851482353B, 0xA2BFE8A14CF10364, 0xA81A664BBC423001,
    0xC24B8B70D0F89791, 0xC76C51A30654BE30, 0xD192E819D6EF5218, 0xD69906245565A910, 0xF40E35855771202A, 0x106AA07032BBD1B8,
    0x19A4C116B8D2D0C8, 0x1E376C085141AB53, 0x2748774CDF8EEB99, 0x34B0BCB5E19B48A8, 0x391C0CB3C5C95A63, 0x4ED8AA4AE3418ACB,
    0x5B9CCA4F7763E373, 0x682E6FF3D6B2B8A3, 0x748F82EE5DEFB2FC, 0x78A5636F43172F60, 0x84C87814A1F0AB72, 0x8CC702081A6439EC,
    0x90BEFFFA23631E28, 0xA4506CEBDE82BDE9, 0xBEF9A3F7B2C67915, 0xC67178F2E372532B, 0xCA273ECEEA26619C, 0xD186B8C721C0C207,
    0xEADA7DD6CDE0EB1E, 0xF57D4F7FEE6ED178, 0x06F067AA72176FBA, 0x0A637DC5A2C898A6, 0x113F9804BEF90DAE, 0x1B710B35131C471B,
    0x28DB77F523047D84, 0x32CAAB7B40C72493, 0x3C9EBE0A15C9BEBC, 0x431D67C49C100D4C, 0x4CC5D4BECB3E42B6, 0x597F299CFC657E2A,
    0x5FCB6FAB3AD6FAEC, 0x6C44198C4A475817};
constexpr uint64_t kStart512[8] = {
    0x6A09E667F3BCC908, 0xBB67AE8584CAA73B, 0x3C6EF372FE94F82B, 0xA54FF53A5F1D36F1, 0x510E527FADE682D1, 0x9B05688C2B3E6C1F,
    0x1F83D9ABFB41BD6B, 0x5BE0CD19137E2179};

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

std::array<uint8_t, 64> Sha512(const void *data, size_t bytes) {
    uint64_t h[8];
    memcpy(h, kStart512, sizeof h);
    std::vector<uint8_t> text(static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + bytes);
    text.push_back(0x80);
    text.resize((text.size() + 16 + 127) & ~size_t(127));
    for (int i = 0; i < 8; i++) text[text.size() - 1 - i] = uint8_t(uint64_t(bytes) * 8 >> 8 * i);
    for (size_t at = 0; at < text.size(); at += 128) {
        uint64_t w[80], s[8];
        for (int i = 0; i < 16; i++) memcpy(&w[i], &text[at + 8 * i], 8), w[i] = __builtin_bswap64(w[i]);
        for (int i = 16; i < 80; i++)
            w[i] = w[i - 16] + w[i - 7] + (std::rotr(w[i - 15], 1) ^ std::rotr(w[i - 15], 8) ^ w[i - 15] >> 7) +
                   (std::rotr(w[i - 2], 19) ^ std::rotr(w[i - 2], 61) ^ w[i - 2] >> 6);
        memcpy(s, h, sizeof s);
        for (int i = 0; i < 80; i++) {
            const uint64_t a = s[7] + (std::rotr(s[4], 14) ^ std::rotr(s[4], 18) ^ std::rotr(s[4], 41)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + kRound512[i] + w[i];
            const uint64_t b = (std::rotr(s[0], 28) ^ std::rotr(s[0], 34) ^ std::rotr(s[0], 39)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            memmove(s + 1, s, 56);
            s[0] = a + b, s[4] += a;
        }
        for (int i = 0; i < 8; i++) h[i] += s[i];
    }
    std::array<uint8_t, 64> digest;
    for (int i = 0; i < 64; i++) digest[i] = uint8_t(h[i / 8] >> (56 - 8 * (i % 8)));
    return digest;
}

std::array<uint8_t, 16> Md5(const void *data, size_t bytes) {
    static constexpr int kTurns[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    uint32_t h[4] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476};
    std::vector<uint8_t> text = Padded(data, bytes);
    const uint64_t bits = uint64_t(bytes) * 8; // the other way round here
    memcpy(&text[text.size() - 8], &bits, 8);
    for (size_t at = 0; at < text.size(); at += 64) {
        uint32_t w[16], a = h[0], b = h[1], c = h[2], d = h[3];
        memcpy(w, &text[at], 64);
        for (int i = 0; i < 64; i++) {
            const uint32_t f = i < 16 ? (b & c) | (~b & d) : i < 32 ? (d & b) | (~d & c) : i < 48 ? b ^ c ^ d : c ^ (b | ~d);
            const int word = i < 16 ? i : i < 32 ? 5 * i + 1 : i < 48 ? 3 * i + 5 : 7 * i;
            const uint32_t next = b + std::rotl(a + f + uint32_t(std::floor(std::fabs(std::sin(i + 1.0)) * 4294967296.0)) + w[word & 15], kTurns[i / 16][i & 3]);
            a = d, d = c, c = b, b = next;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d;
    }
    std::array<uint8_t, 16> digest;
    memcpy(digest.data(), h, 16);
    return digest;
}

void Rc4(const uint8_t *key, size_t key_bytes, size_t skip, uint8_t *data, size_t bytes) {
    uint8_t s[256];
    for (int i = 0; i < 256; i++) s[i] = uint8_t(i);
    for (int i = 0, j = 0; i < 256; i++) j = (j + s[i] + key[size_t(i) % key_bytes]) & 255, std::swap(s[i], s[j]);
    uint8_t i = 0, j = 0;
    for (size_t n = 0; n < skip + bytes; n++) {
        i++, j = uint8_t(j + s[i]);
        std::swap(s[i], s[j]);
        if (n >= skip) data[n - skip] ^= s[uint8_t(s[i] + s[j])];
    }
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
