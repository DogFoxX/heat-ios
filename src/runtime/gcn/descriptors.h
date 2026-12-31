// What a program finds in its registers and in memory about buffers, pictures and samplers ("V#",
// "T#" and "S#"). Layouts: AMD, "Sea Islands Series 3D Registers".
#pragma once
#include <cstdint>

namespace gcn {

// What a component reads: 0, 1, or one of the four in memory.
enum Select : uint8_t { kSelect0 = 0, kSelect1 = 1, kSelectX = 4, kSelectY, kSelectZ, kSelectW };
enum ImageType : uint8_t { kImage1D = 8, kImage2D, kImage3D, kImageCube, kImage1DArray, kImage2DArray, kImage2DSamples, kImage2DSamplesArray };
// Of buffers and pictures; pictures have more.
enum NumberFormat : uint8_t { kUnorm = 0, kSnorm, kUscaled, kSscaled, kUint, kSint, kSnormNz, kFloat, kSrgb = 9 };
enum DataFormat : uint8_t {
    kInvalid = 0, k8, k16, k8_8, k32, k16_16, k10_11_11, k11_11_10, k10_10_10_2, k2_10_10_10, k8_8_8_8, k32_32, k16_16_16_16, k32_32_32, k32_32_32_32
};

struct BufferDescriptor {
    uint64_t base_address = 0;
    uint32_t stride = 0;
    uint32_t num_records = 0; // of `stride` bytes each, or bytes
    uint8_t select[4] = {};
    uint8_t number_format = 0, data_format = 0;
    bool swizzled = false, adds_thread = false;

    uint64_t size_bytes() const { return stride ? uint64_t(stride) * num_records : num_records; }
    bool bound() const { return base_address && num_records; }
};

struct ImageDescriptor {
    uint64_t base_address = 0;
    uint32_t width = 1, height = 1, depth = 1, pitch = 1;
    uint32_t base_level = 0, last_level = 0, base_array = 0, last_array = 0;
    uint32_t num_levels = 1, num_layers = 1, num_samples = 1;
    uint8_t type = 0; // ImageType
    uint8_t data_format = 0, num_format = 0;
    uint8_t dst_sel[4] = {};
    uint8_t tiling_index = 0;
    bool pow2pad = false;
    bool valid = false;
};

struct SamplerDescriptor {
    uint8_t clamp_x = 0, clamp_y = 0, clamp_z = 0;
    uint8_t max_aniso = 0, depth_compare_func = 0;
    uint8_t xy_mag_filter = 0, xy_min_filter = 0, z_filter = 0, mip_filter = 0;
    uint8_t border_color_type = 0;
    bool force_unnormalized = false;
    float lod_bias = 0, min_lod = 0, max_lod = 0;
};

BufferDescriptor DecodeBuffer(const uint32_t words[4]);
ImageDescriptor DecodeImage(const uint32_t words[8]);
SamplerDescriptor DecodeSampler(const uint32_t words[4]);

} // namespace gcn
