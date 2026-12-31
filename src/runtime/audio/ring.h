// The sound of one port on its way from the game's thread to the phone's audio thread. One thread
// writes and one reads, without locks: the audio thread must never wait for the game.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace audio {

inline constexpr uint32_t kRate = 48000;

class Ring {
  public:
    static constexpr uint32_t kFrames = 16384; // a power of two
    static constexpr uint32_t kFade = 96;      // 2 ms: length of the fade before and after a gap, so that it does not click
    static constexpr uint32_t kStart = 3072;   // 64 ms: how much the game may be ahead at first
    static constexpr uint32_t kStep = 512;     // added after every gap
    static constexpr uint32_t kMost = 5120;    // 107 ms

    void Reset() {
        written_ = taken_ = missing_ = 0;
        period_ = gaps_ = 0;
        lowest_ = UINT32_MAX;
        ahead_ = kStart;
        seen_ = 0;
        playing_ = started_ = false;
    }

    // --- The game's thread ---

    bool HasRoom(uint32_t frames) { return waiting() + frames <= Limit(frames); }
    // How many frames may wait: more after every gap, and always enough for what the phone takes at once.
    uint32_t Limit(uint32_t frames) {
        const uint32_t gaps = gaps_.load(std::memory_order_relaxed);
        if (gaps != seen_) {
            seen_ = gaps;
            if (ahead_ < kMost) ahead_ += kStep;
        }
        return std::min(std::max(ahead_, 2 * period_.load(std::memory_order_relaxed) + 2 * frames), kFrames);
    }
    // There must be room.
    void Write(const float (*stereo)[2], uint32_t frames) {
        const uint64_t at = written_.load(std::memory_order_relaxed);
        for (uint32_t i = 0; i < frames; i++) memcpy(data_[(at + i) % kFrames], stereo[i], sizeof data_[0]);
        written_.store(at + frames, std::memory_order_release);
    }

    // --- The audio thread ---

    // Adds the next frames to `out`. After a gap it waits until there is enough again.
    void Mix(float (*out)[2], uint32_t frames) {
        period_.store(frames, std::memory_order_relaxed);
        const uint32_t there = waiting();
        const uint64_t at = taken_.load(std::memory_order_relaxed);
        if (!there && !started_) return;
        started_ = true;
        if (there < lowest_.load(std::memory_order_relaxed)) lowest_.store(there, std::memory_order_relaxed);

        bool fade_in = false;
        if (!playing_) {
            if (there < frames + frames / 2) {
                missing_.fetch_add(frames, std::memory_order_relaxed);
                return;
            }
            playing_ = fade_in = true;
        }
        const uint32_t take = std::min(there, frames);
        const bool fade_out = take < frames;
        for (uint32_t i = 0; i < take; i++) {
            const float *sample = data_[(at + i) % kFrames];
            float gain = 1;
            if (fade_in && i < kFade) gain = float(i) / kFade;
            if (fade_out && take - i <= kFade) gain *= float(take - i - 1) / kFade;
            out[i][0] += sample[0] * gain;
            out[i][1] += sample[1] * gain;
        }
        taken_.store(at + take, std::memory_order_release);
        if (fade_out) {
            playing_ = false;
            gaps_.fetch_add(1, std::memory_order_relaxed);
            missing_.fetch_add(frames - take, std::memory_order_relaxed);
        }
    }

    // --- Any thread ---

    uint32_t waiting() const { return uint32_t(written_.load(std::memory_order_acquire) - taken_.load(std::memory_order_acquire)); }
    uint32_t gaps() const { return gaps_; }        // times the game was too late
    uint64_t missing() const { return missing_; }  // frames of silence in those gaps
    uint32_t TakeLowest() { return lowest_.exchange(UINT32_MAX); } // fewest frames that were waiting since the last call
    uint32_t ahead() const { return ahead_; }

  private:
    float data_[kFrames][2] = {};
    std::atomic<uint64_t> written_{0}, taken_{0}, missing_{0};
    std::atomic<uint32_t> period_{0}, gaps_{0}, lowest_{UINT32_MAX};
    uint32_t ahead_ = kStart, seen_ = 0; // the game's thread
    bool playing_ = false, started_ = false; // the audio thread
};

// The PS4's sample formats, by number: 16-bit or float; 1, 2 or 8 channels.
struct Format {
    uint8_t channels = 2;
    bool is_float = false;
    uint32_t frame_bytes() const { return channels * (is_float ? 4 : 2); }
};
inline bool FormatOf(uint32_t number, Format *format) {
    static constexpr Format kFormats[] = {{1, false}, {2, false}, {8, false}, {1, true}, {2, true}, {8, true}, {8, false}, {8, true}};
    if (number >= std::size(kFormats)) return false;
    *format = kFormats[number];
    return true;
}

// To stereo. Eight channels are left, right, centre, bass and two pairs behind; which pair is the
// side and which the back differs between the formats and does not matter here. Bass is left out.
inline void ToStereo(const void *from, Format format, float gain, float (*to)[2], uint32_t frames) {
    constexpr float kShared = 0.70710678f; // -3 dB
    const auto sample = [&](uint32_t index) {
        if (!format.is_float) return static_cast<const int16_t *>(from)[index] * (1.0f / 32768);
        const float value = static_cast<const float *>(from)[index];
        return std::isfinite(value) ? value : 0;
    };
    for (uint32_t i = 0; i < frames; i++) {
        const uint32_t first = i * format.channels;
        float left = sample(first), right = format.channels > 1 ? sample(first + 1) : left;
        if (format.channels == 8) {
            const float centre = sample(first + 2);
            left += kShared * (centre + sample(first + 4) + sample(first + 6));
            right += kShared * (centre + sample(first + 5) + sample(first + 7));
        }
        to[i][0] = left * gain;
        to[i][1] = right * gain;
    }
}

// Keeps the sum of all ports within what the phone can play: turns it down at once, up again slowly.
inline void Limit(float (*mix)[2], uint32_t frames, float *gain) {
    for (uint32_t i = 0; i < frames; i++) {
        const float peak = std::fmax(std::fabs(mix[i][0]), std::fabs(mix[i][1])), most = 0.98f;
        *gain += (1 - *gain) * 0.0002f;
        if (peak * *gain > most) *gain = most / peak;
        mix[i][0] *= *gain;
        mix[i][1] *= *gain;
    }
}

} // namespace audio
