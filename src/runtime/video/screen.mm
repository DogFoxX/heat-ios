#import "screen.h"
#include "pace.h"

#include "../core/log.h"

#import <MetalFX/MetalFX.h>
#import <QuartzCore/QuartzCore.h>
#import <UIKit/UIKit.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mach/mach_time.h>
#include <mutex>
#include <pthread.h>
#include <span>

// As large as the screen's scale asks for, and never larger than the screen: iOS then does the last
// scaling once, on its own.
@interface HeatScreen : UIView
@end

namespace video {
namespace {

constexpr size_t kPictures = 3, kMostPictures = kPictures + 2; // more only for Frame Buffer and Triple Buffer
constexpr double kReportEach = 10;
constexpr uint32_t kMostErrors = 5;

const char *const kDraw = R"(
#include <metal_stdlib>
using namespace metal;
struct Corner { float4 position [[position]]; float2 at; };
vertex Corner corner(uint i [[vertex_id]]) {
    float2 at(i == 1 ? 2 : 0, i == 2 ? 2 : 0);
    return {float4(at.x * 2 - 1, 1 - at.y * 2, 0, 1), at};
}
fragment float4 pixel(Corner in [[stage_in]], texture2d<float> from [[texture(0)]]) {
    constexpr sampler smooth(filter::linear, address::clamp_to_edge);
    return float4(from.sample(smooth, in.at).rgb, 1);
}
)";

class PhoneScreen final : public Screen {
  public:
    PhoneScreen() : device_(MTLCreateSystemDefaultDevice()), queue_([device_ newCommandQueue]) {
        queue_.label = @"heat screen";
        StartThread([](void *self) -> void * {
            pthread_setname_np("heat screen");
            static_cast<PhoneScreen *>(self)->Loop();
            return nullptr;
        });
        StartThread([](void *self) -> void * {
            pthread_setname_np("heat slots");
            static_cast<PhoneScreen *>(self)->SlotLoop();
            return nullptr;
        });
    }

    id<MTLDevice> device() override { return device_; }

    id<MTLTexture> Take(uint32_t width, uint32_t height) override {
        const std::lock_guard guard(lock_);
        for (Picture &p : usable()) {
            if (p.used) continue;
            if (p.texture.width != width || p.texture.height != height) {
                MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                            width:width height:height mipmapped:NO];
                d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
                d.storageMode = MTLStorageModePrivate;
                p.texture = [device_ newTextureWithDescriptor:d];
                p.texture.label = @"frame for the display";
                if (!p.texture) return nil;
            }
            p.used = true;
            return p.texture;
        }
        return nil;
    }

    bool WaitForOne(double seconds) override {
        std::unique_lock guard(lock_);
        return free_.wait_for(guard, std::chrono::duration<double>(seconds), [this] {
            for (const Picture &p : usable())
                if (!p.used) return true;
            return false;
        });
    }

    double enlarges_to() override { return enlarges_to_; }

    void Show(id<MTLTexture> picture, World world, std::function<void()> shown) override {
        {
            const std::lock_guard guard(lock_);
            frames_.push_back({picture, world, std::move(shown)});
        }
        wake_.notify_all();
    }

    void Finish() override {
        std::unique_lock guard(lock_);
        idle_.wait(guard, [this] { return frames_.empty() && !works_ && slotted_.empty() && !slot_works_; });
        slots_.SetPacing(slots_.pacing()); // the next one starts anew
        shown_ = graphics_us_ = size_ = 0;
        failed_ = false;
    }

    void SetPacing(const Pacing &pacing) {
        const std::lock_guard guard(lock_);
        slots_.SetPacing(pacing);
        HeatLog("screen", "frame buffer %s, late frames %s", !pacing.buffer ? "off" : pacing.triple ? "triple" : "on",
                pacing.hold_late ? "wait for the next slot" : "are shown at once");
    }

    void SetRefreshes(int refreshes) {
        const std::lock_guard guard(lock_);
        pace_.SetRefreshes(refreshes);
        HeatLog("screen", "the game shows a frame every %.1f ms", pace_.period() * 1000);
    }

    void AddGraphicsTime(double seconds) override {
        if (seconds > 0) graphics_us_ += uint64_t(seconds * 1e6);
    }

    void Refreshed(double timestamp, double interval) {
        const std::lock_guard guard(lock_);
        if (pace_.SetDisplay(timestamp, interval)) slots_.SetDisplay(timestamp, interval);
    }

    void SetUpscaling(double to) { enlarges_to_ = to; }

    void SetLayer(CAMetalLayer *layer) {
        layer.device = device_;
        const std::lock_guard guard(lock_);
        layer_ = layer;
    }

    HeatScreenStats Now() const {
        const uint64_t size = size_;
        return {shown_, graphics_us_, uint32_t(size >> 32), uint32_t(size), failed_};
    }

  private:
    struct Picture {
        id<MTLTexture> texture;
        bool used = false;
    };
    struct Frame {
        id<MTLTexture> picture;
        World world;
        std::function<void()> shown;
    };
    struct Slotted {
        id<MTLTexture> picture;
        bool enlarged;
        double at;
    };

    void StartThread(void *(*run)(void *)) {
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
        pthread_t thread;
        const int error = pthread_create(&thread, &attributes, run, this);
        pthread_attr_destroy(&attributes);
        if (error) HeatLog("screen", "no thread for the display: %s", strerror(error));
        else pthread_detach(thread);
    }

    // With `lock_`.
    std::span<Picture> usable() {
        const Pacing &pacing = slots_.pacing();
        return {pictures_.data(), kPictures + pacing.buffer + (pacing.buffer && pacing.triple)};
    }

    void Loop() {
        for (;;) {
            Frame frame;
            CAMetalLayer *layer;
            bool slotted;
            {
                std::unique_lock guard(lock_);
                works_ = false;
                idle_.notify_all();
                wake_.wait(guard, [this] { return !frames_.empty(); });
                // Frames that still wait for their slots after the player turned that off come first.
                if (!slots_.pacing().any()) idle_.wait(guard, [this] { return slotted_.empty() && !slot_works_; });
                frame = std::move(frames_.front());
                frames_.pop_front();
                works_ = true;
                layer = layer_;
                slotted = slots_.pacing().any();
            }
            @autoreleasepool {
                size_ = frame.world.width ? uint64_t(frame.world.width) << 32 | frame.world.height
                                          : uint64_t(frame.picture.width) << 32 | frame.picture.height;
                failed_ = frame.world.failed;
                double at;
                if (slotted) {
                    {
                        const std::lock_guard guard(lock_);
                        const double now = CACurrentMediaTime();
                        const Slots::Plan plan = slots_.Next(now, pace_.period());
                        kinds_[plan.kind]++;
                        slotted_.push_back({frame.picture, frame.world.enlarged, plan.at - slots_.interval() / 2});
                        at = pace_.Next(now);
                    }
                    wake_.notify_all();
                } else {
                    // Waits while the display has all it can hold. Nil in the background.
                    id<CAMetalDrawable> drawable = [layer nextDrawable];
                    {
                        const std::lock_guard guard(lock_);
                        at = pace_.Next(CACurrentMediaTime());
                    }
                    if (drawable) Encode(frame.picture, frame.world.enlarged, drawable, at - 0.003); // just before the refresh that is meant
                    else Free(frame.picture);
                }
                WaitUntil(at);
                shown_++;
                frame.shown();
            }
        }
    }

    // Brings the frames with a slot to the display. A thread of its own: the display takes only so many, and the
    // game must not wait for that.
    void SlotLoop() {
        for (;;) {
            Slotted frame;
            CAMetalLayer *layer;
            {
                std::unique_lock guard(lock_);
                slot_works_ = false;
                idle_.notify_all();
                wake_.wait(guard, [this] { return !slotted_.empty(); });
                frame = slotted_.front();
                slotted_.pop_front();
                slot_works_ = true;
                layer = layer_;
            }
            @autoreleasepool {
                if (id<CAMetalDrawable> drawable = [layer nextDrawable]) Encode(frame.picture, frame.enlarged, drawable, frame.at);
                else Free(frame.picture);
                frame.picture = nil;
            }
        }
    }

    // When frames really came on the display, for the log: how even they are is what the player sees.
    void Presented(double time) {
        const std::lock_guard guard(lock_);
        const double step = time - std::exchange(presented_, time);
        if (time <= 0 || step <= 0 || step > 1) return;
        steps_++;
        even_ += std::fabs(step - pace_.period()) < 0.004;
        longest_ = std::max(longest_, step);
        if (time < report_at_) return;
        if (report_at_ > 0)
            HeatLogDebug("screen", "%u frames came on the display, %.0f %% of them %.0f ms after the one before, the longest %.0f ms; "
                         "%u waited for the next slot, %u shown late, %u a slot earlier", steps_, even_ * 100.0 / steps_, pace_.period() * 1000,
                         longest_ * 1000, kinds_[Slots::Plan::kHeld], kinds_[Slots::Plan::kLate], kinds_[Slots::Plan::kEarlier]);
        report_at_ = time + kReportEach;
        steps_ = even_ = 0, longest_ = 0;
        std::fill(std::begin(kinds_), std::end(kinds_), 0u);
    }

    void Encode(id<MTLTexture> picture, bool enlarged, id<CAMetalDrawable> drawable, double at) {
        const std::lock_guard one(encoding_);
        id<MTLCommandBuffer> buffer = [queue_ commandBuffer];
        buffer.label = @"display";
        const bool done = enlarged && drawable.texture.width <= picture.width;
        id<MTLTexture> from = done ? picture : Upscaled(buffer, picture, drawable.texture.width, drawable.texture.height);
        if (id<MTLRenderPipelineState> pipeline = Pipeline(drawable.texture.pixelFormat)) {
            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor new];
            pass.colorAttachments[0].texture = drawable.texture;
            pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> render = [buffer renderCommandEncoderWithDescriptor:pass];
            [render setRenderPipelineState:pipeline];
            [render setFragmentTexture:from atIndex:0];
            [render drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [render endEncoding];
        }
        [buffer presentDrawable:drawable atTime:at];
        if (HeatLogIsDebug()) [drawable addPresentedHandler:^(id<MTLDrawable> done) { Presented(done.presentedTime); }];
        [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
            AddGraphicsTime(done.GPUEndTime - done.GPUStartTime);
            if (done.status == MTLCommandBufferStatusError && errors_++ < kMostErrors)
                HeatLog("screen", "a frame was not shown: %s", done.error.localizedDescription.UTF8String);
            Free(picture);
        }];
        [buffer commit];
    }

    void Free(id<MTLTexture> picture) {
        {
            const std::lock_guard guard(lock_);
            for (Picture &p : pictures_)
                if (p.texture == picture) p.used = false;
        }
        free_.notify_one();
    }

    // For frames without a world of their own, such as films, for a world that MetalFX did not enlarge, and
    // for a render scale above 100 %. The picture in the drawable's size by MetalFX, or as it is where that isn't on or can't do it.
    // The spatial scaler: the temporal one needs the game's motion, which the finished frame lacks.
    id<MTLTexture> Upscaled(id<MTLCommandBuffer> buffer, id<MTLTexture> picture, NSUInteger width, NSUInteger height) {
        if (enlarges_to_ <= 0 || width < picture.width || height < picture.height || (width == picture.width && height == picture.height))
            return picture;
        if (width != scaled_width_ || height != scaled_height_ || picture.width != scaler_.inputWidth ||
            picture.height != scaler_.inputHeight) {
            scaled_width_ = width, scaled_height_ = height;
            scaled_ = nil;
            MTLFXSpatialScalerDescriptor *d = [MTLFXSpatialScalerDescriptor new];
            d.inputWidth = picture.width, d.inputHeight = picture.height;
            d.outputWidth = width, d.outputHeight = height;
            d.colorTextureFormat = picture.pixelFormat;
            d.outputTextureFormat = MTLPixelFormatBGRA8Unorm;
            d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual; // the frame is for a display
            scaler_ = [MTLFXSpatialScalerDescriptor supportsDevice:device_] ? [d newSpatialScalerWithDevice:device_] : nil;
            if (scaler_ && (picture.usage & scaler_.colorTextureUsage) == scaler_.colorTextureUsage) {
                MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                            width:width height:height mipmapped:NO];
                t.usage = scaler_.outputTextureUsage | MTLTextureUsageShaderRead;
                t.storageMode = MTLStorageModePrivate;
                scaled_ = [device_ newTextureWithDescriptor:t];
            }
            HeatLog("screen", "MetalFX from %lux%lu to %lux%lu%s", (unsigned long)picture.width, (unsigned long)picture.height,
                    (unsigned long)width, (unsigned long)height, scaled_ ? "" : ": not possible, shown without");
        }
        if (!scaled_) return picture;
        scaler_.colorTexture = picture;
        scaler_.inputContentWidth = picture.width;
        scaler_.inputContentHeight = picture.height;
        scaler_.outputTexture = scaled_;
        [scaler_ encodeToCommandBuffer:buffer];
        return scaled_;
    }

    id<MTLRenderPipelineState> Pipeline(MTLPixelFormat format) {
        if (pipeline_ || tried_) return pipeline_;
        tried_ = true;
        NSError *error = nil;
        id<MTLLibrary> library = [device_ newLibraryWithSource:@(kDraw) options:nil error:&error];
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:@"corner"];
        d.fragmentFunction = [library newFunctionWithName:@"pixel"];
        d.colorAttachments[0].pixelFormat = format;
        if (d.vertexFunction && d.fragmentFunction) pipeline_ = [device_ newRenderPipelineStateWithDescriptor:d error:&error];
        if (!pipeline_) HeatLog("screen", "no pipeline: %s", error.localizedDescription.UTF8String);
        return pipeline_;
    }

    static void WaitUntil(double seconds) {
        static mach_timebase_info_data_t base;
        if (!base.denom) mach_timebase_info(&base);
        mach_wait_until(uint64_t(seconds * 1e9 * base.denom / base.numer)); // CACurrentMediaTime()'s clock
    }

    const id<MTLDevice> device_;
    const id<MTLCommandQueue> queue_;
    std::mutex lock_; // of all up to the layer
    std::condition_variable wake_, free_, idle_;
    std::deque<Frame> frames_;
    std::deque<Slotted> slotted_;
    bool works_ = false, slot_works_ = false; // the two threads
    std::array<Picture, kMostPictures> pictures_;
    Pace pace_;
    Slots slots_;
    double presented_ = 0, report_at_ = 0, longest_ = 0;
    uint32_t steps_ = 0, even_ = 0, kinds_[4] = {};
    CAMetalLayer *layer_;
    std::atomic<uint64_t> shown_{0}, graphics_us_{0}, size_{0};
    std::atomic<double> enlarges_to_{0};
    std::atomic<bool> failed_{false};
    std::atomic<uint32_t> errors_{0};
    std::mutex encoding_; // of what follows
    id<MTLFXSpatialScaler> scaler_;
    id<MTLTexture> scaled_;
    NSUInteger scaled_width_ = 0, scaled_height_ = 0;
    id<MTLRenderPipelineState> pipeline_;
    bool tried_ = false;
};

PhoneScreen &Phone() {
    static PhoneScreen *screen = new PhoneScreen; // never destroyed: its thread runs to the end
    return *screen;
}

double wanted_rows = 1080; // main thread

} // namespace

Screen &Screen::Shared() { return Phone(); }

} // namespace video

@implementation HeatScreen
+ (Class)layerClass { return CAMetalLayer.class; }

- (void)layoutSubviews {
    [super layoutSubviews];
    CAMetalLayer *layer = (CAMetalLayer *)self.layer;
    const CGFloat scale = self.window.screen.nativeScale ?: UIScreen.mainScreen.nativeScale;
    const CGFloat width = self.bounds.size.width * scale, height = self.bounds.size.height * scale;
    if (width <= 0 || height <= 0) return;
    // 16:9 in the middle; what is beside it stays black.
    const double rows = std::min({video::wanted_rows, double(height), double(width) * 9 / 16});
    const CGSize size = CGSizeMake(std::round(rows * 16 / 9), std::round(rows));
    if (CGSizeEqualToSize(size, layer.drawableSize)) return;
    layer.drawableSize = size;
    HeatLog("screen", "%.0fx%.0f on a screen of %.0fx%.0f", size.width, size.height, width, height);
}
@end

UIView *HeatScreenView(void) {
    static HeatScreen *view;
    if (view) return view;
    view = [HeatScreen new];
    view.backgroundColor = UIColor.blackColor;
    view.userInteractionEnabled = NO;
    CAMetalLayer *layer = (CAMetalLayer *)view.layer;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    layer.opaque = YES;
    layer.contentsGravity = kCAGravityResizeAspect;
    layer.maximumDrawableCount = 3;
    video::Phone().SetLayer(layer);
    return view;
}

void HeatScreenRefreshed(double timestamp, double interval) { video::Phone().Refreshed(timestamp, interval); }

void HeatScreenSetUpscaling(bool on, double scale) {
    video::wanted_rows = 1080 * std::max(1., scale / 100);
    video::Phone().SetUpscaling(on ? std::min(1., scale / 100) : 0);
    [HeatScreenView() setNeedsLayout];
}

HeatScreenStats HeatScreenNow(void) { return video::Phone().Now(); }

void HeatScreenSetRefreshes(int refreshes) { video::Phone().SetRefreshes(refreshes); }

void HeatScreenSetPacing(bool buffer, bool triple, bool hold_late) { video::Phone().SetPacing({buffer, triple, hold_late}); }
