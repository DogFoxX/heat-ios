#include "modules.h"

#include "../content/crypto.h"
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "errors.h"
#include "memory.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>

namespace kernel {
namespace {

// "/app0/sce_module/libc.prx" as "libc".
std::string Bare(const std::string &file) {
    std::string name = file.substr(file.find_last_of("/\\") + 1);
    for (const char *ending : {".prx", ".sprx", ".elf", ".self"})
        if (name.ends_with(ending)) {
            name.resize(name.size() - strlen(ending));
            break;
        }
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(tolower(c)); });
    return name;
}

uint64_t In(std::span<const GameModule::Export> exports, const char *name, const std::string &id) {
    for (const auto &e : exports)
        if (id == e.id || !strcmp(name, e.id)) return e.place;
    return 0;
}

} // namespace

Modules &Modules::Get() {
    static Modules modules;
    return modules;
}

int32_t Modules::Find(const std::string &file) const {
    const std::string wanted = Bare(file);
    for (size_t i = 0; i < game.modules.size(); i++)
        if (Bare(game.modules[i].name) == wanted) return int32_t(i);
    return -1;
}

int32_t Modules::Holding(uint64_t address) const {
    if (!address) return 0; // the game asks for its own this way
    for (size_t i = 0; i < game.modules.size(); i++)
        for (const auto &segment : game.modules[i].segments)
            if (address - At(segment.place) < segment.bytes) return int32_t(i);
    return -1;
}

void Modules::Start(int32_t number) {
    {
        std::lock_guard hold(lock_);
        if (started_[size_t(number)]) return;
        started_[size_t(number)] = true;
    }
    const GameModule &module = game.modules[size_t(number)];
    HeatLog("game", "%s starts", module.name);
    for (const uint64_t function : module.starts) guest::Call(At(function));
}

// The first 8 bytes of the SHA-1 of the name and a fixed text, as base64 with + and -.
std::string Modules::Id(const char *name) {
    static constexpr uint8_t kText[16] = {0x51, 0x8D, 0x64, 0xA6, 0x35, 0xDE, 0xD8, 0xC1, 0xE6, 0xB0, 0x39, 0xB1, 0xC3, 0xE5, 0x52, 0x30};
    std::string text(name);
    text.append(reinterpret_cast<const char *>(kText), sizeof kText);
    const auto digest = content::Sha1(text.data(), text.size());
    uint64_t value;
    memcpy(&value, digest.data(), 8);
    std::string id;
    for (int bit = 58; bit > -6; bit -= 6)
        id += "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-"[(bit >= 0 ? value >> bit : value << -bit) & 63];
    return id;
}

uint64_t Modules::Symbol(int32_t number, const char *name) const {
    const std::string id = Id(name);
    if (number > 0) {
        const uint64_t place = In(game.modules[size_t(number)].exports, name, id);
        return place ? At(place) : 0;
    }
    for (const GameModule &module : game.modules)
        if (const uint64_t place = In(module.exports, name, id)) return At(place);
    const uint64_t place = In(game.system, name, id);
    return place ? At(place) : 0;
}

} // namespace kernel

using namespace kernel;

namespace {

struct SegmentInfo {
    uint64_t address;
    uint32_t bytes;
    int32_t protection;
};
struct ModuleInfo {
    uint64_t size;
    char name[256];
    SegmentInfo segments[4];
    uint32_t count;
    uint8_t fingerprint[20];
};
static_assert(sizeof(ModuleInfo) == 352);
struct ModuleInfoEx {
    uint64_t size;
    char name[256];
    int32_t id;
    uint32_t variables_index;
    uint64_t variables_start;
    uint32_t variables_start_bytes, variables_bytes, variables_offset, variables_alignment;
    uint64_t start, stop, reserved[2], frame_index, frames;
    uint32_t frame_index_bytes, frames_bytes;
    SegmentInfo segments[4];
    uint32_t count;
};
static_assert(sizeof(ModuleInfoEx) == 424);
struct UnwindInfo {
    uint64_t size;
    char name[256];
    uint64_t frame_index, frames, frames_bytes, start, bytes;
};
static_assert(sizeof(UnwindInfo) == 304);

uint32_t Segments(const GameModule &module, SegmentInfo *to) {
    uint32_t count = 0;
    for (const auto &segment : module.segments) to[count++] = {Modules::Get().At(segment.place), uint32_t(segment.bytes), segment.protection};
    return count;
}

template <class T> void Begin(T *info, const GameModule &module) {
    memset(info, 0, sizeof *info);
    info->size = sizeof *info;
    strncpy(info->name, module.name, sizeof info->name - 1);
}

int32_t Unwind(uint64_t address, int32_t flags, UnwindInfo *info) {
    if (!info) return kFault;
    if (flags >= 3) return memset(info, 0, sizeof *info), kInvalid;
    const Modules &modules = Modules::Get();
    const int32_t number = modules.Holding(address);
    if (number < 0) return kNoProcess;
    const GameModule &module = game.modules[size_t(number)];
    Begin(info, module);
    info->frame_index = modules.At(module.frame_index), info->frames = modules.At(module.frames), info->frames_bytes = module.frames_bytes;
    info->start = modules.At(module.segments[0].place), info->bytes = module.segments[0].bytes;
    return kOk;
}

} // namespace

PS4(int32_t, sceKernelLoadStartModule, const char *file, uint64_t, uint64_t, uint32_t, uint64_t, int32_t *result) {
    if (!file) return Sce(kFault);
    if (result) *result = 0;
    const int32_t number = Modules::Get().Find(file);
    if (number < 0) {
        HeatLog("game", "\"%s\" was not translated", file);
        return Sce(kNoEntry);
    }
    Modules::Get().Start(number);
    return number;
}
PS4(int32_t, sceKernelStopUnloadModule, int32_t, uint64_t, uint64_t, uint32_t, uint64_t, int32_t *result) {
    if (result) *result = 0;
    return 0;
}
PS4(int32_t, sceKernelDlsym, int32_t number, const char *name, uint64_t *address) {
    if (!name || !address) return Sce(kFault);
    if (number >= int32_t(game.modules.size())) return Sce(kNoProcess);
    const uint64_t found = Modules::Get().Symbol(number, name);
    if (!found) return HeatLog("game", "function \"%s\" was not found", name), Sce(kNoProcess);
    *address = found;
    return 0;
}

PS4(int32_t, sceKernelGetModuleList, int32_t *to, uint64_t most, uint64_t *count) {
    if (!count || (most && !to)) return Sce(kFault);
    *count = game.modules.size();
    if (*count > most) return Sce(kNoMemory);
    for (size_t i = 0; i < *count; i++) to[i] = int32_t(i);
    return 0;
}
PS4(int32_t, sceKernelGetModuleInfo2, int32_t number, ModuleInfo *info) {
    if (!info) return Sce(kFault);
    if (number < 0 || size_t(number) >= game.modules.size()) return Sce(kNoProcess);
    Begin(info, game.modules[size_t(number)]);
    info->count = Segments(game.modules[size_t(number)], info->segments);
    return 0;
}
PS4(int32_t, sceKernelGetModuleInfoFromAddr, uint64_t address, int32_t flags, ModuleInfoEx *info) {
    if (!info) return Sce(kFault);
    if (flags >= 3) return memset(info, 0, sizeof *info), Sce(kInvalid);
    const Modules &modules = Modules::Get();
    const int32_t number = modules.Holding(address);
    if (number < 0) return Sce(kNoProcess);
    const GameModule &module = game.modules[size_t(number)];
    Begin(info, module);
    info->id = number;
    info->frame_index = modules.At(module.frame_index), info->frame_index_bytes = uint32_t(module.frame_index_bytes);
    info->frames = modules.At(module.frames), info->frames_bytes = uint32_t(module.frames_bytes);
    info->count = Segments(module, info->segments);
    return 0;
}
PS4(int32_t, sceKernelGetModuleInfoForUnwind, uint64_t address, int32_t flags, UnwindInfo *info) { return Sce(Unwind(address, flags, info)); }
PS4(int32_t, sceSysmoduleGetModuleInfoForUnwind, uint64_t address, int32_t flags, UnwindInfo *info) {
    const int32_t error = Unwind(address, flags, info);
    if (!error && !strncmp(info->name, "lib", 3)) memset(info->name, 0, sizeof info->name); // not told for Sony's
    return Sce(error);
}
PS4(int32_t, sceKernelInternalMemoryGetModuleSegmentInfo, uint64_t, uint64_t address, SegmentInfo *info) {
    if (!info) return Sce(kFault);
    const int32_t number = Modules::Get().Holding(address);
    if (number < 0) return Sce(kNoProcess);
    SegmentInfo segments[4];
    Segments(game.modules[size_t(number)], segments);
    *info = segments[0];
    return 0;
}

// --- Sony's libraries by number. Ours are always there; a few come with the game.

namespace {

constexpr int32_t kUnknownLibrary = int32_t(0x805A1000), kNotLoaded = int32_t(0x805A1001);
std::mutex libraries_lock;
std::map<uint32_t, int> libraries;
const core::Reset reset([] { libraries.clear(); });

int32_t LoadLibrary(uint32_t id) {
    if (!(id & 0x7FFFFFFF) || id == 0x80) return kUnknownLibrary; // 0x80, JSON: gone with version 3
    const char *file = id == 0x38 ? "libSceFace" : id == 0x93 ? "libSceHand" : id == 0x86 ? "libSceS3DConversion" : nullptr;
    HeatLogDebug("game", "loads library %#x", id);
    if (file)
        if (const int32_t number = Modules::Get().Find(file); number >= 0) Modules::Get().Start(number);
    std::lock_guard hold(libraries_lock);
    libraries[id]++;
    return 0;
}

} // namespace

PS4(int32_t, sceSysmoduleLoadModule, uint16_t id) { return LoadLibrary(id); }
PS4(int32_t, sceSysmoduleLoadModuleInternalWithArg, uint32_t id, uint64_t, uint64_t, uint64_t more, int32_t *result) {
    if (more) return kUnknownLibrary;
    if (result) *result = 0;
    return LoadLibrary(id);
}
PS4(int32_t, sceSysmoduleIsLoaded, uint16_t id) {
    std::lock_guard hold(libraries_lock);
    return !id ? kUnknownLibrary : libraries.contains(id) ? 0 : kNotLoaded;
}
PS4(int32_t, sceSysmoduleUnloadModule, uint16_t id) {
    std::lock_guard hold(libraries_lock);
    const auto found = libraries.find(id);
    if (found == libraries.end()) return id ? kNotLoaded : kUnknownLibrary;
    if (!--found->second) libraries.erase(found);
    return 0;
}
