// H.264 streams: what a decoder needs to know of them, and the order in which their pictures are shown.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

namespace video {

// A decoded picture. Null in place of one: it could not be decoded.
class Picture {
  public:
    virtual ~Picture() = default;
    // As NV12: the lines of brightness, then those of colour. Lines below the picture repeat its last.
    virtual void Copy(uint8_t *to, uint32_t pitch, uint32_t lines) const = 0;
};

// What decodes the pictures: video/decoder_ios.mm, src/pc/null_video.cpp.
class PictureDecoder {
  public:
    static std::unique_ptr<PictureDecoder> Create();
    virtual ~PictureDecoder() = default;
    // The stream's parameter sets, without start codes.
    virtual bool SetParameters(const std::vector<uint8_t> &sequence, const std::vector<uint8_t> &picture, uint32_t width, uint32_t height) = 0;
    // One picture: its units, each after its length as four bytes, high byte first.
    virtual std::shared_ptr<Picture> Decode(const std::vector<uint8_t> &units) = 0;
};

// The part of the sequence parameters that is needed here.
struct Sequence {
    uint32_t width = 0, height = 0; // of the visible part
    uint32_t most_reordered = 0;    // pictures that must be there before the first one can be shown
    bool whole_frames = true, separate_colours = false, delta_always_zero = false;
    uint32_t frame_number_bits = 4, order_type = 0, order_bits = 4;
    int32_t offset_not_reference = 0, offset_bottom = 0;
    std::vector<int32_t> offsets;

    bool Read(const uint8_t *unit, size_t bytes); // the unit's first byte is its type
};

struct ShownPicture {
    std::shared_ptr<Picture> picture;
    uint32_t width, height;
};

// Takes access units (one picture each) in the order of the stream and gives the pictures in the order
// in which they are shown. One thread at a time.
class Decoder {
  public:
    explicit Decoder(std::unique_ptr<PictureDecoder> decoder) : decoder_(std::move(decoder)) {}

    void Decode(const uint8_t *data, size_t bytes);
    void Finish() { Release(0); } // nothing follows: all pictures can be shown
    void Reset();
    // The next picture that can be shown, or null.
    const ShownPicture *Next() const { return ready_.empty() ? nullptr : &ready_.front(); }
    void Pop() { ready_.pop_front(); }

  private:
    struct Held {
        int32_t order;
        ShownPicture shown;
    };
    bool OrderOf(const uint8_t *unit, size_t bytes, int32_t *order);
    void Release(size_t keep);

    std::unique_ptr<PictureDecoder> decoder_;
    std::vector<uint8_t> sequence_unit_, picture_unit_, units_;
    Sequence sequence_;
    bool have_sequence_ = false, have_picture_ = false, changed_ = false, usable_ = false, bottom_order_there_ = false;
    std::vector<Held> held_;
    std::deque<ShownPicture> ready_;
    int32_t last_high_ = 0, last_low_ = 0;
    uint32_t last_frame_ = 0, last_offset_ = 0;
};

} // namespace video
