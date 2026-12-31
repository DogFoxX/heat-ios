#include "descriptors.h"

#include <algorithm>
#include <bit>

namespace gcn {

static uint32_t Bits(uint32_t word, uint32_t at, uint32_t count) { return word >> at & ((1u << count) - 1); }

BufferDescriptor DecodeBuffer(const uint32_t w[4]) {
    BufferDescriptor d;
    d.base_address = w[0] | uint64_t(Bits(w[1], 0, 12)) << 32;
    d.stride = Bits(w[1], 16, 14);
    d.swizzled = w[1] >> 31;
    d.num_records = w[2];
    for (uint32_t i = 0; i < 4; i++) d.select[i] = uint8_t(Bits(w[3], i * 3, 3));
    d.number_format = uint8_t(Bits(w[3], 12, 3));
    d.data_format = uint8_t(Bits(w[3], 15, 4));
    d.adds_thread = Bits(w[3], 23, 1);
    return d;
}

ImageDescriptor DecodeImage(const uint32_t w[8]) {
    ImageDescriptor d;
    d.base_address = (w[0] | uint64_t(Bits(w[1], 0, 6)) << 32) << 8;
    d.data_format = uint8_t(Bits(w[1], 20, 6));
    d.num_format = uint8_t(Bits(w[1], 26, 4));
    d.width = Bits(w[2], 0, 14) + 1;
    d.height = Bits(w[2], 14, 14) + 1;
    for (uint32_t i = 0; i < 4; i++) d.dst_sel[i] = uint8_t(Bits(w[3], i * 3, 3));
    d.base_level = Bits(w[3], 12, 4);
    d.last_level = Bits(w[3], 16, 4);
    d.tiling_index = uint8_t(Bits(w[3], 20, 5));
    d.pow2pad = Bits(w[3], 25, 1);
    d.type = uint8_t(Bits(w[3], 28, 4));
    d.depth = Bits(w[4], 0, 13) + 1;
    d.pitch = Bits(w[4], 13, 14) + 1;
    d.base_array = Bits(w[5], 0, 13);
    d.last_array = Bits(w[5], 13, 13);
    d.valid = d.type >= kImage1D;
    if (d.type == kImage2DSamples || d.type == kImage2DSamplesArray) {
        d.num_samples = 1u << std::min(d.last_level, 4u);
        d.base_level = d.last_level = 0;
    }
    d.num_levels = d.last_level + 1;
    // The depth of an array is its number of layers, that of cubes how many there are.
    if (d.type != kImage3D) {
        d.num_layers = d.type == kImageCube ? d.depth * 6 : d.depth;
        if (d.pow2pad) d.num_layers = std::bit_ceil(d.num_layers);
    }
    return d;
}

SamplerDescriptor DecodeSampler(const uint32_t w[4]) {
    SamplerDescriptor d;
    d.clamp_x = uint8_t(Bits(w[0], 0, 3)), d.clamp_y = uint8_t(Bits(w[0], 3, 3)), d.clamp_z = uint8_t(Bits(w[0], 6, 3));
    d.max_aniso = uint8_t(Bits(w[0], 9, 3));
    d.depth_compare_func = uint8_t(Bits(w[0], 12, 3));
    d.force_unnormalized = Bits(w[0], 15, 1);
    d.min_lod = float(Bits(w[1], 0, 12)) / 256;
    d.max_lod = float(Bits(w[1], 12, 12)) / 256;
    d.lod_bias = float(int32_t(w[2] << 18) >> 18) / 256;
    d.xy_mag_filter = uint8_t(Bits(w[2], 20, 2)), d.xy_min_filter = uint8_t(Bits(w[2], 22, 2));
    d.z_filter = uint8_t(Bits(w[2], 24, 2)), d.mip_filter = uint8_t(Bits(w[2], 26, 2));
    d.border_color_type = uint8_t(w[3] >> 30);
    return d;
}

} // namespace gcn
