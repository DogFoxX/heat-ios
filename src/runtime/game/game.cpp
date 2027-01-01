#include "game.h"

#include "../core/call.h"
#include "../core/hook.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../kernel/game.h"
#include "../kernel/modules.h"
#include "controls.h"
#include "settings.h"

#include <algorithm>
#include <atomic>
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

// --- Textures ------------------------------------------------------------------------------------
// The game loads as much detail as fits into a pool, whose size it asks for when it makes it, after the first frame.

std::atomic<int> wanted_pool{100};

void ApplyTexturePool() {
    static bool done;
    static const core::Reset reset([] { done = false; });
    if (done) return;
    const int percent = wanted_pool;
    const Settings textures = percent == 100 ? Settings() : Settings::Get("TextureStreamingSettings");
    if (percent != 100 && !textures) return; // not there yet
    done = true;
    if (percent == 100) return;
    const Setting own = textures.Find("OverridePoolSize"), size = textures.Find("PoolSize"), spare = textures.Find("PoolHeadroomSize");
    if (own.kind != Setting::kBool || size.kind != Setting::kInt || spare.kind != Setting::kInt)
        return HeatLog("game", "no size for its textures: that stays as it is");
    for (const Setting &kib : {size, spare}) *guest::At<int32_t>(kib.address) = int32_t(int64_t(*guest::At<int32_t>(kib.address)) * percent / 100);
    *guest::At<uint8_t>(own.address) = 1;
    HeatLog("game", "room for textures: %d MiB, %d %% of the PS4's", *guest::At<int32_t>(size.address) >> 10, percent);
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
    InstallClock();
    InstallControls();
}

void FrameEnds() {
    ApplyTexturePool();
    ApplyScale();
    ApplyAntiAliasing();
    ApplyReflections();
    ApplyGeometry();
    ApplyJobWait();
}

} // namespace game

extern "C" void HeatGameSetScale(double percent) { game::wanted_scale = std::clamp(percent, 25., 200.); }
extern "C" void HeatGameSetAntiAliasing(const char *mode) { game::wanted_smoothing = mode; }
extern "C" void HeatGameSetGeometry(double detail) { game::wanted_detail = std::clamp(detail, 0.1, 1.0); }
extern "C" void HeatGameSetJobWait(double microseconds) { game::wanted_job_wait = std::clamp(microseconds, 0., 250.); }
extern "C" void HeatGameSetReflections(int size) { game::wanted_probe = std::clamp(size, 32, 256); }
extern "C" void HeatGameSetTexturePool(int percent) { game::wanted_pool = std::clamp(percent, 50, 100); }
