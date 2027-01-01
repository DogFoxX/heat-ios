// Which dispatches of an encoder have to wait for those before. Metal would let each one wait for the
// one before; but of the 840 in a frame (a recording from the phone) 290 need it, and the waiting is
// most of what the small ones cost. So they run side by side, with a barrier where one reads or writes
// what one since the last barrier wrote, or writes what one read.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace gpu {

class JobOrder {
  public:
    // What the next one uses, then Waits(). Begin() again drops what was said.
    void Begin() { now_.reads.clear(), now_.writes.clear(), now_.unknown = false; }
    void Memory(uint64_t address, uint64_t bytes, bool written) { Add({address, address + bytes}, written); }
    void Picture(const void *picture, bool written) {
        const uint64_t at = kPictures | reinterpret_cast<uintptr_t>(picture);
        Add({at, at + 1}, written);
    }
    // The chip's own memory: all of it for programs, a few words for copies that set and read its counters.
    void SharedData(uint64_t at = 0, uint64_t bytes = kPictures - kSharedData, bool written = true) {
        Add({kSharedData + at, kSharedData + at + bytes}, written);
    }
    void Unknown() { now_.unknown = true; } // waits for all, and all wait for it

    // Whether it has to wait for those before it in this encoder. It counts as sent after that.
    bool Waits(uint64_t encoder) {
        const bool first = encoder != encoder_;
        const bool waits = !first && (now_.unknown || before_.unknown || before_.reads.size() + before_.writes.size() > kMost ||
                                      Meet(before_.writes, now_.reads) || Meet(before_.writes, now_.writes) || Meet(before_.reads, now_.writes));
        if (first || waits) before_.reads.clear(), before_.writes.clear(), before_.unknown = false;
        if (first) written_.clear(), unknown_ = false;
        encoder_ = encoder;
        for (const Span &s : now_.writes)
            if (s.to <= kSharedData && (written_.empty() || written_.back().from > s.from || written_.back().to < s.to)) written_.push_back(s);
        unknown_ |= now_.unknown;
        Keep(&before_.reads, now_.reads);
        Keep(&before_.writes, now_.writes);
        before_.unknown |= now_.unknown;
        Begin();
        return waits;
    }

    // Whether a job of this encoder wrote there, or may have, with a barrier after it or not. The part of the chip that
    // reads how many groups an indirect dispatch has may not wait for a barrier: then it takes what lay there before.
    bool Wrote(uint64_t encoder, uint64_t address, uint64_t bytes) const {
        return encoder == encoder_ && (unknown_ || std::any_of(written_.begin(), written_.end(), [&](const Span &s) {
                                           return s.from < address + bytes && address < s.to;
                                       }));
    }

  private:
    static constexpr uint64_t kPictures = 1ull << 62, kSharedData = 1ull << 61;
    static constexpr size_t kMost = 256; // then it is cheaper to wait than to look
    struct Span {
        uint64_t from, to;
    };
    struct Uses {
        std::vector<Span> reads, writes;
        bool unknown = false;
    };
    void Add(Span span, bool written) {
        if (span.to > span.from) (written ? now_.writes : now_.reads).push_back(span);
    }
    static bool Meet(const std::vector<Span> &a, const std::vector<Span> &b) {
        for (const Span &x : a)
            for (const Span &y : b)
                if (x.from < y.to && y.from < x.to) return true;
        return false;
    }
    static void Keep(std::vector<Span> *all, const std::vector<Span> &some) {
        for (const Span &s : some)
            if (std::none_of(all->begin(), all->end(), [&](const Span &a) { return a.from <= s.from && a.to >= s.to; })) all->push_back(s);
    }

    Uses now_, before_;
    std::vector<Span> written_; // of memory, since the encoder began
    bool unknown_ = false;
    uint64_t encoder_ = 0;
};

} // namespace gpu
