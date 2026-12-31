#include "upscaler.h"

#include "../core/log.h"

#import <MetalFX/MetalFX.h>

namespace gpu {
namespace {
constexpr size_t kMostScalers = 6;
}

id<MTLTexture> Upscaler::Enlarge(Commands &commands, id<MTLTexture> picture, id<MTLTexture> view, uint32_t width, uint32_t height) {
    // Our pictures all have layers (TextureStore::NewTexture), which MetalFX does not take.
    if (picture.textureType != MTLTextureType2D)
        picture = [picture newTextureViewWithPixelFormat:picture.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(0, 1)
                                                  slices:NSMakeRange(0, 1)];
    if (!picture) return nil;
    const std::pair<uint64_t, uint64_t> key{uint64_t(picture.width) << 32 | picture.height,
                                            uint64_t(picture.pixelFormat) << 32 | uint64_t(width) << 16 | height};
    auto at = scalers_.find(key);
    if (at == scalers_.end()) {
        if (scalers_.size() >= kMostScalers) {
            auto oldest = scalers_.begin();
            for (auto i = scalers_.begin(); i != scalers_.end(); ++i)
                if (i->second.used < oldest->second.used) oldest = i;
            scalers_.erase(oldest); // command buffers keep what they use
        }
        MTLFXSpatialScalerDescriptor *d = [MTLFXSpatialScalerDescriptor new];
        d.inputWidth = picture.width, d.inputHeight = picture.height;
        d.outputWidth = width, d.outputHeight = height;
        d.colorTextureFormat = d.outputTextureFormat = picture.pixelFormat;
        // The game's colours are ready for a display but for its curve, which comes after.
        d.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
        id<MTLFXSpatialScaler> scaler = [MTLFXSpatialScalerDescriptor supportsDevice:device_] ? [d newSpatialScalerWithDevice:device_] : nil;
        if (scaler && (picture.usage & scaler.colorTextureUsage) != scaler.colorTextureUsage) scaler = nil;
        HeatLog("render", "MetalFX brings the world from %lux%lu to %ux%u%s", (unsigned long)picture.width, (unsigned long)picture.height,
                width, height, scaler ? "" : ": not possible, the game does it");
        at = scalers_.emplace(key, Scaler{scaler}).first;
    }
    at->second.used = ++uses_;
    id<MTLFXSpatialScaler> scaler = at->second.scaler;
    if (!scaler) return nil;
    const MTLTextureUsage usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead;
    if (large_.width != width || large_.height != height || large_.pixelFormat != picture.pixelFormat || (large_.usage & usage) != usage) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:picture.pixelFormat width:width height:height mipmapped:NO];
        d.usage = usage | MTLTextureUsagePixelFormatView;
        d.storageMode = MTLStorageModePrivate;
        large_ = [device_ newTextureWithDescriptor:d];
        large_.label = @"the world by MetalFX";
        large_view_ = nil;
    }
    if (!large_) return nil;
    const MTLTextureSwizzleChannels order = view.swizzle;
    if (!large_view_ || large_view_.pixelFormat != view.pixelFormat || memcmp(&order, &(const MTLTextureSwizzleChannels &)large_view_.swizzle, sizeof order))
        large_view_ = [large_ newTextureViewWithPixelFormat:view.pixelFormat textureType:MTLTextureType2D levels:NSMakeRange(0, 1)
                                                     slices:NSMakeRange(0, 1) swizzle:order];
    if (!large_view_) return nil;
    scaler.colorTexture = picture;
    scaler.inputContentWidth = picture.width;
    scaler.inputContentHeight = picture.height;
    scaler.outputTexture = large_;
    [scaler encodeToCommandBuffer:commands.Main()];
    return large_view_;
}

} // namespace gpu
