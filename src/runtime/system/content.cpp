// Additional content and PlayGo, the library that says which parts of a game are installed.
#include "system.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../kernel/files.h"

#include <cstring>
#include <filesystem>

using namespace console;

// --- App content --------------------------------------------------------------------------------

namespace {

constexpr int32_t kNotStarted = int32_t(0x80D90001), kParameter = int32_t(0x80D90002), kBusy = int32_t(0x80D90003), kNotFound = int32_t(0x80D90005);
constexpr int32_t kEntitlementEvent = 0x10000003;
constexpr uint32_t kInstalled = 4;
bool started = false;

struct Dlc {
    char label[17], padding[3];
    uint32_t status;
};
static_assert(sizeof(Dlc) == 24);

} // namespace

PS4(int32_t, sceAppContentInitialize) {
    if (started) return kBusy;
    started = true;
    if (!setup.dlc.empty()) PushSystemEvent(kEntitlementEvent);
    return 0;
}

PS4(int32_t, sceAppContentAppParamGetInt, int32_t what, int32_t *value) {
    if (!value || what < 0 || what > 4) return kParameter;
    *value = what == 0 ? 3 : setup.user_defined[what - 1]; // 0: the full game
    return 0;
}

PS4(int32_t, sceAppContentGetPftFlag, int32_t *flag) {
    if (!flag) return kParameter;
    *flag = 0;
    return 0;
}

PS4(int32_t, sceAppContentGetAddcontInfoList, uint32_t service, Dlc *list, uint32_t most, uint32_t *count) {
    if (!started) return kNotStarted;
    if (service > 7 || (!count && (!list || !most))) return kParameter;
    uint32_t number = 0;
    for (const std::string &id : setup.dlc) { // "UP0006-CUSA15081_00-NFS20DEL00000000": the label is the last part
        if (service != 0 || id.size() < 36) continue; // other services are other regions' games
        if (list && most) {
            if (number == most) break;
            Dlc dlc{};
            memcpy(dlc.label, id.c_str() + 20, 16);
            dlc.status = kInstalled;
            list[number] = dlc;
        }
        number++;
    }
    if (count) *count = number;
    HeatLogDebug("content", "%u DLC told to the game (service %u)", number, service);
    return 0;
}

// The images of Heat's DLC can only be opened with a console's keys (docs/PKG.md).
PS4(int32_t, sceAppContentAddcontMount, uint32_t service, const char *label) {
    if (!started) return kNotStarted;
    if (!label) return kParameter;
    HeatLog("content", "the game wants to open the DLC %.16s (service %u), which cannot be read", label, service);
    return kNotFound;
}
PS4(int32_t, sceAppContentAddcontUnmount) { return kNotFound; }

namespace {
void ClearTemporary() {
    std::error_code error;
    const std::filesystem::path folder(reinterpret_cast<const char8_t *>(setup.temporary.c_str()));
    std::filesystem::remove_all(folder, error);
    std::filesystem::create_directories(folder, error);
}
} // namespace

PS4(int32_t, sceAppContentTemporaryDataMount2, uint32_t options, char *place) {
    if (!started) return kNotStarted;
    if (!place) return kParameter;
    if (options & 1) ClearTemporary();
    kernel::Files::Get().Unmount("/temp0");
    kernel::Files::Get().Mount("/temp0", kernel::FolderVolume(setup.temporary, true));
    memset(place, 0, 16);
    strcpy(place, "/temp0");
    return 0;
}
PS4(int32_t, sceAppContentTemporaryDataFormat) {
    ClearTemporary();
    return 0;
}

// --- PlayGo -------------------------------------------------------------------------------------

namespace {

constexpr int32_t kGoArgument = int32_t(0x80B20004), kGoNotStarted = int32_t(0x80B20005), kGoStarted = int32_t(0x80B20006), kGoHandle = int32_t(0x80B20009),
                  kGoPointer = int32_t(0x80B2000A), kGoSize = int32_t(0x80B2000B), kGoChunk = int32_t(0x80B2000C), kGoUnsupported = int32_t(0x80B2000E);

struct Chunks { // of playgo-chunk.dat
    bool started = false;
    std::vector<uint64_t> bytes;
    int32_t speed = 2; // full
    uint64_t languages = 0;
} go;

template <class T> T Get(size_t at) {
    T value{};
    if (at + sizeof(T) <= setup.chunks.size()) memcpy(&value, setup.chunks.data() + at, sizeof(T));
    return value;
}

void ReadChunks() {
    go.bytes.clear();
    if (Get<uint32_t>(0) != 0x6F676C70) return; // "plgo"
    const uint16_t count = Get<uint16_t>(0x0A);
    const uint32_t chunks = Get<uint32_t>(0xC0), lists = Get<uint32_t>(0xC8), parts = Get<uint32_t>(0xD8), parts_bytes = Get<uint32_t>(0xDC);
    for (uint32_t i = 0; i < count; i++) {
        const size_t chunk = chunks + 32ull * i;
        uint64_t total = 0;
        for (uint32_t j = 0; j < Get<uint16_t>(chunk + 0x0E); j++) {
            const uint32_t part = Get<uint16_t>(lists + Get<uint32_t>(chunk + 0x18) + 2 * j);
            if (part * 16 < parts_bytes) total += Get<uint64_t>(parts + 16ull * part + 8) & 0xFFFFFFFFFFFF;
        }
        go.bytes.push_back(total);
    }
}

int32_t GoCheck(uint32_t handle, bool pointers = true, uint32_t count = 1) {
    if (handle != 1) return kGoHandle;
    if (!pointers) return kGoPointer;
    if (!count) return kGoSize;
    return go.started ? 0 : kGoNotStarted;
}

} // namespace

static const core::Reset reset([] { started = false, go = {}; });

PS4(int32_t, scePlayGoInitialize, const uint64_t *parameters) {
    if (!parameters || !parameters[0]) return kGoPointer;
    if (uint32_t(parameters[1]) < 0x200000) return kGoSize;
    if (go.started) return kGoStarted;
    ReadChunks();
    go.languages = 1ull << (63 - setup.language);
    go.started = true;
    HeatLogDebug("content", "%zu parts, all installed", go.bytes.size());
    return 0;
}
PS4(int32_t, scePlayGoTerminate) {
    if (!go.started) return kGoNotStarted;
    go.started = false;
    return 0;
}
PS4(int32_t, scePlayGoOpen, uint32_t *handle, const void *parameters) {
    if (!handle) return kGoPointer;
    if (parameters) return kGoArgument;
    if (!go.started) return kGoNotStarted;
    if (go.bytes.empty()) return kGoUnsupported;
    *handle = 1;
    return 0;
}
PS4(int32_t, scePlayGoClose, uint32_t handle) { return GoCheck(handle); }
PS4(int32_t, scePlayGoGetLocus, uint32_t handle, const uint16_t *chunks, uint32_t count, int8_t *where) {
    if (const int32_t error = GoCheck(handle, chunks && where, count)) return error;
    for (uint32_t i = 0; i < count; i++) {
        const bool there = chunks[i] < go.bytes.size();
        where[i] = there ? 3 : 0; // 3: on the fast disk
        if (!there) return kGoChunk;
    }
    return 0;
}
PS4(int32_t, scePlayGoGetProgress, uint32_t handle, const uint16_t *chunks, uint32_t count, uint64_t *progress) {
    if (const int32_t error = GoCheck(handle, chunks && progress, count)) return error;
    uint64_t total = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (chunks[i] >= go.bytes.size()) return kGoChunk;
        total += go.bytes[chunks[i]];
    }
    progress[0] = progress[1] = total;
    return 0;
}
PS4(int32_t, scePlayGoGetToDoList, uint32_t handle, void *list, uint32_t most, uint32_t *count) {
    if (const int32_t error = GoCheck(handle, list && count, most)) return error;
    *count = 0;
    return 0;
}
PS4(int32_t, scePlayGoGetInstallSpeed, uint32_t handle, int32_t *speed) {
    if (const int32_t error = GoCheck(handle, speed)) return error;
    *speed = go.speed;
    return 0;
}
PS4(int32_t, scePlayGoSetInstallSpeed, uint32_t handle, int32_t speed) {
    if (const int32_t error = GoCheck(handle)) return error;
    if (speed < 0 || speed > 2) return kGoArgument;
    go.speed = speed;
    return 0;
}
PS4(int32_t, scePlayGoGetLanguageMask, uint32_t handle, uint64_t *mask) {
    if (const int32_t error = GoCheck(handle, mask)) return error;
    *mask = go.languages;
    return 0;
}
PS4(int32_t, scePlayGoSetLanguageMask, uint32_t handle, uint64_t mask) {
    if (const int32_t error = GoCheck(handle)) return error;
    go.languages = mask;
    return 0;
}
