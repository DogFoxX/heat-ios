#include "pixel_formats.h"

#include "draw_state.h"

namespace gpu {

pixel::Number PixelNumber(uint32_t format, uint32_t number) {
    const auto pick = [number](pixel::Number unorm, pixel::Number snorm, pixel::Number uint, pixel::Number sint,
                               pixel::Number real, pixel::Number srgb = pixel::Invalid) {
        switch (number) {
            case 0: return unorm;
            case 1: case 6: return snorm;
            case kUint: return uint;
            case kSint: return sint;
            case kFloat: return real;
            case kSrgb: return srgb;
            default: return pixel::Invalid;
        }
    };
    constexpr pixel::Number kNone = pixel::Invalid;
    switch (format) {
        case 1: return pick(pixel::R8Unorm, pixel::R8Snorm, pixel::R8Uint, pixel::R8Sint, kNone, pixel::R8Unorm_sRGB);
        case 2: return pick(pixel::R16Unorm, pixel::R16Snorm, pixel::R16Uint, pixel::R16Sint, pixel::R16Float);
        case 3: return pick(pixel::RG8Unorm, pixel::RG8Snorm, pixel::RG8Uint, pixel::RG8Sint, kNone, pixel::RG8Unorm_sRGB);
        case 4: return pick(pixel::R32Uint, kNone, pixel::R32Uint, pixel::R32Sint, pixel::R32Float);
        case 5: return pick(pixel::RG16Unorm, pixel::RG16Snorm, pixel::RG16Uint, pixel::RG16Sint, pixel::RG16Float);
        case 6: case 7: return pixel::RG11B10Float;
        case 8: case 9: return number == kUint || number == kSint ? pixel::RGB10A2Uint : pixel::RGB10A2Unorm;
        case 10: return pick(pixel::RGBA8Unorm, pixel::RGBA8Snorm, pixel::RGBA8Uint, pixel::RGBA8Sint, kNone, pixel::RGBA8Unorm_sRGB);
        case 11: return pick(pixel::RG32Uint, kNone, pixel::RG32Uint, pixel::RG32Sint, pixel::RG32Float);
        case 12: return pick(pixel::RGBA16Unorm, pixel::RGBA16Snorm, pixel::RGBA16Uint, pixel::RGBA16Sint, pixel::RGBA16Float);
        case 14: return pick(pixel::RGBA32Uint, kNone, pixel::RGBA32Uint, pixel::RGBA32Sint, pixel::RGBA32Float);
        case 16: return pixel::B5G6R5Unorm;
        case 17: return pixel::BGR5A1Unorm;
        case 34: return pixel::RGB9E5Float;
        case 35: return number == kSrgb ? pixel::BC1_RGBA_sRGB : pixel::BC1_RGBA;
        case 36: return number == kSrgb ? pixel::BC2_RGBA_sRGB : pixel::BC2_RGBA;
        case 37: return number == kSrgb ? pixel::BC3_RGBA_sRGB : pixel::BC3_RGBA;
        case 38: return number == 1 ? pixel::BC4_RSnorm : pixel::BC4_RUnorm;
        case 39: return number == 1 ? pixel::BC5_RGSnorm : pixel::BC5_RGUnorm;
        case 40: return number == 1 ? pixel::BC6H_RGBFloat : pixel::BC6H_RGBUfloat;
        case 41: return number == kSrgb ? pixel::BC7_RGBAUnorm_sRGB : pixel::BC7_RGBAUnorm;
        default: return kNone;
    }
}

} // namespace gpu
