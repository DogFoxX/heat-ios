// MetalFX for the world alone, before the game puts its menus over it.
#pragma once
#import <Metal/Metal.h>

#include "commands.h"

#include <cstdint>
#include <map>
#include <utility>

@protocol MTLFXSpatialScaler;

namespace gpu {

class Upscaler {
  public:
    explicit Upscaler(id<MTLDevice> device) : device_(device) {}
    // `view`: how the program would read the picture. The same enlarged, or nil: MetalFX can't do it.
    id<MTLTexture> Enlarge(Commands &commands, id<MTLTexture> picture, id<MTLTexture> view, uint32_t width, uint32_t height);

  private:
    struct Scaler {
        id<MTLFXSpatialScaler> scaler; // nil: not possible
        uint64_t used = 0;
    };
    id<MTLDevice> device_;
    std::map<std::pair<uint64_t, uint64_t>, Scaler> scalers_; // by size and format; the game changes its size as it goes
    id<MTLTexture> large_, large_view_;
    uint64_t uses_ = 0;
};

} // namespace gpu
