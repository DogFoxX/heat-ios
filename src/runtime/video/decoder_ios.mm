// Decodes H.264 with VideoToolbox, one picture at a time: the caller gets it back at once.
#include "h264.h"

#include "../core/log.h"

#include <CoreMedia/CoreMedia.h>
#include <VideoToolbox/VideoToolbox.h>

#include <algorithm>

namespace video {
namespace {

struct Decoded : Picture {
    explicit Decoded(CVPixelBufferRef image) : image(CVPixelBufferRetain(image)) {}
    ~Decoded() override { CVPixelBufferRelease(image); }
    void Copy(uint8_t *to, uint32_t pitch, uint32_t lines) const override {
        CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
        for (size_t plane = 0; plane < 2; plane++) {
            const uint8_t *from = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(image, plane));
            const size_t step = CVPixelBufferGetBytesPerRowOfPlane(image, plane), there = CVPixelBufferGetHeightOfPlane(image, plane);
            const size_t bytes = std::min({size_t(pitch), step, CVPixelBufferGetWidthOfPlane(image, plane) * (plane + 1)});
            for (size_t line = 0; line < lines >> plane; line++, to += pitch)
                memcpy(to, from + std::min(line, there - 1) * step, bytes);
        }
        CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
    }
    CVPixelBufferRef image;
};

class SystemDecoder : public PictureDecoder {
  public:
    ~SystemDecoder() override { Close(); }

    bool SetParameters(const std::vector<uint8_t> &sequence, const std::vector<uint8_t> &picture, uint32_t width, uint32_t height) override {
        const uint8_t *sets[] = {sequence.data(), picture.data()};
        const size_t sizes[] = {sequence.size(), picture.size()};
        CMVideoFormatDescriptionRef format = nullptr;
        OSStatus status = CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault, 2, sets, sizes, 4, &format);
        if (status != noErr) {
            HeatLog("video", "the movie's parameters were refused: %d", int(status));
            return false;
        }
        if (session_ && VTDecompressionSessionCanAcceptFormatDescription(session_, format)) {
            CFRelease(format_);
            format_ = format;
            return true;
        }
        Close();
        format_ = format;
        if (Open()) return true;
        HeatLog("video", "no decoder for a movie of %ux%u", width, height);
        return false;
    }

    std::shared_ptr<Picture> Decode(const std::vector<uint8_t> &units) override {
        if (!session_) return nullptr;
        CMBlockBufferRef block = nullptr;
        CMSampleBufferRef sample = nullptr;
        const size_t bytes = units.size();
        OSStatus status = CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault, const_cast<uint8_t *>(units.data()), bytes, kCFAllocatorNull, nullptr, 0, bytes, 0, &block);
        if (status == noErr) status = CMSampleBufferCreateReady(kCFAllocatorDefault, block, format_, 1, 0, nullptr, 1, &bytes, &sample);
        result_ = nullptr;
        // Without flags it returns when the picture is there. The system takes the decoder away while the app
        // is in the background; then a new one is needed.
        if (status == noErr) status = Run(sample);
        if (status == kVTInvalidSessionErr && Open()) status = Run(sample);
        if (sample) CFRelease(sample);
        if (block) CFRelease(block);
        if (status != noErr && errors_++ < 8) HeatLog("video", "a movie picture could not be decoded: %d", int(status));
        return std::move(result_);
    }

  private:
    static void Done(void *self, void *, OSStatus status, VTDecodeInfoFlags, CVImageBufferRef image, CMTime, CMTime) {
        auto *decoder = static_cast<SystemDecoder *>(self);
        decoder->status_ = status;
        if (status == noErr && image) decoder->result_ = std::make_shared<Decoded>(image);
    }
    OSStatus Run(CMSampleBufferRef sample) {
        const OSStatus status = VTDecompressionSessionDecodeFrame(session_, sample, 0, nullptr, nullptr);
        return status == noErr ? status_ : status;
    }
    bool Open() {
        CloseSession();
        NSDictionary *wanted = @{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)};
        const VTDecompressionOutputCallbackRecord done = {Done, this};
        return VTDecompressionSessionCreate(kCFAllocatorDefault, format_, nullptr, (__bridge CFDictionaryRef)wanted, &done, &session_) == noErr;
    }
    void CloseSession() {
        if (session_) {
            VTDecompressionSessionInvalidate(session_);
            CFRelease(session_);
        }
        session_ = nullptr;
    }
    void Close() {
        CloseSession();
        if (format_) CFRelease(format_);
        format_ = nullptr;
    }

    CMVideoFormatDescriptionRef format_ = nullptr;
    VTDecompressionSessionRef session_ = nullptr;
    std::shared_ptr<Picture> result_;
    OSStatus status_ = noErr;
    uint32_t errors_ = 0;
};

} // namespace

std::unique_ptr<PictureDecoder> PictureDecoder::Create() { return std::make_unique<SystemDecoder>(); }

} // namespace video
