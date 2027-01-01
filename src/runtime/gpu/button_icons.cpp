#include "button_icons.h"
#include "graphics_settings.h"

#include <cstring>

namespace gpu {
namespace {

struct Icon {
    uint64_t hash;
    uint32_t bytes, offset;
};
constexpr size_t kHead = 8;

Icon At(const uint8_t *file, uint32_t i) {
    Icon icon;
    memcpy(&icon, file + kHead + i * sizeof icon, sizeof icon);
    return icon;
}

} // namespace

bool ButtonIcons::Open(const void *file, size_t bytes) {
    const auto *from = static_cast<const uint8_t *>(file);
    uint32_t count = 0;
    if (!from || bytes < kHead || memcmp(from, "HBI1", 4)) return false;
    memcpy(&count, from + 4, 4);
    if (count > (bytes - kHead) / sizeof(Icon)) return false;
    for (uint32_t i = 0; i < count; i++) {
        const Icon icon = At(from, i);
        if (icon.offset > bytes || icon.bytes > bytes - icon.offset) return false;
    }
    file_ = from, count_ = count;
    return true;
}

const uint8_t *ButtonIcons::Find(const uint8_t *blocks, size_t bytes) const {
    uint64_t hash = 0xCBF29CE484222325; // FNV-1a
    for (size_t i = 0; i < bytes; i++) hash = (hash ^ blocks[i]) * 0x100000001B3;
    for (uint32_t i = 0; i < count_; i++)
        if (const Icon icon = At(file_, i); icon.hash == hash && icon.bytes == bytes) return file_ + icon.offset;
    return nullptr;
}

} // namespace gpu

extern "C" void HeatGraphicsSetButtonIcons(const void *file, unsigned long bytes) {
    if (!file) return void(gpu::wanted_icons = nullptr);
    static gpu::ButtonIcons icons;
    static const bool good = icons.Open(file, bytes);
    if (good) gpu::wanted_icons = &icons;
}
