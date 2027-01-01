// Saves: each is a folder of files that the game opens under /savedata0, with its title and texts in
// sce_sys/param.bin and its picture in sce_sys/icon0.png.
//
// While a save is open for writing, a copy of how it was before lies beside it ("sce_before_<name>").
// If the app ends in between, RepairSaves puts the copy back.
#include "dialog.h"
#include "system.h"

#include "../content/package.h"
#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../kernel/files.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>

using namespace console;
namespace fs = std::filesystem;

namespace {

constexpr int32_t kParameter = int32_t(0x809F0000), kNotStarted = int32_t(0x809F0001), kBusy = int32_t(0x809F0003), kNotMounted = int32_t(0x809F0004),
                  kExists = int32_t(0x809F0007), kNotFound = int32_t(0x809F0008), kInternal = int32_t(0x809F000F), kFull = int32_t(0x809F0010),
                  kNoMemorySave = int32_t(0x809F0022);
constexpr uint64_t kBlock = 32768, kMostBlocks = 32768;
constexpr const char *kBefore = "sce_before_", *kMemory = "sce_sdmemory";

struct Texts {
    char title[128], subtitle[128], detail[1024];
    uint32_t number;
    int32_t padding;
    int64_t changed;
    uint8_t reserved[32];
};
static_assert(sizeof(Texts) == 1328);

struct Mounted {
    std::string name;
    bool writable;
    uint64_t blocks;
};

std::mutex lock;
bool started = false;
std::map<int, Mounted> mounts; // by the number in /savedata<n>

std::string PlaceOf(int number) { return "/savedata" + std::to_string(number); }
fs::path Path(const std::string &text) { return fs::path(reinterpret_cast<const char8_t *>(text.c_str())); }
fs::path FolderOf(const std::string &name) { return Path(setup.saves) / Path(name); }

std::string NameAt(uint64_t address) {
    const char *text = guest::At<char>(address);
    if (!text) return "";
    std::string name(text, strnlen(text, 31));
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos || name.starts_with('.')) return "";
    return name;
}

std::vector<uint8_t> ReadAll(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// All of it or nothing: a new file takes the old one's place.
bool WriteAll(const fs::path &path, const void *data, size_t bytes) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    const fs::path fresh = fs::path(path) += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char *>(data), std::streamsize(bytes));
        if (!out) return false;
    }
    fs::rename(fresh, path, error);
    return !error;
}

bool Exists(const fs::path &save) {
    std::error_code error;
    return fs::exists(save / "sce_sys/param.bin", error) || fs::exists(save / "sce_sys/param.sfo", error);
}

Texts ReadTexts(const fs::path &save) {
    Texts texts{};
    const std::vector<uint8_t> data = ReadAll(save / "sce_sys/param.bin");
    if (data.size() == sizeof(texts)) {
        memcpy(&texts, data.data(), sizeof(texts));
        return texts;
    }
    const std::vector<uint8_t> sfo = ReadAll(save / "sce_sys/param.sfo"); // from a console
    const content::Parameters p = content::Parameters::Read(sfo.data(), sfo.size());
    snprintf(texts.title, sizeof(texts.title), "%s", p.Text("MAINTITLE").c_str());
    snprintf(texts.subtitle, sizeof(texts.subtitle), "%s", p.Text("SUBTITLE").c_str());
    snprintf(texts.detail, sizeof(texts.detail), "%s", p.Text("DETAIL").c_str());
    if (p.numbers.contains("SAVEDATA_LIST_PARAM")) texts.number = p.numbers.at("SAVEDATA_LIST_PARAM");
    return texts;
}

bool WriteTexts(const fs::path &save, const Texts &texts) { return WriteAll(save / "sce_sys/param.bin", &texts, sizeof(texts)); }

uint64_t BlocksUsed(const fs::path &save) {
    std::error_code error;
    uint64_t bytes = 0;
    for (const auto &file : fs::recursive_directory_iterator(save, error)) {
        if (file.is_regular_file(error)) bytes += file.file_size(error);
    }
    return (bytes + kBlock - 1) / kBlock;
}

const Mounted *Find(const char *place, int *number = nullptr) {
    for (const auto &[n, mounted] : mounts) {
        if (strncmp(place, PlaceOf(n).c_str(), 16) != 0) continue;
        if (number) *number = n;
        return &mounted;
    }
    return nullptr;
}

struct MountResult {
    char place[16];
    uint64_t needed;
    uint32_t unused, status;
    uint8_t reserved[28];
    int32_t padding;
};
static_assert(sizeof(MountResult) == 64);

enum Mode : uint32_t { kRead = 1, kWrite = 2, kCreate = 4, kCopyIcon = 0x10, kCreateIfNone = 0x20 };

int32_t Mount(const std::string &name, uint64_t blocks, uint32_t mode, MountResult *result) {
    if (name.empty() || !result) return kParameter;
    std::lock_guard hold(lock);
    if (!started) return kNotStarted;
    for (const auto &[number, mounted] : mounts) {
        if (mounted.name == name) return kBusy;
    }
    int number = 0;
    while (mounts.contains(number)) number++;
    if (number >= 16) return kFull;

    const fs::path save = FolderOf(name);
    const bool there = Exists(save), writable = !(mode & kRead);
    std::error_code error;
    memset(result, 0, sizeof(*result));
    if (there && (mode & kCreate)) return kExists;
    if (!there) {
        if (!(mode & (kCreate | kCreateIfNone))) return kNotFound;
        fs::create_directories(save / "sce_sys", error);
        Texts texts{};
        texts.changed = int64_t(host::WallTime() / 1000000000);
        if (!WriteTexts(save, texts)) return kInternal;
        result->status = 1; // made
    } else if (writable) {
        const fs::path copy = FolderOf(kBefore + name), fresh = FolderOf(kBefore + name + ".new");
        fs::remove_all(fresh, error);
        fs::remove_all(copy, error);
        fs::copy(save, fresh, fs::copy_options::recursive, error);
        if (!error) fs::rename(fresh, copy, error);
        if (error) HeatLog("saves", "\"%s\" cannot be copied before writing: %s", name.c_str(), error.message().c_str());
    }
    mounts[number] = {name, writable, blocks ? blocks : kMostBlocks};
    const std::u8string folder = save.u8string();
    kernel::Files::Get().Mount(PlaceOf(number), kernel::FolderVolume(reinterpret_cast<const char *>(folder.c_str()), writable));
    snprintf(result->place, sizeof(result->place), "%s", PlaceOf(number).c_str());
    HeatLogDebug("saves", "\"%s\" opens%s%s", name.c_str(), writable ? " for writing" : "", there ? "" : ", new");
    return 0;
}

int32_t Unmount(const char *place) {
    if (!place) return kParameter;
    std::lock_guard hold(lock);
    int number;
    const Mounted *const mounted = Find(place, &number);
    if (!mounted) return kNotMounted;
    kernel::Files::Get().Unmount(PlaceOf(number));
    if (mounted->writable) {
        std::error_code error;
        fs::remove_all(FolderOf(kBefore + mounted->name), error);
        HeatLogDebug("saves", "\"%s\" is written", mounted->name.c_str());
    }
    mounts.erase(number);
    return 0;
}

// % stands for any text, _ for any letter.
bool Matches(const char *pattern, const char *name) {
    if (!*pattern) return !*name;
    if (*pattern == '%') return Matches(pattern + 1, name) || (*name && Matches(pattern, name + 1));
    return *name && (*pattern == '_' || *pattern == *name) && Matches(pattern + 1, name + 1);
}

} // namespace

void console::RepairSaves() {
    std::error_code error;
    fs::create_directories(Path(setup.saves), error);
    std::vector<fs::path> copies;
    for (const auto &entry : fs::directory_iterator(Path(setup.saves), error)) copies.push_back(entry.path());
    for (const fs::path &copy : copies) {
        const std::u8string text = copy.filename().u8string();
        const std::string name(reinterpret_cast<const char *>(text.c_str()));
        if (!name.starts_with(kBefore)) continue;
        if (name.ends_with(".new")) { // was not complete yet, so the save had not been touched
            fs::remove_all(copy, error);
            continue;
        }
        const std::string save = name.substr(strlen(kBefore));
        fs::remove_all(FolderOf(save), error);
        fs::rename(copy, FolderOf(save), error);
        HeatLog("saves", "\"%s\" was being written when the app ended: %s", save.c_str(), error ? "it could not be put back" : "put back as it was before");
    }
}

// --- Library ------------------------------------------------------------------------------------

PS4(int32_t, sceSaveDataInitialize3) {
    started = true;
    return 0;
}
PS4(int32_t, sceSaveDataTerminate) {
    started = false;
    return 0;
}

struct MountRequest {
    int32_t user, padding;
    uint64_t name, blocks;
    uint32_t mode;
};
PS4(int32_t, sceSaveDataMount2, const MountRequest *request, MountResult *result) {
    if (!request) return kParameter;
    return Mount(NameAt(request->name), request->blocks, request->mode, result);
}
struct TransferRequest {
    int32_t user, padding;
    uint64_t title, name;
};
PS4(int32_t, sceSaveDataTransferringMount, const TransferRequest *request, MountResult *result) {
    if (!request) return kParameter;
    return Mount(NameAt(request->name), 0, kRead, result);
}
PS4(int32_t, sceSaveDataUmount, const char *place) { return Unmount(place); }
PS4(int32_t, sceSaveDataUmountWithBackup, const char *place) { return Unmount(place); }

PS4(int32_t, sceSaveDataGetMountInfo, const char *place, uint64_t *info) {
    if (!place || !info) return kParameter;
    std::lock_guard hold(lock);
    const Mounted *const mounted = Find(place);
    if (!mounted) return kNotMounted;
    memset(info, 0, 48);
    info[0] = mounted->blocks;
    info[1] = mounted->blocks - std::min(mounted->blocks, BlocksUsed(FolderOf(mounted->name)));
    return 0;
}

PS4(int32_t, sceSaveDataSetParam, const char *place, uint32_t what, const char *value, uint64_t bytes) {
    if (!place || !value) return kParameter;
    std::lock_guard hold(lock);
    const Mounted *const mounted = Find(place);
    if (!mounted) return kNotMounted;
    Texts texts = ReadTexts(FolderOf(mounted->name));
    const auto text = [&](char *to, size_t most) {
        memset(to, 0, most);
        memcpy(to, value, strnlen(value, std::min<size_t>(bytes, most - 1)));
    };
    switch (what) {
    case 0:
        memcpy(&texts, value, std::min<size_t>(bytes, sizeof(texts)));
        texts.title[127] = texts.subtitle[127] = texts.detail[1023] = 0;
        break;
    case 1: text(texts.title, sizeof(texts.title)); break;
    case 2: text(texts.subtitle, sizeof(texts.subtitle)); break;
    case 3: text(texts.detail, sizeof(texts.detail)); break;
    case 4: memcpy(&texts.number, value, std::min<size_t>(bytes, 4)); break;
    default: return kParameter;
    }
    texts.changed = int64_t(host::WallTime() / 1000000000);
    return WriteTexts(FolderOf(mounted->name), texts) ? 0 : kInternal;
}

struct Icon {
    uint64_t data, bytes, used;
};
PS4(int32_t, sceSaveDataSaveIcon, const char *place, const Icon *icon) {
    if (!place || !icon || !icon->data) return kParameter;
    std::lock_guard hold(lock);
    const Mounted *const mounted = Find(place);
    if (!mounted) return kNotMounted;
    const uint64_t bytes = icon->used ? std::min(icon->used, icon->bytes) : icon->bytes;
    return WriteAll(FolderOf(mounted->name) / "sce_sys/icon0.png", guest::At(icon->data), bytes) ? 0 : kInternal;
}
PS4(int32_t, sceSaveDataLoadIcon, const char *place, Icon *icon) {
    if (!place || !icon || !icon->data) return kParameter;
    std::lock_guard hold(lock);
    const Mounted *const mounted = Find(place);
    if (!mounted) return kNotMounted;
    const std::vector<uint8_t> data = ReadAll(FolderOf(mounted->name) / "sce_sys/icon0.png");
    if (data.empty()) return kNotFound;
    memcpy(guest::At(icon->data), data.data(), std::min<size_t>(icon->bytes, data.size()));
    icon->used = data.size();
    return 0;
}

struct DeleteRequest {
    int32_t user, padding;
    uint64_t title, name;
};
PS4(int32_t, sceSaveDataDelete, const DeleteRequest *request) {
    const std::string name = request ? NameAt(request->name) : "";
    if (name.empty()) return kParameter;
    std::lock_guard hold(lock);
    for (const auto &[number, mounted] : mounts) {
        if (mounted.name == name) return kBusy;
    }
    if (!Exists(FolderOf(name))) return kNotFound;
    std::error_code error;
    fs::remove_all(FolderOf(name), error);
    HeatLog("saves", "the game deletes \"%s\"", name.c_str());
    return error ? kInternal : 0;
}

struct Search {
    int32_t user, padding;
    uint64_t title, pattern;
    uint32_t key, order;
};
struct SearchResult {
    uint32_t hits, padding;
    uint64_t names;
    uint32_t most, set;
    uint64_t texts, infos;
};
PS4(int32_t, sceSaveDataDirNameSearch, const Search *search, SearchResult *result) {
    if (!search || !result) return kParameter;
    std::lock_guard hold(lock);
    if (!started) return kNotStarted;
    struct Save {
        std::string name;
        Texts texts;
        uint64_t used;
    };
    std::vector<Save> saves;
    std::string pattern = search->pattern ? NameAt(search->pattern) : "%";
    if (pattern.empty()) pattern = "%";
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(Path(setup.saves), error)) {
        const std::u8string text = entry.path().filename().u8string();
        const std::string name(reinterpret_cast<const char *>(text.c_str()));
        if (name.starts_with("sce_") || name.size() > 31 || !Matches(pattern.c_str(), name.c_str()) || !Exists(entry.path())) continue;
        saves.push_back({name, ReadTexts(entry.path()), BlocksUsed(entry.path())});
    }
    std::sort(saves.begin(), saves.end(), [&](const Save &a, const Save &b) {
        const Save &first = search->order ? b : a, &second = search->order ? a : b; // 1: the last one first
        switch (search->key) {
        case 1: return first.texts.number < second.texts.number;
        case 2: case 5: return first.used < second.used;
        case 3: return first.texts.changed < second.texts.changed;
        default: return first.name < second.name;
        }
    });
    result->hits = uint32_t(saves.size());
    result->set = result->names ? std::min(result->hits, result->most) : 0;
    for (uint32_t i = 0; i < result->set; i++) {
        char *const name = guest::At<char>(result->names + 32 * i);
        memset(name, 0, 32);
        memcpy(name, saves[i].name.c_str(), saves[i].name.size());
        if (result->texts) guest::At<Texts>(result->texts)[i] = saves[i].texts;
        if (result->infos) {
            uint64_t *const info = guest::At<uint64_t>(result->infos + 48 * i);
            memset(info, 0, 48);
            info[0] = kMostBlocks;
            info[1] = kMostBlocks - std::min(kMostBlocks, saves[i].used);
        }
    }
    HeatLogDebug("saves", "%zu saves like \"%s\"", saves.size(), pattern.c_str());
    return 0;
}

PS4(int32_t, sceSaveDataGetEventResult) { return kNotFound; }     // nothing happened
PS4(int32_t, sceSaveDataCheckBackupData) { return kNotFound; }    // a broken save is put back by us
PS4(int32_t, sceSaveDataRestoreBackupData) { return kNotFound; }

// --- The save without a folder: a piece of memory -----------------------------------------------

namespace {

fs::path MemoryFolder(uint32_t slot) { return FolderOf(slot ? std::string(kMemory) + "_" + std::to_string(slot) : kMemory); }
std::map<uint32_t, std::vector<uint8_t>> memories;

struct MemoryData {
    uint64_t data, bytes;
    int64_t offset;
    uint8_t reserved[40];
};
struct MemoryAccess {
    int32_t user, padding;
    uint64_t data, texts, icon;
    uint32_t a, b; // reading: the slot. Writing: how many pieces, then the slot
};
struct MemorySetup {
    uint32_t options;
    int32_t user;
    uint64_t bytes, icon_bytes, texts, icon;
    uint32_t slot;
};

} // namespace

PS4(int32_t, sceSaveDataSetupSaveDataMemory2, const MemorySetup *wanted, uint64_t *result) {
    if (!wanted) return kParameter;
    std::lock_guard hold(lock);
    if (!started) return kNotStarted;
    const fs::path folder = MemoryFolder(wanted->slot);
    std::vector<uint8_t> data = ReadAll(folder / "memory.dat");
    if (result) {
        memset(result, 0, 24);
        *result = data.size();
    }
    if (data.empty() && wanted->texts) WriteTexts(folder, *guest::At<Texts>(wanted->texts));
    data.resize(std::max<size_t>(data.size(), wanted->bytes));
    memories[wanted->slot] = std::move(data);
    return 0;
}
PS4(int32_t, sceSaveDataGetSaveDataMemory2, const MemoryAccess *access) {
    if (!access) return kParameter;
    std::lock_guard hold(lock);
    const auto found = memories.find(access->a);
    if (found == memories.end()) return kNoMemorySave;
    if (const MemoryData *piece = guest::At<MemoryData>(access->data)) {
        if (piece->offset < 0 || uint64_t(piece->offset) + piece->bytes > found->second.size()) return kParameter;
        memcpy(guest::At(piece->data), found->second.data() + piece->offset, piece->bytes);
    }
    if (access->texts) *guest::At<Texts>(access->texts) = ReadTexts(MemoryFolder(access->a));
    return 0;
}
PS4(int32_t, sceSaveDataSetSaveDataMemory2, const MemoryAccess *access) {
    if (!access) return kParameter;
    std::lock_guard hold(lock);
    const auto found = memories.find(access->b);
    if (found == memories.end()) return kNoMemorySave;
    std::vector<uint8_t> &data = found->second;
    if (const MemoryData *pieces = guest::At<MemoryData>(access->data)) {
        for (uint32_t i = 0; i < std::max(access->a, 1u); i++) {
            if (!pieces[i].data) continue;
            if (pieces[i].offset < 0 || uint64_t(pieces[i].offset) + pieces[i].bytes > data.size()) return kParameter;
            memcpy(data.data() + pieces[i].offset, guest::At(pieces[i].data), pieces[i].bytes);
        }
        const uint64_t start = host::Now();
        const bool written = WriteAll(MemoryFolder(access->b) / "memory.dat", data.data(), data.size());
        const double took = double(host::Now() - start) / 1e6;
        if (!written) return HeatLog("saves", "save %u can't be written, after %.0f ms", access->b, took), kInternal;
        HeatLogDebug("saves", "save %u is written, in %.0f ms", access->b, took);
    }
    if (access->texts) WriteTexts(MemoryFolder(access->b), *guest::At<Texts>(access->texts));
    return 0;
}

// --- Dialog -------------------------------------------------------------------------------------

namespace {

Dialog shown;
const core::Reset reset([] {
    started = false;
    mounts.clear(), memories.clear();
    shown = {};
});
struct DialogParameters {
    uint8_t base[48];
    int32_t bytes;
    uint32_t mode, type, padding;
    uint64_t animation, items, user, system, error, progress, caller, options;
};
struct Items {
    int32_t user, padding;
    uint64_t title, names;
    uint32_t count, padding2;
    uint64_t fresh;
};

const char *Text(uint64_t address) { return address ? guest::At<char>(address) : ""; }

std::string SystemText(uint32_t message, uint32_t type) {
    const auto by = [type](const char *save, const char *load, const char *remove) { return type == 2 ? load : type == 3 ? remove : save; };
    switch (message) {
    case 1: return "There is no saved data.";
    case 2: return by("Do you want to save?", "Do you want to load this saved data?", "Do you want to delete this saved data?");
    case 3: return "Do you want to overwrite the existing saved data?";
    case 4: case 8: return "There is not enough space to save the data.";
    case 5: return by("Saving...", "Loading...", "Deleting...");
    case 6: return "The saved data is corrupted.";
    case 7: return by("Saved successfully.", "Loading complete.", "Deletion complete.");
    case 10: return "The saved data is corrupted and will be deleted.";
    case 11: return "The saved data is corrupted. It will be deleted and new saved data will be created.";
    case 13: return "The saved data is corrupted and will be restored.";
    default: return "Cannot create more saved data.";
    }
}

} // namespace

PS4(int32_t, sceSaveDataDialogInitialize) { return shown.Initialize(); }
PS4(int32_t, sceSaveDataDialogTerminate) { return shown.Terminate(); }
PS4(int32_t, sceSaveDataDialogGetStatus) { return shown.Status(); }
PS4(int32_t, sceSaveDataDialogUpdateStatus) { return shown.Status(); }

// Heat never asks for the result, so what was chosen is not kept.
PS4(int32_t, sceSaveDataDialogOpen, const DialogParameters *p) {
    if (!p) return dialog::kNull;
    Question question;
    question.can_cancel = !p->options || *guest::At<uint32_t>(p->options) == 0;
    const Items *const items = guest::At<Items>(p->items);
    if (items && items->fresh && p->type == 1) {
        question.buttons.push_back(Text(*guest::At<uint64_t>(items->fresh)));
        if (question.buttons.back().empty()) question.buttons.back() = "New Saved Data";
    }
    for (uint32_t i = 0; items && items->names && i < items->count; i++) {
        const std::string name = NameAt(items->names + 32 * i);
        if (name.empty() || !Exists(FolderOf(name))) continue;
        const Texts texts = ReadTexts(FolderOf(name));
        question.buttons.push_back(texts.subtitle[0] ? texts.subtitle : texts.title[0] ? texts.title : name);
    }
    switch (p->mode) {
    case 1:
        question.text = p->type == 1 ? "Save" : p->type == 2 ? "Load" : "Delete";
        break;
    case 2: {
        const uint32_t buttons = p->user ? *guest::At<uint32_t>(p->user) : 0;
        question.text = p->user ? Text(*guest::At<uint64_t>(p->user + 8)) : "";
        question.buttons.clear();
        if (buttons == 0) question.buttons = {"OK"};
        if (buttons == 1) question.buttons = {"Yes", "No"};
        if (buttons == 3) question.buttons = {"OK", "Cancel"};
        break;
    }
    case 3: {
        const uint32_t message = p->system ? *guest::At<uint32_t>(p->system) : 0;
        question.text = SystemText(message, p->type);
        question.buttons.clear();
        if (message == 2 || message == 3) question.buttons = {"Yes", "No"};
        else if (message != 5) question.buttons = {"OK"};
        break;
    }
    case 4: {
        char text[64];
        snprintf(text, sizeof(text), "An error has occurred. (0x%08X)", p->error ? *guest::At<uint32_t>(p->error) : 0);
        question.text = text;
        question.buttons = {"OK"};
        break;
    }
    case 5:
        question.text = p->progress ? Text(*guest::At<uint64_t>(p->progress + 8)) : "";
        question.buttons.clear();
        question.progress = 0;
        break;
    default: return dialog::kParameter;
    }
    if (p->mode == 1 && question.buttons.empty()) return shown.Finish(-1); // nothing to choose from
    return shown.Open(question);
}
