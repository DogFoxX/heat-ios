#include "game.h"

#include "../core/call.h"
#include "../core/hook.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../kernel/game.h"
#include "../kernel/memory.h"
#include "../kernel/modules.h"
#include "controls.h"
#include "scenery.h"
#include "settings.h"
#include "texture_room.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstring>

namespace game {
namespace {

std::atomic<double> wanted_scale{100};

uint64_t Image(uint64_t address) { return kernel::Modules::Get().At(address); }

// --- The clock -----------------------------------------------------------------------------------
// The PS4 game asks for "LockedSimulation": every picture is 1/30 s of the game, however long it took.
// A PS4 is always in time; where the phone is not, the whole game gets slower. The engine's "Default"
// clock is the same as long as pictures are in time, and gives a late one the time that really went by,
// up to two pictures' worth. So the engine is asked for that one (01.07).

constexpr uint64_t kTables[] = {0x4c00010, 0x4c00598}; // of the game's two classes that run it
constexpr uint64_t kMakeClock = 0x5b30, kMakeClockSlot = 0x80, kLocked = 0x3d5c884, kDefault = 0x3e3362a;

uint64_t MakeClock(uint64_t game, uint64_t *wanted) {
    if (wanted[0] == Image(kLocked)) wanted[0] = Image(kDefault);
    HeatLogDebug("game", "clock \"%s\"", guest::At<const char>(wanted[0]));
    return guest::Call(Image(kMakeClock), {game, guest::Address(wanted)});
}

void InstallClock() {
    if (strcmp(guest::At<const char>(Image(kLocked)), "LockedSimulation") || strcmp(guest::At<const char>(Image(kDefault)), "Default"))
        return HeatLog("game", "its clock is not where it should be, and stays as it is");
    const uint64_t ours = MakeCallable([](GuestContext *ctx) { guest::detail::Invoke(ctx, MakeClock); });
    for (const uint64_t table : kTables) {
        uint64_t &method = *guest::At<uint64_t>(Image(table + kMakeClockSlot));
        if (method == Image(kMakeClock) && ours) method = ours;
        else HeatLog("game", "%#llx does not make the clock", (unsigned long long)table);
    }
}

// --- Render scale --------------------------------------------------------------------------------
// The game draws its world at Render.ResolutionScale of the picture's size and enlarges it before the
// menus are drawn over it. By itself it changes the size all the time (DynamicResolutionScaleEnable, down
// to ResolutionScaleMin), so that the graphics chip takes 32 ms. That is off here: the size is what the
// settings say. Each change makes new targets of everything, which cost up to 20 ms and lose what the
// next picture needs of the last (0.3.1-1: flashing boxes, white pictures).

void ApplyScale() {
    static Setting scale, least, changes;
    static double applied;
    static const core::Reset reset([] { scale = {}, applied = 0; });
    const double wanted = wanted_scale;
    if (wanted == applied) return;
    if (!scale) {
        const Settings render = Settings::Get("GameRenderSettings");
        scale = render.Find("ResolutionScale"), least = render.Find("ResolutionScaleMin"), changes = render.Find("DynamicResolutionScaleEnable");
        if (scale.kind != Setting::kFloat || least.kind != Setting::kFloat || changes.kind != Setting::kBool) return scale = {}, void(); // not there yet
    }
    applied = wanted;
    const auto value = float(wanted / 100);
    *guest::At<uint8_t>(changes.address) = 0;
    *guest::At<float>(least.address) = value;
    *guest::At<float>(scale.address) = value;
    HeatLog("game", "draws at %g %%", wanted);
}

// --- Anti-aliasing -------------------------------------------------------------------------------
// WorldRender.PostProcessAntialiasingMode, which the game looks at for each frame.

std::atomic<const char *> wanted_smoothing{nullptr}; // null: leave it

void ApplyAntiAliasing() {
    static Setting mode;
    static const char *applied;
    static const core::Reset reset([] { mode = {}, applied = nullptr; });
    const char *const wanted = wanted_smoothing;
    if (wanted == applied) return;
    if (!mode) mode = Settings::Get("WorldRenderSettings").Find("PostProcessAntialiasingMode");
    if (!mode) return; // not there yet
    applied = wanted;
    const std::string before = mode.Text();
    if (before == wanted) return;
    HeatLog("game", mode.Choose(wanted) ? "anti-aliasing: %s instead of %s" : "no anti-aliasing \"%s\", stays %s", wanted, before.c_str());
}

// --- Reflections ---------------------------------------------------------------------------------
// What cars and wet roads reflect is a probe that moves along with the car: in each frame the game draws all six
// sides around it (250 to 600 of 1200 to 2500 draws) at LocalIBLResolution, and blurs them for rough surfaces. Flat
// mirrors, such as a car's own, are drawn at LocalPlanarReflectionViewScale of the world's size. Both change at once.

constexpr int kProbe = 256; // the game's own
std::atomic<int> wanted_probe{kProbe};

void ApplyReflections() {
    static Setting probe, mirrors;
    static float mirrors_before;
    static int applied = kProbe;
    static const core::Reset reset([] { probe = mirrors = {}, applied = kProbe; });
    const int wanted = wanted_probe;
    if (wanted == applied) return;
    if (!probe) {
        const Settings world = Settings::Get("WorldRenderSettings");
        probe = world.Find("LocalIBLResolution"), mirrors = world.Find("LocalPlanarReflectionViewScale");
        if (probe.kind != Setting::kInt || mirrors.kind != Setting::kFloat) return probe = {}, void(); // not there yet
        mirrors_before = *guest::At<float>(mirrors.address);
    }
    applied = wanted;
    *guest::At<int32_t>(probe.address) = wanted;
    // Half the size at a quarter of the probe's: small ones are hardly readable below that.
    *guest::At<float>(mirrors.address) = mirrors_before * (wanted >= kProbe ? 1.f : wanted >= kProbe / 2 ? 0.75f : 0.5f);
    HeatLog("game", "reflections: %dx%d for each side", wanted, wanted);
}

// --- Geometry ------------------------------------------------------------------------------------
// Every object comes in several degrees of detail, and the game takes one by how large it is on the screen, times
// GlobalLodScale. Changes at once, also in shadows.

std::atomic<double> wanted_detail{1};

void ApplyGeometry() {
    static Setting detail;
    static double applied = 1;
    static const core::Reset reset([] { detail = {}, applied = 1; });
    const double wanted = wanted_detail;
    if (wanted == applied) return;
    if (!detail) detail = Settings::Get("MeshSettings").Find("GlobalLodScale");
    if (detail.kind != Setting::kFloat) return detail = {}, void(); // not there yet
    applied = wanted;
    *guest::At<float>(detail.address) = float(wanted);
    HeatLog("game", "geometry: %.0f %% of the detail", wanted * 100);
}

// --- Terrain -------------------------------------------------------------------------------------
// The ground is a grid of pieces, each of so many triangles along a side that the graphics chip then divides as finely
// as their size on the screen asks for. Two programs run for each of these triangles before the chip draws anything:
// at the start line of a race 21,200 in a frame, 10,100 with four along a side. They are divided that much finer
// then, up to the chip's limit. LodScale is how near the finer pieces of the grid begin. Both change at once.

// A piece next to a larger one leaves out every other corner of that side. So the number along a side has to
// be even: with 3 (0.2.0-1) such pieces had holes, rows of them beside the road.

constexpr int kFaces = 6; // the game's own
std::atomic<int> wanted_faces{kFaces};
std::atomic<double> wanted_terrain{1};

void ApplyTerrain() {
    static Setting faces, detail;
    static int applied_faces = kFaces;
    static double applied = 1;
    static const core::Reset reset([] { faces = detail = {}, applied_faces = kFaces, applied = 1; });
    const int wanted = std::max(2, wanted_faces & ~1);
    const double wanted_lod = wanted_terrain;
    if (wanted == applied_faces && wanted_lod == applied) return;
    if (!faces) {
        const Settings terrain = Settings::Get("VisualTerrainSettings");
        faces = terrain.Find("TessellationPatchFacesPerSide"), detail = terrain.Find("LodScale");
        if (faces.kind != Setting::kInt || detail.kind != Setting::kFloat) return faces = {}, void(); // not there yet
    }
    applied_faces = wanted, applied = wanted_lod;
    *guest::At<int32_t>(faces.address) = wanted;
    *guest::At<float>(detail.address) = float(wanted_lod);
    HeatLog("game", "terrain: %d triangles along a side, %.0f %% of the distance", wanted, wanted_lod * 100);
}

// --- Plants --------------------------------------------------------------------------------------
// Grass and bushes: the game has its lowest quality chosen already; how far away they are drawn is a scale, 1 by itself.
// Changes at once.

std::atomic<double> wanted_plants{1};

void ApplyPlants() {
    static Setting far;
    static double applied = 1;
    static const core::Reset reset([] { far = {}, applied = 1; });
    const double wanted = wanted_plants;
    if (wanted == applied) return;
    if (!far) far = Settings::Get("VisualTerrainSettings").Find("MeshScatteringDistanceScaleFactor");
    if (far.kind != Setting::kFloat) return far = {}, void(); // not there yet
    applied = wanted;
    *guest::At<float>(far.address) = float(wanted);
    HeatLog("game", "plants: to %.0f %% of the distance", wanted * 100);
}

// --- Draw distance -------------------------------------------------------------------------------
// The game leaves out an object that is smaller on the screen than the object asks for: its radius divided by its distance
// and by the tangent of half the view's angle. They ask for 0.001 to 0.02; twice that is half the distance, for each object.
// (CullScreenAreaScale sounds like it, but changes next to nothing.) The objects are in lists of blocks, which only one
// method of the lists' class changes, with the lock held. Ours runs it and then looks through the sizes.

constexpr uint64_t kUpdateObjects = 0x32a03d0, kUpdateObjectsPlace = 0x4c6b0a0;
constexpr uint64_t kLists = 0x80080, kListCount = 0x80088; // in the object
constexpr uint32_t kGroups = 9, kBlocks = 2048, kObjects = 64;
struct ObjectGroup {
    uint64_t blocks[kBlocks];
    uint32_t count;
    uint8_t objects[kBlocks]; // in each block
    uint8_t after[0x4808 - 0x4000 - 4 - kBlocks];
};
static_assert(sizeof(ObjectGroup) == 0x4808);
struct ObjectList {
    uint8_t before[0x130];
    ObjectGroup groups[kGroups];
};
constexpr uint64_t kListSize = 0x28980, kGroupCount = 0x28978;
constexpr uint64_t kSizes = 0x400, kWho = 0x540; // in a block, for each object: a float; 16 bytes that begin with its address

// Only scenery is left out sooner (scenery.h). What an object is, the name of its model says, such as
// "vehicles/player/car_...". The model is that of its first part.
constexpr uint64_t kModelTable = 0x4c6a9b8;                         // of "ModelRenderObject", which nearly all of them are
constexpr uint64_t kParts = 0xa0, kPartModel = 0, kModelName = 0x18; // in an object, a part, a model

bool Readable(uint64_t address, uint64_t bytes) {
    kernel::Memory::Found found;
    return address && !(address & 7) && kernel::Memory::Get().Find(address, false, &found) &&
           found.area.kind != kernel::Memory::Area::kReserved && address + bytes <= found.address + found.area.bytes;
}

// "": it has none, or not yet.
std::string_view ModelName(uint64_t object) {
    constexpr uint64_t kLongest = 160;
    if (!Readable(object, kParts + 8) || *guest::At<uint64_t>(object) != Image(kModelTable)) return "";
    const uint64_t parts = *guest::At<uint64_t>(object + kParts);
    const uint64_t part = Readable(parts, 8) ? *guest::At<uint64_t>(parts) : 0;
    const uint64_t model = Readable(part, kPartModel + 8) ? *guest::At<uint64_t>(part + kPartModel) : 0;
    const uint64_t name = Readable(model, kModelName + 8) ? *guest::At<uint64_t>(model + kModelName) : 0;
    if (!Readable(name & ~7ull, kLongest + 8)) return "";
    const char *text = guest::At<const char>(name);
    return {text, strnlen(text, kLongest)};
}

// A size that we have seen has these last bits, so that it is found again: a ten thousandth of it, which no one sees.
constexpr uint32_t kLastBits = 0x3ff, kOurs = 0x2a5, kKept = 0x15a; // changed; not scenery

std::atomic<double> wanted_distance{1};

// New objects come and go all the time. An eighth of the blocks each time is enough: it takes a few microseconds, and an
// object is drawn for 8 frames at most before it is left out.
void ScaleSizes(uint64_t object) {
    constexpr uint32_t kParts = 8;
    static float applied = 1;
    static uint32_t part;
    static const core::Reset reset([] { applied = 1; });
    const float wanted = float(1 / wanted_distance), before = applied;
    if (wanted == 1 && before == 1) return;
    const bool all = wanted != before;
    applied = wanted;
    part = (part + 1) % kParts;
    const uint64_t start = all ? host::Now() : 0;
    int changed = 0, others = 0;
    const uint64_t lists = *guest::At<uint64_t>(object + kLists);
    const uint32_t count = *guest::At<uint32_t>(object + kListCount);
    for (uint32_t i = 0; lists && i < count; i++) {
        const uint64_t list = lists + i * kListSize;
        const uint32_t groups = std::min(*guest::At<uint32_t>(list + kGroupCount), kGroups);
        for (uint32_t g = 0; g < groups; g++) {
            const ObjectGroup &group = guest::At<ObjectList>(list)->groups[g];
            for (uint32_t b = all ? 0 : part; b < std::min(group.count, kBlocks); b += all ? 1 : kParts) {
                uint32_t *sizes = guest::At<uint32_t>(group.blocks[b] + kSizes);
                const uint64_t *who = guest::At<uint64_t>(group.blocks[b] + kWho);
                const float *places = guest::At<float>(group.blocks[b]); // of each object: where it is, its radius
                for (uint32_t o = 0; o < std::min<uint32_t>(group.objects[b], kObjects); o++) {
                    const uint32_t mark = sizes[o] & kLastBits;
                    if (mark == kKept) others++;
                    if (mark == kKept || (mark == kOurs && !all)) continue;
                    float size = std::bit_cast<float>(mark == kOurs ? sizes[o] & ~kLastBits : sizes[o]);
                    if (!(size > 0 && size < 1)) continue;
                    if (mark == kOurs) size /= before;
                    else {
                        const std::string_view model = ModelName(who[2 * o]);
                        if (model.empty()) continue; // perhaps later
                        if (!IsScenery(model, places[4 * o + 3])) {
                            sizes[o] = (sizes[o] & ~kLastBits) | kKept;
                            others++;
                            continue;
                        }
                    }
                    sizes[o] = wanted == 1 ? std::bit_cast<uint32_t>(size) : (std::bit_cast<uint32_t>(size * wanted) & ~kLastBits) | kOurs;
                    changed++;
                }
            }
        }
    }
    if (all) HeatLog("game", "scenery: to %.0f %% of the distance, %d objects; %d others stay (%.1f ms)", 100 / wanted, changed, others, double(host::Now() - start) / 1e6);
}

void UpdateObjects(GuestContext *ctx) {
    const uint64_t object = ctx->rdi;
    ctx->rax = guest::Call(Image(kUpdateObjects), {object});
    ScaleSizes(object);
    ctx->rsp += 8;
}

void InstallObjects() {
    uint64_t &place = *guest::At<uint64_t>(Image(kUpdateObjectsPlace));
    const uint64_t ours = MakeCallable(UpdateObjects);
    if (place == Image(kUpdateObjects) && ours) place = ours;
    else HeatLog("game", "the lists of objects are not there");
}

// --- Shadow maps ---------------------------------------------------------------------------------
// There are two kinds. At night, lamps and headlights share one picture of 3x3 places, LocalLightShadowAtlasSlotResolution
// plus 8 pixels for each side of one (3096x3096), and each light takes one of four sizes in it. That changes at once.
// By day the sun has pictures that the game keeps and renews one after another ("distant shadow cache", 3072x3072). Each
// belongs to a volume in the world's data, which may bring its own size; otherwise it is DistantShadowCacheResolution as it was
// when the volumes' keeper was made. The game takes the size when it makes the picture, in two methods of the volumes'
// class. Ours go first. So that one is seen when the world is loaded the next time.

constexpr uint64_t kVolumeMethods[] = {0x8da910, 0x8db180};
constexpr uint64_t kVolumeTables[][2] = {{0x4c6b278, 0x4c6b3f0}, {0x4c6b2c0, 0x4c6b438}};
constexpr uint64_t kVolumePages = 0x88; // in the object: page n has 16 << n volumes
constexpr int kPages = 12;
struct Volume {
    uint8_t before[0x18];
    uint32_t tiles, size;
    uint8_t between[0x38];
    uint64_t picture; // 0xffff: none yet
    uint8_t after[0x20];
};
static_assert(sizeof(Volume) == 0x80 && offsetof(Volume, size) == 0x1c && offsetof(Volume, picture) == 0x58);

constexpr int kSunShadows = 3072; // the game's own
std::atomic<double> wanted_shadows{1};

// Only what looks like a volume without a picture is touched.
void ScaleShadows(uint64_t volumes) {
    static std::atomic<int> told;
    const double wanted = wanted_shadows;
    if (wanted >= 1) return;
    const uint32_t most = uint32_t(kSunShadows * wanted);
    for (int page = 0; page < kPages; page++) {
        const uint64_t at = *guest::At<uint64_t>(volumes + kVolumePages + 8 * page);
        for (uint32_t i = 0; at && i < 16u << page; i++) {
            Volume &volume = *guest::At<Volume>(at + i * sizeof(Volume));
            if (volume.picture != 0xffff || !volume.tiles || volume.tiles > 64 || volume.size <= most || volume.size > 8192 || volume.size % 8) continue;
            if (told++ < 20) HeatLog("game", "sun's shadow map: %u pixels instead of its own %u", most, volume.size);
            volume.size = most;
        }
    }
}

template <int method> void BeforeVolumes(GuestContext *ctx) {
    ScaleShadows(ctx->rdi);
    ctx->rax = guest::Call(Image(kVolumeMethods[method]), {ctx->rdi, ctx->rsi, ctx->rdx, ctx->rcx, ctx->r8, ctx->r9});
    ctx->rsp += 8;
}

void InstallShadows() {
    const uint64_t ours[] = {MakeCallable(BeforeVolumes<0>), MakeCallable(BeforeVolumes<1>)};
    for (int method = 0; method < 2; method++)
        for (const uint64_t table : kVolumeTables[method]) {
            uint64_t &place = *guest::At<uint64_t>(Image(table));
            if (place == Image(kVolumeMethods[method]) && ours[method]) place = ours[method];
            else HeatLog("game", "%#llx does not make shadow maps", (unsigned long long)table);
        }
}

void ApplyShadows() {
    struct Size {
        const char *name;
        int own; // the game's
        Setting setting;
    };
    static Size sizes[] = {{"LocalLightShadowAtlasSlotResolution", 1024, {}}, {"LocalLightShadowResolutionLow", 256, {}},
                           {"LocalLightShadowResolutionMedium", 512, {}}, {"LocalLightShadowResolutionHigh", 1024, {}},
                           {"LocalLightShadowResolutionUltra", 2048, {}}, {"DistantShadowCacheResolution", kSunShadows, {}}};
    static double applied = 1;
    static bool found;
    static const core::Reset reset([] { applied = 1, found = false; });
    const double wanted = wanted_shadows;
    if (wanted == applied) return;
    if (!found) {
        const Settings world = Settings::Get("WorldRenderSettings");
        for (Size &size : sizes)
            if ((size.setting = world.Find(size.name)).kind != Setting::kInt) return; // not there yet
        found = true;
    }
    applied = wanted;
    for (const Size &size : sizes) *guest::At<int32_t>(size.setting.address) = int32_t(size.own * wanted);
    HeatLog("game", "shadow maps: %.0f %% of the size", wanted * 100);
}

// --- Occlusion, effects, the finished picture, focus --------------------------------------------
// Plain values that the game looks at for each frame, and what each choice makes of them (docs/RUNTIME.md, "The game's
// own settings", has what each saves).

struct Value {
    const char *type, *field;
    float normal, medium, low; // normal: the game's own
};

void Write(const Setting &setting, float value) {
    if (setting.kind == Setting::kBool) *guest::At<uint8_t>(setting.address) = value != 0;
    if (setting.kind == Setting::kInt) *guest::At<int32_t>(setting.address) = int32_t(value);
    if (setting.kind == Setting::kFloat) *guest::At<float>(setting.address) = value;
}

template <size_t N> bool WriteAll(const Value (&values)[N], int choice) {
    Setting places[N];
    for (size_t i = 0; i < N; i++)
        if (!(places[i] = Settings::Get(values[i].type).Find(values[i].field))) return false; // not there yet
    for (size_t i = 0; i < N; i++) Write(places[i], choice == 0 ? values[i].normal : choice == 1 ? values[i].medium : values[i].low);
    return true;
}

constexpr const char *kPicture = "GlobalPostProcessSettings";
constexpr Value kOcclusion[] = {{kPicture, "DynamicAOEnable", 1, 1, 0}, {kPicture, "SsaoBlurEnable", 1, 0, 1}};
constexpr Value kPostProcess[] = {{kPicture, "ClarityFilterEnable", 1, 0, 0}, {kPicture, "ScreenSpaceRaytraceEnable", 1, 1, 0}};
// Nothing was found that only makes particles cheaper. What shows checkpoints are objects, so they stay without them.
constexpr Value kEffects[] = {{"WorldRenderSettings", "LensFlaresEnable", 1, 0, 0}, {"EmitterSystemSettings", "QuadEnableRendering", 1, 1, 0}};

// 0: as on the PS4, 1: medium, 2: low or off.
std::atomic<int> wanted_occlusion{0}, wanted_effects{0}, wanted_post{0}, wanted_focus{0};

void ApplyPicture() {
    static int occlusion, effects, post, focus; // as they are now
    static const core::Reset reset([] { occlusion = effects = post = focus = 0; });
    const auto apply = [](const char *name, const std::atomic<int> &wanted, int *now, const auto &values) {
        const int choice = wanted;
        if (choice == *now || !WriteAll(values, choice)) return;
        *now = choice;
        HeatLog("game", "%s: %s", name, choice == 0 ? "normal" : choice == 1 ? "medium" : "low or off");
    };
    apply("ambient occlusion", wanted_occlusion, &occlusion, kOcclusion);
    apply("effects", wanted_effects, &effects, kEffects);
    apply("post processing", wanted_post, &post, kPostProcess);
    if (const int choice = wanted_focus; choice != focus) {
        const Setting method = Settings::Get(kPicture).Find("DofMethod");
        if (!method) return; // not there yet
        focus = choice;
        const char *const name = choice == 0 ? "Circular" : choice == 1 ? "Gaussian" : "None";
        HeatLog("game", method.Choose(name) ? "depth of field: %s" : "no depth of field \"%s\"", name);
    }
}

// --- Lighting ------------------------------------------------------------------------------------
// Two programs of a frame look which lights reach each tile of 16x16 pixels, and the next ones light the tile with
// those: 1.9 ms of a frame on the phone for the first two. The game's programs know larger tiles too: a quarter as many
// of 32x32, and every light still counts. Global illumination is not among the costs: without its probes a frame is the
// same but for 11 draws of 1,325. Changes at once.

constexpr int kLightTile = 16; // the game's own
std::atomic<int> wanted_light_tile{kLightTile};

void ApplyLighting() {
    static Setting tile;
    static int applied = kLightTile;
    static const core::Reset reset([] { tile = {}, applied = kLightTile; });
    const int wanted = wanted_light_tile == 32 ? 32 : kLightTile;
    if (wanted == applied) return;
    if (!tile) tile = Settings::Get("WorldRenderSettings").Find("LightTileSize");
    if (tile.kind != Setting::kInt) return tile = {}, void(); // not there yet
    applied = wanted;
    *guest::At<int32_t>(tile.address) = wanted;
    HeatLog("game", "lights: by tiles of %d pixels", wanted);
}

// --- Motion blur ---------------------------------------------------------------------------------
// Five or six passes of a frame. Changes at once.

std::atomic<bool> wanted_blur{true};

void ApplyMotionBlur() {
    static Setting blur;
    static bool applied = true;
    static const core::Reset reset([] { blur = {}, applied = true; });
    const bool wanted = wanted_blur;
    if (wanted == applied) return;
    if (!blur) blur = Settings::Get("WorldRenderSettings").Find("MotionBlurEnable");
    if (blur.kind != Setting::kBool) return blur = {}, void(); // not there yet
    applied = wanted;
    *guest::At<uint8_t>(blur.address) = wanted;
    HeatLog("game", "motion blur: %s", wanted ? "on" : "off");
}

// --- Textures ------------------------------------------------------------------------------------
// The game loads as much detail as fits into a room, whose size it asks for when it makes it, after the first frame.
// It makes the PS4's (722 MiB), with pages that are taken as they are needed; a smaller one is a lower limit on it,
// which the game's own update of the textures applies. So it can grow again without moving anything: see texture_room.h
// for when it has to. Places of 01.07; the manager is there from the first frames on.

constexpr uint64_t kUpdater = 0x5f9a118, kTextures = 0x5f9a120; // point to what loads textures in order, and to what keeps them
constexpr uint64_t kForcing = 0x17888;                          // of the first: 1 while a load waits for its textures
constexpr uint64_t kAnswer = 0x98, kRooms = 0x212260;           // of the second: what it told the load; list, begin and end
constexpr uint32_t kMainRoom = 0x21f47179;
enum Answer : uint32_t { kNotAsked, kAsked, kNoRoom, kAllThere };

struct Room {
    uint32_t name, pad;
    uint64_t pool, size, wanted, spare, more[2];
    uint32_t missing, rest[3];
};
static_assert(offsetof(Room, missing) == 0x38 && sizeof(Room) == 0x48);

std::atomic<int> wanted_pool{100};
bool known_version = false;

Room *MainRoom(uint64_t textures) {
    const auto *list = guest::At<const uint64_t>(textures + kRooms);
    if (!list[0] || list[1] < list[0] || list[1] - list[0] > 16 * sizeof(Room)) return nullptr;
    for (uint64_t at = list[0]; at < list[1]; at += sizeof(Room))
        if (auto *room = guest::At<Room>(at); room->name == kMainRoom && room->pool) return room;
    return nullptr;
}

void ApplyTexturePool() {
    constexpr int32_t kMovedKiB = 512;
    static bool asked, limited;
    static uint64_t most;
    static int frames;
    static TextureRoom growth;
    static Setting moved;      // how many KiB of textures the game moves about in that room in a frame, to close gaps
    static int32_t most_moved; // the PS4's
    static const core::Reset reset([] { asked = limited = false, most = 0, frames = 0, growth = {}, moved = {}, most_moved = 0; });
    if (!known_version) return;
    const int percent = wanted_pool;
    if (!asked) {
        const Settings settings = Settings::Get("TextureStreamingSettings");
        if (!settings) return; // not there yet
        asked = true;
        const Setting spare = settings.Find("PoolHeadroomSize"); // kept free on top; the room itself stays the PS4's here
        if (spare.kind == Setting::kInt && percent != 100) *guest::At<int32_t>(spare.address) = int32_t(int64_t(*guest::At<int32_t>(spare.address)) * percent / 100);
        moved = settings.Find("DefragFrameTransferLimit");
        if (moved.kind == Setting::kInt) most_moved = *guest::At<int32_t>(moved.address);
    }
    const uint64_t updater = *guest::At<uint64_t>(Image(kUpdater)), textures = *guest::At<uint64_t>(Image(kTextures));
    Room *room = updater && textures ? MainRoom(textures) : nullptr;
    if (!room) return;
    if (!limited) {
        limited = true, most = room->size;
        if (percent == 100) return;
        room->wanted = most / 100 * uint64_t(percent) & ~0xfffffull;
        return HeatLog("game", "room for textures: %llu MiB, %d %% of the PS4's", (unsigned long long)room->wanted >> 20, percent);
    }
    const bool waits = *guest::At<uint32_t>(updater + kForcing) == 1;
    auto &answer = *guest::At<std::atomic<uint32_t>>(textures + kAnswer);
    // While the car drives the room is full, and the game moves textures about in it without an end: on the phone 300 to
    // 450 a frame, each of which has to become a picture anew. Only a load that waits for room gets the PS4's pace.
    if (most_moved) *guest::At<int32_t>(moved.address) = waits || room->missing ? most_moved : std::min(most_moved, kMovedKiB);
    const TextureRoom::Now now{room->size, room->spare, room->missing, waits && answer == kNoRoom};
    if (++frames % 900 == 0)
        HeatLogDebug("game", "room for textures: %llu of %llu MiB; %s, answer %u, %u KiB missing", (unsigned long long)now.size >> 20,
                     (unsigned long long)most >> 20, waits ? "a load waits" : "no load waits", answer.load(), room->missing >> 10);
    const TextureRoom::Step step = growth.Frame(now, most);
    if (step.size) {
        room->wanted = step.size;
        HeatLog("game", "a load needs %llu KiB of textures that do not fit: their room grows from %llu to %llu MiB", (unsigned long long)now.missing >> 10,
                (unsigned long long)now.size >> 20, (unsigned long long)step.size >> 20);
    }
    if (step.again) { // as the game does it after it asked for less detail
        uint32_t no_room = kNoRoom;
        answer.compare_exchange_strong(no_room, kNotAsked);
        HeatLogDebug("game", "the load tries again, with %llu MiB of room for textures", (unsigned long long)now.size >> 20);
    }
}

// --- Threads that wait for work --------------------------------------------------------------------
// The game's seven job threads look for work without a pause for 0.25 ms after each piece, and only then sleep.
// They run dry thousands of times a second, so that took half of all they used. A PS4 has the cores to itself; a
// phone pays with power, and lowers its clocks for it. So they look for a shorter time. How they fall asleep and are
// woken stays the engine's own.

constexpr uint64_t kJobWait = 0x5bdfe48; // ticks
constexpr double kJobWaitPs4 = 250;      // microseconds
std::atomic<double> wanted_job_wait{kJobWaitPs4};

void ApplyJobWait() {
    static double applied = kJobWaitPs4;
    static bool ours; // no longer the game's own number
    static const core::Reset reset([] { applied = kJobWaitPs4, ours = false; });
    const double wanted = wanted_job_wait;
    if (wanted == applied) return;
    const double tick = 1e6 / double(host::TicksPerSecond());
    uint64_t &ticks = *guest::At<uint64_t>(Image(kJobWait));
    const double before = double(ticks) * tick;
    applied = wanted;
    if (std::abs(before - kJobWaitPs4) > 5 && !ours) return HeatLog("game", "its threads wait %g us for work, which is not what we know: stays", before);
    ours = true;
    ticks = uint64_t(wanted / tick);
    HeatLog("game", "its threads look for work for %.0f us before they sleep, instead of %.0f", wanted, before);
}

} // namespace

void Install() {
    if (strcmp(kernel::game.title_version, "01.07")) return HeatLog("game", "version %s: nothing of it is changed", kernel::game.title_version);
    known_version = true;
    InstallClock();
    InstallShadows();
    InstallObjects();
    InstallControls();
}

void FrameEnds() {
    ApplyTexturePool();
    ApplyScale();
    ApplyAntiAliasing();
    ApplyReflections();
    ApplyGeometry();
    ApplyTerrain();
    ApplyPlants();
    ApplyShadows();
    ApplyLighting();
    ApplyMotionBlur();
    ApplyPicture();
    ApplyJobWait();
}

} // namespace game

extern "C" void HeatGameSetScale(double percent) { game::wanted_scale = std::clamp(percent, 25., 200.); }
extern "C" void HeatGameSetAntiAliasing(const char *mode) { game::wanted_smoothing = mode; }
extern "C" void HeatGameSetGeometry(double detail) { game::wanted_detail = std::clamp(detail, 0.1, 1.0); }
extern "C" void HeatGameSetTerrain(int faces, double detail) {
    game::wanted_faces = std::clamp(faces, 1, 6);
    game::wanted_terrain = std::clamp(detail, 0.1, 1.0);
}
extern "C" void HeatGameSetDrawDistance(double distance) { game::wanted_distance = std::clamp(distance, 0.1, 1.0); }
extern "C" void HeatGameSetPlants(double distance) { game::wanted_plants = std::clamp(distance, 0.1, 1.0); }
extern "C" void HeatGameSetShadows(double scale) { game::wanted_shadows = std::clamp(scale, 0.25, 1.0); }
extern "C" void HeatGameSetLighting(int tile) { game::wanted_light_tile = tile; }
extern "C" void HeatGameSetOcclusion(int lowered) { game::wanted_occlusion = std::clamp(lowered, 0, 2); }
extern "C" void HeatGameSetEffects(int lowered) { game::wanted_effects = std::clamp(lowered, 0, 2); }
extern "C" void HeatGameSetPostProcess(int lowered) { game::wanted_post = std::clamp(lowered, 0, 2); }
extern "C" void HeatGameSetDepthOfField(int lowered) { game::wanted_focus = std::clamp(lowered, 0, 2); }
extern "C" void HeatGameSetMotionBlur(int on) { game::wanted_blur = on != 0; }
extern "C" void HeatGameSetJobWait(double microseconds) { game::wanted_job_wait = std::clamp(microseconds, 0., 250.); }
extern "C" void HeatGameSetReflections(int size) { game::wanted_probe = std::clamp(size, 32, 256); }
extern "C" void HeatGameSetTexturePool(int percent) { game::wanted_pool = std::clamp(percent, 25, 100); }
