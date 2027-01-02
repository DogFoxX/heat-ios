// Finds parts of pictures that go black for a moment, for the log. Each picture is a few numbers: how bright each
// of 32 x 18 parts is. Says which picture of a frame lost them first, which tells the pass at fault.
#pragma once
#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace gpu {

class Flicker {
  public:
    static constexpr int kAcross = 32, kDown = 18, kCells = kAcross * kDown;
    static constexpr int kLongest = 4;   // frames; what is dark for longer is the game's
    static constexpr int kFewest = 16;   // parts at once: fewer are what passes by
    static constexpr uint64_t kSayEach = 900;
    struct Look {
        uint64_t place = 0;              // the same for the same picture of each frame
        std::string name;
        std::array<float, kCells> bright{};
        std::array<float, kCells> bad{}; // the share that is no number
    };

    // The pictures of a frame, in the order they were drawn; `shown`: the place of the one for the display.
    // Returns lines for the log, mostly none.
    std::vector<std::string> Frame(uint64_t frame, const std::vector<Look> &looks, uint64_t shown) {
        std::vector<std::string> lines;
        const Known *display = nullptr;
        for (const Look &look : looks) {
            Known &k = known_[look.place];
            Add(frame, look, &k);
            if (look.place == shown) display = &k;
            int bad = 0;
            for (const float b : look.bad) bad += b > 0;
            if (bad && !k.said_bad && said_bad_ < 40) {
                k.said_bad = true, said_bad_++;
                lines.push_back("frame " + std::to_string(frame) + ": " + look.name + " has values that are no numbers, in " + std::to_string(bad) + " of " + std::to_string(kCells) + " parts");
            }
        }
        frames_++, pictures_ += looks.size(), shown_ += display != nullptr;
        if (frames_ == kSayEach) { // or nobody would know that it looks at nothing
            lines.push_back("looked at " + std::to_string(pictures_ / frames_) + " pictures a frame, in " + std::to_string(shown_) + " of " + std::to_string(frames_) +
                            " at what is shown; went black so far: " + std::to_string(total_) + " times");
            frames_ = pictures_ = shown_ = 0;
        }
        if (display && display->back == frame && int(display->lost.count()) >= kFewest) {
            total_++;
            if (said_ < 40) said_++, Tell(frame, looks, *display, &lines);
        }
        if (frame % 512 == 0) std::erase_if(known_, [&](const auto &k) { return k.second.seen + 64 < frame; });
        return lines;
    }
    uint32_t total() const { return total_; }
    // The two small floats that the graphics chip leaves for each part. Neither is below zero.
    static float Small(uint32_t bits) {
        const uint32_t exponent = bits >> 10 & 31, mantissa = bits & 1023;
        return exponent ? std::ldexp(float(1024 + mantissa), int(exponent) - 25) : std::ldexp(float(mantissa), -24);
    }

  private:
    struct Known {
        uint64_t seen = 0;
        std::array<float, kCells> level{};    // while it was last bright
        std::array<uint64_t, kCells> since{}; // the frame it went dark in, 0: bright
        uint64_t back = 0, from = 0;          // the last moment: when it ended and began
        std::bitset<kCells> lost;             // and where
        bool said_bad = false;
    };

    static void Add(uint64_t frame, const Look &look, Known *k) {
        if (k->seen + kLongest < frame) { // not one that is drawn each frame
            const bool said = k->said_bad;
            *k = {};
            k->said_bad = said;
        }
        k->seen = frame;
        float all = 0;
        for (const float b : k->level) all += b / kCells;
        std::bitset<kCells> lost;
        uint64_t from = frame;
        for (int c = 0; c < kCells; c++) {
            const float now = look.bright[size_t(c)];
            float &level = k->level[size_t(c)];
            uint64_t &since = k->since[size_t(c)];
            const bool dark = !(now > level * 0.1f) && level > all * 0.25f && level > 0;
            if (dark) {
                if (!since) since = frame;
                if (frame - since < kLongest) continue;
            } else if (since && now > level * 0.5f) {
                lost.set(size_t(c)), from = std::min(from, since);
            } else if (since && frame - since < kLongest) {
                continue; // on its way back
            }
            since = 0, level = now;
        }
        if (lost.any()) k->back = frame, k->from = from, k->lost = lost;
    }

    void Tell(uint64_t frame, const std::vector<Look> &looks, const Known &display, std::vector<std::string> *lines) const {
        std::string map;
        for (int y = 0; y < kDown; y++) {
            if (y) map += '/';
            for (int x = 0; x < kAcross; x++) map += display.lost[size_t(y * kAcross + x)] ? '#' : '.';
        }
        lines->push_back("frame " + std::to_string(display.from) + ": black for " + std::to_string(frame - display.from) + " frames in " +
                         std::to_string(display.lost.count()) + " of " + std::to_string(kCells) + " parts: " + map);
        std::string with = "  there too, in the order they were drawn:", without = "  not there:";
        for (const Look &look : looks) {
            const Known &k = known_.at(look.place);
            if (&k == &display) continue;
            const size_t same = k.back == frame ? (k.lost & display.lost).count() : 0;
            if (same * 4 >= display.lost.count()) with += " " + look.name + " (" + std::to_string(same) + "),";
            else without += " " + look.name + ",";
        }
        lines->push_back(with);
        lines->push_back(without);
    }

    std::map<uint64_t, Known> known_;
    uint32_t said_ = 0, said_bad_ = 0, total_ = 0;
    uint64_t frames_ = 0, pictures_ = 0, shown_ = 0;
};

} // namespace gpu
