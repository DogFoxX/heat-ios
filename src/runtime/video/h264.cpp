#include "h264.h"

#include <algorithm>

namespace video {
namespace {

// Bits of a unit, without the 3 that stand after two zeros (7.4.1).
class Bits {
  public:
    Bits(const uint8_t *unit, size_t bytes, size_t most = SIZE_MAX) {
        for (size_t i = 1, zeros = 0; i < bytes && data_.size() < most; i++) {
            if (zeros >= 2 && unit[i] == 3) {
                zeros = 0;
                continue;
            }
            zeros = unit[i] ? 0 : zeros + 1;
            data_.push_back(unit[i]);
        }
    }
    uint32_t Take(uint32_t count) {
        uint32_t value = 0;
        while (count--) {
            const size_t byte = at_ >> 3;
            const uint32_t bit = byte < data_.size() ? data_[byte] >> (7 - (at_ & 7)) & 1 : 0;
            over_ |= byte >= data_.size();
            value = value << 1 | bit;
            at_++;
        }
        return value;
    }
    bool Flag() { return Take(1); }
    uint32_t Number() { // ue(v)
        uint32_t zeros = 0;
        while (!over_ && !Take(1)) zeros++;
        if (over_ || zeros > 31) return over_ = true, 0;
        return (1u << zeros) - 1 + Take(zeros);
    }
    int32_t Signed() { // se(v)
        const uint32_t value = Number();
        return value & 1 ? int32_t(value / 2 + 1) : -int32_t(value / 2);
    }
    bool over() const { return over_; }

  private:
    std::vector<uint8_t> data_;
    size_t at_ = 0;
    bool over_ = false;
};

void SkipScaling(Bits &bits, int count) {
    int last = 8, next = 8;
    for (int i = 0; i < count && !bits.over(); i++) {
        if (next) next = (last + bits.Signed() + 256) % 256;
        if (next) last = next;
    }
}

void SkipBufferModel(Bits &bits) {
    const uint32_t count = bits.Number() + 1;
    bits.Take(8);
    for (uint32_t i = 0; i < count && !bits.over(); i++) bits.Number(), bits.Number(), bits.Flag();
    bits.Take(20);
}

// Pictures a decoder of this level holds (table A-1).
uint32_t PicturesOf(uint32_t level, uint32_t blocks) {
    static constexpr struct { uint32_t level, blocks; } kLevels[] = {
        {10, 396}, {11, 900}, {20, 2376}, {21, 4752}, {30, 8100}, {31, 18000}, {32, 20480}, {41, 32768}, {42, 34816}, {50, 110400}, {255, 184320}};
    for (const auto &each : kLevels)
        if (level <= each.level) return std::min(each.blocks / std::max(blocks, 1u), 16u);
    return 16;
}

// Calls use(unit, bytes) for each unit between start codes.
template <class Use> void EachUnit(const uint8_t *data, size_t bytes, Use use) {
    const auto start = [&](size_t from) { // where the next 00 00 01 is
        for (size_t i = from; i + 3 <= bytes; i++)
            if (data[i + 2] > 1) i += 2;
            else if (!data[i] && !data[i + 1] && data[i + 2] == 1) return i;
        return bytes;
    };
    for (size_t at = start(0); at < bytes;) {
        const size_t begin = at + 3, next = start(begin);
        size_t end = next;
        while (end > begin && !data[end - 1]) end--; // the zeros belong to the next start code
        if (end > begin) use(data + begin, end - begin);
        at = next;
    }
}

} // namespace

bool Sequence::Read(const uint8_t *unit, size_t bytes) {
    *this = {};
    Bits bits(unit, bytes);
    const uint32_t profile = bits.Take(8), constraints = bits.Take(8), level = bits.Take(8);
    bits.Number();
    uint32_t colours = 1;
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 || profile == 118 || profile == 128) {
        colours = bits.Number();
        if (colours == 3) separate_colours = bits.Flag();
        bits.Number(), bits.Number(), bits.Flag();
        if (bits.Flag())
            for (int i = 0; i < (colours == 3 ? 12 : 8); i++)
                if (bits.Flag()) SkipScaling(bits, i < 6 ? 16 : 64);
    }
    frame_number_bits = bits.Number() + 4;
    order_type = bits.Number();
    if (order_type == 0) {
        order_bits = bits.Number() + 4;
    } else if (order_type == 1) {
        delta_always_zero = bits.Flag();
        offset_not_reference = bits.Signed();
        offset_bottom = bits.Signed();
        offsets.resize(std::min(bits.Number(), 255u));
        for (int32_t &offset : offsets) offset = bits.Signed();
    }
    bits.Number(), bits.Flag();
    const uint32_t columns = bits.Number() + 1, rows = bits.Number() + 1;
    whole_frames = bits.Flag();
    if (!whole_frames) bits.Flag();
    bits.Flag();
    const uint32_t per_row = whole_frames ? 1 : 2;
    width = columns * 16, height = rows * 16 * per_row;
    if (bits.Flag()) {
        const uint32_t x = colours == 1 || colours == 2 ? 2 : 1, y = (colours == 1 ? 2 : 1) * per_row;
        const uint32_t left = bits.Number(), right = bits.Number(), top = bits.Number(), bottom = bits.Number();
        width -= std::min(width, (left + right) * x);
        height -= std::min(height, (top + bottom) * y);
    }
    most_reordered = PicturesOf(level, columns * rows * per_row);
    if (bits.Flag()) { // how it is to be shown
        if (bits.Flag() && bits.Take(8) == 255) bits.Take(32);
        if (bits.Flag()) bits.Flag();
        if (bits.Flag()) {
            bits.Take(4);
            if (bits.Flag()) bits.Take(24);
        }
        if (bits.Flag()) bits.Number(), bits.Number();
        if (bits.Flag()) bits.Take(32), bits.Take(32), bits.Flag();
        const bool units = bits.Flag();
        if (units) SkipBufferModel(bits);
        const bool slices = bits.Flag();
        if (slices) SkipBufferModel(bits);
        if (units || slices) bits.Flag();
        bits.Flag();
        if (bits.Flag()) {
            bits.Flag(), bits.Number(), bits.Number(), bits.Number(), bits.Number();
            most_reordered = std::min(bits.Number(), 16u);
        }
    }
    // Streams that cannot have pictures out of order.
    const bool only_whole = constraints & 0x10 && (profile == 44 || profile == 86 || profile == 100 || profile == 110 || profile == 122 || profile == 244);
    if (order_type == 2 || profile == 66 || only_whole) most_reordered = 0;
    return !bits.over() && frame_number_bits <= 16 && order_type <= 2 && order_bits <= 16 && width && height;
}

// 8.2.1
bool Decoder::OrderOf(const uint8_t *unit, size_t bytes, int32_t *order) {
    if (!have_sequence_ || !have_picture_) return false;
    const Sequence &s = sequence_;
    Bits bits(unit, bytes, 96);
    const bool fresh = (unit[0] & 31) == 5, reference = unit[0] >> 5 & 3;
    bits.Number(), bits.Number(), bits.Number();
    if (s.separate_colours) bits.Take(2);
    const uint32_t frame = bits.Take(s.frame_number_bits);
    const bool field = !s.whole_frames && bits.Flag(), bottom = field && bits.Flag();
    if (fresh) bits.Number();
    int32_t top, low;
    if (s.order_type == 0) {
        const int32_t value = int32_t(bits.Take(s.order_bits)), range = 1 << s.order_bits;
        const int32_t delta = bottom_order_there_ && !field ? bits.Signed() : 0;
        if (fresh) last_high_ = last_low_ = 0;
        int32_t high = last_high_;
        if (value < last_low_ && last_low_ - value >= range / 2) high += range;
        else if (value > last_low_ && value - last_low_ > range / 2) high -= range;
        if (reference) last_high_ = high, last_low_ = value;
        top = high + value;
        low = field ? top : top + delta;
    } else {
        const uint32_t offset = fresh ? 0 : last_offset_ + (last_frame_ > frame ? 1u << s.frame_number_bits : 0);
        last_offset_ = offset, last_frame_ = frame;
        if (s.order_type == 2) {
            top = low = fresh ? 0 : int32_t(2 * (offset + frame)) - (reference ? 0 : 1);
        } else {
            const int32_t first = s.delta_always_zero ? 0 : bits.Signed(), second = !s.delta_always_zero && bottom_order_there_ && !field ? bits.Signed() : 0;
            uint32_t number = s.offsets.empty() ? 0 : offset + frame;
            if (!reference && number) number--;
            int32_t expected = 0;
            for (uint32_t i = 0; i < number; i++) expected += s.offsets[i % s.offsets.size()];
            if (!reference) expected += s.offset_not_reference;
            top = expected + first;
            low = field ? top + (bottom ? s.offset_bottom : 0) : top + s.offset_bottom + second;
            if (bottom) top = low;
        }
    }
    *order = bottom ? low : field ? top : std::min(top, low);
    return !bits.over();
}

void Decoder::Release(size_t keep) {
    while (held_.size() > keep) {
        const auto first = std::min_element(held_.begin(), held_.end(), [](const Held &a, const Held &b) { return a.order < b.order; });
        ready_.push_back(std::move(first->shown));
        held_.erase(first);
    }
}

void Decoder::Reset() {
    held_.clear();
    ready_.clear();
}

void Decoder::Decode(const uint8_t *data, size_t bytes) {
    units_.clear();
    bool picture = false, fresh = false, ordered = false;
    int32_t order = 0;
    const auto keep = [&](std::vector<uint8_t> &kept, const uint8_t *unit, size_t count) {
        if (kept.size() == count && std::equal(kept.begin(), kept.end(), unit)) return false;
        kept.assign(unit, unit + count);
        return changed_ = true;
    };
    EachUnit(data, bytes, [&](const uint8_t *unit, size_t count) {
        const uint32_t type = unit[0] & 31;
        if (type == 7) {
            if (keep(sequence_unit_, unit, count)) have_sequence_ = sequence_.Read(unit, count);
            return;
        }
        if (type == 8) {
            if (!keep(picture_unit_, unit, count)) return;
            Bits bits(unit, count, 16);
            bits.Number(), bits.Number(), bits.Flag();
            bottom_order_there_ = bits.Flag();
            have_picture_ = !bits.over();
            return;
        }
        if (type >= 1 && type <= 5) {
            fresh |= type == 5;
            if (!std::exchange(picture, true)) ordered = OrderOf(unit, count, &order);
        }
        const uint32_t size = uint32_t(count);
        units_.insert(units_.end(), {uint8_t(size >> 24), uint8_t(size >> 16), uint8_t(size >> 8), uint8_t(size)});
        units_.insert(units_.end(), unit, unit + count);
    });
    if (!picture) return;
    if (changed_ && have_sequence_ && have_picture_) {
        changed_ = false;
        usable_ = decoder_->SetParameters(sequence_unit_, picture_unit_, sequence_.width, sequence_.height);
    }
    if (fresh) Release(0);
    if (!ordered) order = held_.empty() ? 0 : std::max_element(held_.begin(), held_.end(), [](const Held &a, const Held &b) { return a.order < b.order; })->order + 1;
    held_.push_back({order, {usable_ ? decoder_->Decode(units_) : nullptr, sequence_.width, sequence_.height}});
    Release(sequence_.most_reordered);
}

} // namespace video
