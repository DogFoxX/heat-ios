// The PS4's numbers for formats, tests and samplers as Metal's.
#pragma once
#import <Metal/Metal.h>

#include "../gcn/descriptors.h"
#include "draw_state.h"

namespace gpu {

MTLPixelFormat PixelFormat(uint32_t format, uint32_t number); // Invalid: Metal has none
bool IsDepth(MTLPixelFormat format);
bool CanMakeLevels(MTLPixelFormat format); // smaller ones from the largest
// Whether views of one kind can be made of a texture of the other without asking for it beforehand.
bool SameTexels(MTLPixelFormat a, MTLPixelFormat b);
MTLPixelFormat PlainFormat(MTLPixelFormat format); // the same without sRGB
MTLTextureSwizzleChannels Swizzle(const uint8_t swizzle[4]);
MTLCompareFunction Compare(uint32_t function);
void SetBlend(MTLRenderPipelineColorAttachmentDescriptor *target, uint32_t control, bool alpha_written);
id<MTLDepthStencilState> MakeDepthTest(id<MTLDevice> device, const DepthTest &test);
id<MTLSamplerState> MakeSampler(id<MTLDevice> device, const uint32_t descriptor[4], bool compares, uint32_t anisotropy = 0); // see graphics_settings.h

} // namespace gpu
