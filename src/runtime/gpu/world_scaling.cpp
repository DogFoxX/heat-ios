#include "world_scaling.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gpu {
namespace {

constexpr uint32_t kGroup = 64;   // pixels in a row that a group makes
constexpr uint32_t kConstants = 26; // that the program uses

bool Is(uint32_t word, float value) {
    float is;
    memcpy(&is, &word, 4);
    return std::abs(is - value) <= std::abs(value) * 1e-4f;
}

} // namespace

bool FindWorldScaling(const ShaderLibrary &shaders, const ShaderStage &stage, const uint32_t groups[3], const GuestMemory &memory,
                      WorldScaling *found) {
    // Quick for all others: a group per 64 pixels of each row of a frame.
    if (groups[0] < 8 || groups[1] < 256 || groups[2] != 1) return false;
    const std::vector<gcn::Resource> &all = stage.program->resources();
    struct Size {
        uint32_t resource, width, height;
    } pictures[3];
    struct Numbers {
        uint32_t resource;
        uint64_t address, bytes;
    } constants[5];
    uint32_t read = 0, written = 0, buffers = 0, constant_buffers = 0;
    WorldScaling s;
    bool columns = false, rows = false, weights = false;
    for (uint32_t i = 0; i < all.size(); i++) {
        if (all[i].kind == gcn::Resource::kImage) {
            gcn::ImageDescriptor picture;
            Surface surface;
            if (!shaders.Image(stage, i, &picture) || !Describe(picture, &surface)) return false;
            if (all[i].storage) written++, s.to_width = surface.width, s.to_height = surface.height;
            else if (read < 3) pictures[read++] = {i, surface.width, surface.height};
            else return false;
        }
    }
    if (read != 3 || written != 1 || s.to_height != groups[1] || (s.to_width + kGroup - 1) / kGroup != groups[0]) return false;
    for (uint32_t i = 0; i < all.size(); i++) {
        gcn::BufferDescriptor d;
        if (all[i].kind != gcn::Resource::kBuffer && all[i].kind != gcn::Resource::kConstants) continue;
        if (++buffers > 5 || all[i].written || !shaders.Buffer(stage, i, &d)) return false;
        const uint64_t bytes = d.size_bytes();
        if (all[i].kind == gcn::Resource::kConstants && !all[i].indexed) { // the tables are read at places that it works out
            if (bytes >= kConstants * 4) constants[constant_buffers++] = {i, d.base_address, bytes};
        } else if (bytes == groups[0] * 8ull) columns = true, s.columns = i;
        else if (bytes == groups[1] * 8ull) rows = true, s.rows = i;
        else if (bytes == s.to_width * 8ull) weights = true, s.weights = i;
        else s.places = i;
    }
    if (buffers != 5 || !columns || !rows || !weights) return false;
    // The constants say how large the world is, which of the pictures is as large.
    bool good = false;
    for (uint32_t n = 0; n < constant_buffers && !good; n++) {
        s.constants = constants[n].resource;
        s.constant_count = uint32_t(std::min<uint64_t>(constants[n].bytes / 4, std::size(s.constant_words)));
        const void *words = memory.At(constants[n].address, s.constant_count * 4);
        if (!words) continue;
        memcpy(s.constant_words, words, s.constant_count * 4);
        const uint32_t *c = s.constant_words;
        for (const Size &p : pictures) {
            if (good || !Is(c[0], float(p.width)) || !Is(c[1], float(p.height)) || !Is(c[2], 1.f / float(p.width)) ||
                !Is(c[3], 1.f / float(p.height)) || !Is(c[8], float(s.to_width)) || !Is(c[9], float(s.to_height)))
                continue;
            good = true;
            s.world = p.resource, s.width = p.width, s.height = p.height;
            for (const Size &other : pictures)
                if (other.resource != p.resource) (other.height == 1 ? s.curve : s.menus) = other.resource;
        }
    }
    if (!good) return false;
    *found = s;
    return true;
}

} // namespace gpu
