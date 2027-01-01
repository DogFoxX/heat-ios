// A fast hash to see whether memory changed. The processors' own AES rounds do the mixing, 16 bytes each; each block
// that differs gives another result in its lane. Not for anything that is kept: the two processors give other values.
#pragma once
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#define HEAT_AES __attribute__((target("aes")))
#else
#include <immintrin.h>
#define HEAT_AES __attribute__((target("aes,sse4.1")))
#endif

namespace gpu {

class MemoryHash {
  public:
    static constexpr uint32_t kLanes = 8;

    // `from` can lie anywhere. Calls with a multiple of 128 bytes before the last one keep the lanes even.
    HEAT_AES void Add(const uint8_t *from, uint64_t bytes) {
        uint64_t at = 0;
        for (; at + 16 * kLanes <= bytes; at += 16 * kLanes)
            for (uint32_t l = 0; l < kLanes; l++) lane_[l] = Round(lane_[l], Load(from + at + 16 * l));
        uint32_t l = 0;
        for (; at + 16 <= bytes; at += 16, l++) lane_[l] = Round(lane_[l], Load(from + at));
        if (at < bytes) {
            uint8_t rest[16] = {};
            memcpy(rest, from + at, bytes - at);
            lane_[l] = Round(lane_[l], Load(rest));
        }
        length_ += bytes;
    }

    HEAT_AES uint64_t Value() const {
        uint64_t last[2] = {length_, 0x9E3779B97F4A7C15};
        Block all = Load(reinterpret_cast<const uint8_t *>(last));
        for (const Block &lane : lane_) all = Round(all, lane);
        for (uint32_t i = 0; i < 2; i++) all = Round(all, Load(reinterpret_cast<const uint8_t *>(last)));
        memcpy(last, &all, 16);
        return last[0] ^ last[1];
    }

  private:
#if defined(__aarch64__)
    using Block = uint8x16_t;
    HEAT_AES static Block Load(const uint8_t *from) { return vld1q_u8(from); }
    HEAT_AES static Block Round(Block state, Block data) { return vaesmcq_u8(vaeseq_u8(state, data)); }
#else
    using Block = __m128i;
    HEAT_AES static Block Load(const uint8_t *from) { return _mm_loadu_si128(reinterpret_cast<const __m128i *>(from)); }
    HEAT_AES static Block Round(Block state, Block data) { return _mm_aesenc_si128(state, data); }
#endif
    Block lane_[kLanes] = {};
    uint64_t length_ = 0;
};

} // namespace gpu
