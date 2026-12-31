#include "metal_formats.h"

#include "pixel_formats.h"

namespace gpu {

#define X(name, number) static_assert(MTLPixelFormat##name == number);
HEAT_PIXEL_FORMATS(X)
#undef X

MTLPixelFormat PixelFormat(uint32_t format, uint32_t number) { return MTLPixelFormat(PixelNumber(format, number)); }

bool IsDepth(MTLPixelFormat format) {
    return format == MTLPixelFormatDepth16Unorm || format == MTLPixelFormatDepth32Float ||
           format == MTLPixelFormatDepth32Float_Stencil8 || format == MTLPixelFormatStencil8 ||
           format == MTLPixelFormatX32_Stencil8;
}

bool CanMakeLevels(MTLPixelFormat format) {
    switch (format) {
        case MTLPixelFormatR8Unorm: case MTLPixelFormatRG8Unorm: case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB: case MTLPixelFormatRGB10A2Unorm:
        case MTLPixelFormatR16Unorm: case MTLPixelFormatRG16Unorm: case MTLPixelFormatRGBA16Unorm: case MTLPixelFormatR16Float:
        case MTLPixelFormatRG16Float: case MTLPixelFormatRGBA16Float: case MTLPixelFormatRG11B10Float: return true;
        default: return false;
    }
}

bool SameTexels(MTLPixelFormat a, MTLPixelFormat b) {
    if (a == b) return true;
    const MTLPixelFormat pairs[][2] = {
        {MTLPixelFormatR8Unorm, MTLPixelFormatR8Unorm_sRGB}, {MTLPixelFormatRG8Unorm, MTLPixelFormatRG8Unorm_sRGB},
        {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm_sRGB}, {MTLPixelFormatBC1_RGBA, MTLPixelFormatBC1_RGBA_sRGB},
        {MTLPixelFormatBC2_RGBA, MTLPixelFormatBC2_RGBA_sRGB}, {MTLPixelFormatBC3_RGBA, MTLPixelFormatBC3_RGBA_sRGB},
        {MTLPixelFormatBC7_RGBAUnorm, MTLPixelFormatBC7_RGBAUnorm_sRGB}};
    for (const auto &pair : pairs)
        if ((a == pair[0] && b == pair[1]) || (a == pair[1] && b == pair[0])) return true;
    return false;
}

MTLPixelFormat PlainFormat(MTLPixelFormat format) {
    switch (format) {
        case MTLPixelFormatRGBA8Unorm_sRGB: return MTLPixelFormatRGBA8Unorm;
        case MTLPixelFormatBGRA8Unorm_sRGB: return MTLPixelFormatBGRA8Unorm;
        default: return format;
    }
}

MTLTextureSwizzleChannels Swizzle(const uint8_t s[4]) {
    const auto one = [](uint8_t component) {
        switch (component) {
            case 1: return MTLTextureSwizzleOne;
            case 4: return MTLTextureSwizzleRed;
            case 5: return MTLTextureSwizzleGreen;
            case 6: return MTLTextureSwizzleBlue;
            case 7: return MTLTextureSwizzleAlpha;
            default: return MTLTextureSwizzleZero;
        }
    };
    return MTLTextureSwizzleChannelsMake(one(s[0]), one(s[1]), one(s[2]), one(s[3]));
}

MTLCompareFunction Compare(uint32_t function) {
    constexpr MTLCompareFunction kFunctions[] = {
        MTLCompareFunctionNever, MTLCompareFunctionLess, MTLCompareFunctionEqual, MTLCompareFunctionLessEqual,
        MTLCompareFunctionGreater, MTLCompareFunctionNotEqual, MTLCompareFunctionGreaterEqual, MTLCompareFunctionAlways};
    return kFunctions[function & 7];
}

void SetBlend(MTLRenderPipelineColorAttachmentDescriptor *target, uint32_t control, bool alpha_written) {
    const auto factor = [alpha_written](uint32_t code) {
        switch (code & 31) {
            case 1: return MTLBlendFactorOne;
            case 2: return MTLBlendFactorSourceColor;
            case 3: return MTLBlendFactorOneMinusSourceColor;
            // A program that writes no alpha counts as one that writes 1.
            case 4: return alpha_written ? MTLBlendFactorSourceAlpha : MTLBlendFactorOne;
            case 5: return alpha_written ? MTLBlendFactorOneMinusSourceAlpha : MTLBlendFactorZero;
            case 6: return MTLBlendFactorDestinationAlpha;
            case 7: return MTLBlendFactorOneMinusDestinationAlpha;
            case 8: return MTLBlendFactorDestinationColor;
            case 9: return MTLBlendFactorOneMinusDestinationColor;
            case 10: return MTLBlendFactorSourceAlphaSaturated;
            case 13: return MTLBlendFactorBlendColor;
            case 14: return MTLBlendFactorOneMinusBlendColor;
            case 15: return MTLBlendFactorSource1Color;
            case 16: return MTLBlendFactorOneMinusSource1Color;
            case 17: return MTLBlendFactorSource1Alpha;
            case 18: return MTLBlendFactorOneMinusSource1Alpha;
            case 19: return MTLBlendFactorBlendAlpha;
            case 20: return MTLBlendFactorOneMinusBlendAlpha;
            default: return MTLBlendFactorZero;
        }
    };
    const auto operation = [](uint32_t code) {
        switch (code & 7) {
            case 1: return MTLBlendOperationSubtract;
            case 2: return MTLBlendOperationMin;
            case 3: return MTLBlendOperationMax;
            case 4: return MTLBlendOperationReverseSubtract;
            default: return MTLBlendOperationAdd;
        }
    };
    const bool separate = control >> 29 & 1;
    const uint32_t alpha = separate ? control >> 16 : control;
    target.blendingEnabled = YES;
    target.sourceRGBBlendFactor = factor(control);
    target.destinationRGBBlendFactor = factor(control >> 8);
    target.rgbBlendOperation = operation(control >> 5);
    target.sourceAlphaBlendFactor = factor(alpha);
    target.destinationAlphaBlendFactor = factor(alpha >> 8);
    target.alphaBlendOperation = operation(alpha >> 5);
}

id<MTLDepthStencilState> MakeDepthTest(id<MTLDevice> device, const DepthTest &test) {
    MTLDepthStencilDescriptor *d = [MTLDepthStencilDescriptor new];
    d.depthCompareFunction = Compare(test.function);
    d.depthWriteEnabled = test.write;
    if (test.stencil) {
        const auto face = [](const StencilFace &from) {
            constexpr MTLStencilOperation kOperations[] = {
                MTLStencilOperationKeep, MTLStencilOperationZero, MTLStencilOperationReplace,
                MTLStencilOperationIncrementClamp, MTLStencilOperationDecrementClamp, MTLStencilOperationInvert,
                MTLStencilOperationIncrementWrap, MTLStencilOperationDecrementWrap};
            MTLStencilDescriptor *s = [MTLStencilDescriptor new];
            s.stencilCompareFunction = Compare(from.function);
            s.stencilFailureOperation = kOperations[from.fail];
            s.depthStencilPassOperation = kOperations[from.pass];
            s.depthFailureOperation = kOperations[from.depth_fail];
            s.readMask = from.read_mask;
            s.writeMask = from.write_mask;
            return s;
        };
        d.frontFaceStencil = face(test.front);
        d.backFaceStencil = face(test.back);
    }
    return [device newDepthStencilStateWithDescriptor:d];
}

id<MTLSamplerState> MakeSampler(id<MTLDevice> device, const uint32_t descriptor[4], bool compares, uint32_t anisotropy) {
    const gcn::SamplerDescriptor s = gcn::DecodeSampler(descriptor);
    const auto border = [](uint8_t mode) { return mode == 4 || mode == 6; };
    // Type 3 is a colour of the game's own, which Metal cannot do; the edge is closest.
    const bool own_border = s.border_color_type == 3 && !compares;
    const auto address = [&](uint8_t mode) {
        switch (mode) {
            case 0: return MTLSamplerAddressModeRepeat;
            case 1: return MTLSamplerAddressModeMirrorRepeat;
            case 2: return MTLSamplerAddressModeClampToEdge;
            case 4: case 6: return own_border ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeClampToBorderColor;
            default: return MTLSamplerAddressModeMirrorClampToEdge;
        }
    };
    const auto linear = [](uint8_t filter) { return filter == 1 || filter == 3; };
    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.sAddressMode = address(s.clamp_x);
    d.tAddressMode = address(s.clamp_y);
    d.rAddressMode = address(s.clamp_z);
    d.magFilter = linear(s.xy_mag_filter) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.minFilter = linear(s.xy_min_filter) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
    d.mipFilter = s.mip_filter == 0 ? MTLSamplerMipFilterNotMipmapped
                  : s.mip_filter == 1 ? MTLSamplerMipFilterNearest : MTLSamplerMipFilterLinear;
    if (s.xy_mag_filter >= 2 || s.xy_min_filter >= 2) d.maxAnisotropy = anisotropy && s.max_aniso ? anisotropy : 1u << MIN(s.max_aniso, 4);
    if (border(s.clamp_x) || border(s.clamp_y) || border(s.clamp_z))
        d.borderColor = s.border_color_type == 1 ? MTLSamplerBorderColorOpaqueBlack
                        : s.border_color_type == 2 ? MTLSamplerBorderColorOpaqueWhite : MTLSamplerBorderColorTransparentBlack;
    d.lodMinClamp = s.min_lod;
    d.lodMaxClamp = MAX(s.max_lod, s.min_lod);
    if (s.force_unnormalized) {
        // Metal allows this only with one filter, no levels and clamping.
        d.normalizedCoordinates = NO;
        d.minFilter = d.magFilter;
        d.mipFilter = MTLSamplerMipFilterNotMipmapped;
        d.maxAnisotropy = 1;
        const auto clamp = [](MTLSamplerAddressMode mode) {
            return mode == MTLSamplerAddressModeClampToBorderColor ? mode : MTLSamplerAddressModeClampToEdge;
        };
        d.sAddressMode = clamp(d.sAddressMode);
        d.tAddressMode = clamp(d.tAddressMode);
        d.rAddressMode = clamp(d.rAddressMode);
    }
    if (compares) d.compareFunction = Compare(s.depth_compare_func);
    return [device newSamplerStateWithDescriptor:d];
}

} // namespace gpu
