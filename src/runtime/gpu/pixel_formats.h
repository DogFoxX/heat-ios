// Metal's pixel formats by number, for code that also runs where there is no Metal. metal_formats.mm
// compares them with Metal's own.
#pragma once
#include <cstdint>

namespace gpu {

#define HEAT_PIXEL_FORMATS(X) \
    X(Invalid, 0) X(R8Unorm, 10) X(R8Unorm_sRGB, 11) X(R8Snorm, 12) X(R8Uint, 13) X(R8Sint, 14) X(R16Unorm, 20) \
    X(R16Snorm, 22) X(R16Uint, 23) X(R16Sint, 24) X(R16Float, 25) X(RG8Unorm, 30) X(RG8Unorm_sRGB, 31) X(RG8Snorm, 32) \
    X(RG8Uint, 33) X(RG8Sint, 34) X(B5G6R5Unorm, 40) X(BGR5A1Unorm, 43) X(R32Uint, 53) X(R32Sint, 54) X(R32Float, 55) \
    X(RG16Unorm, 60) X(RG16Snorm, 62) X(RG16Uint, 63) X(RG16Sint, 64) X(RG16Float, 65) X(RGBA8Unorm, 70) \
    X(RGBA8Unorm_sRGB, 71) X(RGBA8Snorm, 72) X(RGBA8Uint, 73) X(RGBA8Sint, 74) X(RGB10A2Unorm, 90) X(RGB10A2Uint, 91) \
    X(RG11B10Float, 92) X(RGB9E5Float, 93) X(RG32Uint, 103) X(RG32Sint, 104) X(RG32Float, 105) X(RGBA16Unorm, 110) \
    X(RGBA16Snorm, 112) X(RGBA16Uint, 113) X(RGBA16Sint, 114) X(RGBA16Float, 115) X(RGBA32Uint, 123) X(RGBA32Sint, 124) \
    X(RGBA32Float, 125) X(BC1_RGBA, 130) X(BC1_RGBA_sRGB, 131) X(BC2_RGBA, 132) X(BC2_RGBA_sRGB, 133) X(BC3_RGBA, 134) \
    X(BC3_RGBA_sRGB, 135) X(BC4_RUnorm, 140) X(BC4_RSnorm, 141) X(BC5_RGUnorm, 142) X(BC5_RGSnorm, 143) X(BC6H_RGBFloat, 150) \
    X(BC6H_RGBUfloat, 151) X(BC7_RGBAUnorm, 152) X(BC7_RGBAUnorm_sRGB, 153) X(Depth16Unorm, 250) \
    X(Depth32Float_Stencil8, 260)

namespace pixel {
enum Number : uint16_t {
#define X(name, number) name = number,
    HEAT_PIXEL_FORMATS(X)
#undef X
};
}

// For a format of the PS4. Invalid: Metal has none.
pixel::Number PixelNumber(uint32_t format, uint32_t number);

} // namespace gpu
