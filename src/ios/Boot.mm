// Starts the translated game on our runtime and watches it: memory, speed and the graphics chip.
#import "Boot.h"
#import "Controller.h"
#import "GameFiles.h"
#import "GpuWatch.h"
#include "../runtime/content/package.h"
#include "../runtime/core/call.h"
#include "../runtime/core/crash.h"
#include "../runtime/core/enter.h"
#include "../runtime/core/log.h"
#include "../runtime/core/memory_limit.h"
#include "../runtime/core/memory_rule.h"
#include "../runtime/core/output.h"
#include "../runtime/core/session.h"
#include "../runtime/game/game.h"
#include "../runtime/gpu/game_renderer.h"
#include "../runtime/gpu/prebuild.h"
#include "../runtime/host/host.h"
#include "../runtime/kernel/files.h"
#include "../runtime/kernel/game.h"
#include "../runtime/kernel/memory.h"
#include "../runtime/kernel/process.h"
#include "../runtime/system/system.h"
#include "../runtime/video/screen.h"
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#include <mach/mach.h>
#include <os/proc.h>
#include <sys/resource.h>

#include <algorithm>
#include <memory>
#include <string>

@implementation HeatQuestion
@end
@implementation HeatBootScreen
@end

static HeatBootScreen *the_screen; // main thread; nil: the game does not run

NSString *HeatCacheFolder(void) { return [HeatDocuments() stringByAppendingPathComponent:@"cache"]; }

NSString *HeatBootProblem(void) {
    if (NSString *missing = [HeatGameFiles found].missing) return missing;
    if (!HeatMemoryEnough(HeatMemoryLimit()))
        return [NSString stringWithFormat:@"Increased Memory Limit is required: iOS gives Heat only %.1f GB of memory. Add it with "
                                          @"GetMoreRam, then install Heat again.", HeatMemoryLimit() / 1024.0];
    return nil;
}

static uint64_t Footprint(uint64_t *peak = nullptr) {
    task_vm_info_data_t info = {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return 0;
    if (peak) *peak = uint64_t(info.ledger_phys_footprint_peak);
    return info.phys_footprint;
}

static void OnScreen(void (^work)(HeatBootScreen *screen)) {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (the_screen) work(the_screen);
    });
}
static void Say(NSString *text, bool stays) {
    OnScreen(^(HeatBootScreen *screen) { screen.say(text, stays); });
}

// What is watched, from the start of the game on.
static struct {
    CFAbsoluteTime start, last;
    uint64_t frames, highest;
    double processor;
    int ticks;
    bool stuck, ran, gone;
} watched;

// What the graphics chip and the renderer do, on the screen too if they stop.
static void WatchRenderer(void) {
    const double wait = HeatCheckGPU();
    if (wait >= 3 && !watched.stuck) Say(@"The graphics chip is stuck, waiting for iOS to reset it…", false);
    watched.stuck = wait >= 3;
    const bool runs = gpu::GameRenderer::Running() != nullptr;
    watched.ran |= runs;
    if (!watched.ran || runs || watched.gone) return;
    watched.gone = true;
    HeatLog("gpu", "the renderer gave up: the picture stays as it is from here on");
    Say(@"The renderer gave up. Quit the game and start it again", true);
}

static double ProcessorSeconds(void) {
    struct rusage use;
    getrusage(RUSAGE_SELF, &use);
    return use.ru_utime.tv_sec + use.ru_stime.tv_sec + (use.ru_utime.tv_usec + use.ru_stime.tv_usec) / 1e6;
}

static void Watch(void) {
    auto &[start, last, frames, highest, processor, ticks, stuck, ran, gone] = watched;
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    if (!start) start = last = now;
    WatchRenderer();

    HeatSession *session = HeatSessionNow();
    uint64_t peak = 0;
    session->used = uint32_t(Footprint(&peak) >> 20);
    session->left = uint32_t(os_proc_available_memory() >> 20);
    session->peak = uint32_t(peak >> 20);
    session->frames = HeatScreenNow().frames;
    session->seconds = now - start;
    if (session->peak >= highest + 512) {
        highest = session->peak;
        HeatLog("memory", "used %u MiB, left %u MiB, after %.0f s", session->used, session->left, session->seconds);
    }
    ticks++;
    if (!HeatLogIsDebug() || ticks % 4) return;
    const double all = ProcessorSeconds();
    HeatLogDebug("perf", "%.0f s: %.1f fps, CPU %.0f %%, memory used %u MiB, left %u MiB, peak %u MiB, frames %llu, thermal %ld",
                 session->seconds, (session->frames - frames) / (now - last), (all - processor) / (now - last) * 100, session->used,
                 session->left, session->peak, session->frames, (long)NSProcessInfo.processInfo.thermalState);
    frames = session->frames;
    processor = all;
    last = now;
    if (ticks % 40 == 0) HeatLogGPUMemory();
}

static dispatch_source_t watch;
static dispatch_queue_t WatchQueue(void) {
    static dispatch_queue_t queue = dispatch_queue_create("heat.watch", dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    return queue;
}

static void StartWatching(void) {
    dispatch_sync(WatchQueue(), ^{ watched = {}; });
    watch = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, WatchQueue());
    dispatch_source_set_timer(watch, DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC, 20 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(watch, ^{ @autoreleasepool { Watch(); } });
    dispatch_resume(watch);
}

static void StopWatching(void) {
    dispatch_source_cancel(watch);
    dispatch_sync(WatchQueue(), ^{}); // the last look is over
    watch = nil;
}

#pragma mark - The console

// The game's addresses. Its code was translated for an image at 0, and the range it gives out itself was
// moved to 16-48 GiB (MOVED in tools/build_guest.py), because an app gets 64 GiB in all.
static constexpr uint64_t kSpace = 0xC00000000;
static constexpr kernel::ProcessSetup kSetup = {{0, 0x10000000, 0x400000000, 0x400000000, kSpace}, 4928ull << 20, 320ull << 20};

static NSString *Folder(NSSearchPathDirectory place, NSString *name) {
    NSString *folder = [NSSearchPathForDirectoriesInDomains(place, NSUserDomainMask, YES).firstObject stringByAppendingPathComponent:name];
    [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
    return folder;
}

// Documents/saves/<user>. Up to 0.2 PS4Recomp's runtime kept them elsewhere: those are copied once.
static NSString *Saves(void) {
    NSFileManager *files = NSFileManager.defaultManager;
    NSString *all = [HeatDocuments() stringByAppendingPathComponent:@"saves"];
    NSString *mine = [all stringByAppendingPathComponent:[NSString stringWithFormat:@"%08x", console::setup.user]];
    if ([files fileExistsAtPath:mine]) return mine;
    [files createDirectoryAtPath:all withIntermediateDirectories:YES attributes:nil error:nil];
    NSString *before = [HeatDocuments() stringByAppendingPathComponent:@"PS4Recomp/saves"];
    for (NSString *game in [files contentsOfDirectoryAtPath:before error:nil]) {
        if (![game containsString:@"CUSA15081"]) continue;
        NSString *users = [before stringByAppendingPathComponent:game];
        for (NSString *user in [files contentsOfDirectoryAtPath:users error:nil]) {
            NSString *old = [users stringByAppendingPathComponent:user];
            if (![user hasPrefix:@"user_"] || ![files contentsOfDirectoryAtPath:old error:nil].count) continue;
            NSError *error = nil;
            const BOOL copied = [files copyItemAtPath:old toPath:mine error:&error];
            HeatLog("saves", "the saves of the versions before 0.3 %s%s", copied ? "are copied" : "can't be copied: ",
                    error.localizedDescription.UTF8String ?: "");
            if (copied) return mine;
        }
    }
    [files createDirectoryAtPath:mine withIntermediateDirectories:YES attributes:nil error:nil];
    return mine;
}

// Null, or what to tell the player.
static NSString *MountGame(void) {
    HeatGameFiles *found = [HeatGameFiles found];
    if (found.missing) return found.missing;
    auto &files = kernel::Files::Get();
    for (HeatPkg *pkg in @[found.game, found.update]) { // the update lies over the game
        std::string why;
        std::shared_ptr<content::Package> package = content::Package::Open(pkg.path.fileSystemRepresentation, &why);
        if (!package || !package->OpenImage(&why)) return [NSString stringWithFormat:@"%@ can't be read: %s", pkg.name, why.c_str()];
        HeatLog("app", "%s: %s %s, %zu files", pkg.name.UTF8String, package->content_id().c_str(), package->version().c_str(), package->files().size());
        const auto &numbers = package->parameters().numbers;
        for (int i = 0; i < 4; i++)
            if (const auto value = numbers.find("USER_DEFINED_PARAM_" + std::to_string(i + 1)); value != numbers.end())
                console::setup.user_defined[i] = int32_t(value->second);
        if (std::vector<uint8_t> chunks = package->Item(content::Package::kChunks); !chunks.empty()) console::setup.chunks = std::move(chunks);
        files.Mount("/app0", kernel::PackageVolume(package));
    }
    console::setup.dlc.clear(); // from the last start
    for (HeatDlc *dlc in HeatAllDlc())
        if ([found hasDlc:dlc]) console::setup.dlc.push_back(dlc.contentId.UTF8String);
    HeatLog("app", "%zu DLC", console::setup.dlc.size());
    return nil;
}

static NSString *StartConsole(void) {
    static bool space = false; // it stays when the game is quit, without memory
    if (!space) {
        guest::memory = host::ReserveSpace(kSpace);
        space = guest::memory && host::MakePhysical(kSetup.direct_bytes);
    }
    if (!space) return @"iOS gives Heat too little address space. Install Heat again with Increased Memory Limit.";
    kernel::Memory::Get().OnChange([](uint64_t address, uint64_t bytes, bool mapped) {
        gpu::GameRenderer *renderer = gpu::GameRenderer::Running();
        if (mapped && renderer) renderer->MemoryMapped(address, bytes);
    });
    kernel::Prepare(kSetup);
    uint64_t bytes = 0;
    NSString *image = [NSBundle.mainBundle pathForResource:@"guest_image" ofType:@"bin"];
    if (!image || !host::MapFile(image.fileSystemRepresentation, guest::memory + kSetup.layout.image, &bytes) || bytes != kernel::game.image_bytes)
        return @"The app is damaged: the game's image is missing. Install Heat again.";
    PrepareTranslated();
    game::Install();
    HeatLog("app", "game code %s at %p", kernel::game.title_version, (void *)guest::memory);

    if (NSString *problem = MountGame()) return problem;
    NSString *temporary = Folder(NSCachesDirectory, @"temp0");
    auto &files = kernel::Files::Get();
    files.Mount("/temp0", kernel::FolderVolume(temporary.fileSystemRepresentation, true));
    files.Mount("/download0", kernel::FolderVolume(Folder(NSApplicationSupportDirectory, @"download0").fileSystemRepresentation, true));
    files.Mount("/data", kernel::FolderVolume(Folder(NSApplicationSupportDirectory, @"data").fileSystemRepresentation, true));
    console::setup.temporary = temporary.fileSystemRepresentation;
    console::setup.saves = Saves().fileSystemRepresentation;
    console::RepairSaves();
    return nil;
}

static void ConnectDialogs(void) {
    console::dialogs.ask = [](const console::Question &question, std::function<void(int)> answer) {
        HeatQuestion *shown = [HeatQuestion new];
        shown.text = [NSString stringWithUTF8String:question.text.c_str()] ?: @"";
        NSMutableArray<NSString *> *buttons = [NSMutableArray array];
        for (const std::string &button : question.buttons) [buttons addObject:[NSString stringWithUTF8String:button.c_str()] ?: @"OK"];
        const bool only_cancel = question.can_cancel && question.buttons.empty();
        if (only_cancel) [buttons addObject:@"Cancel"];
        shown.buttons = buttons;
        shown.progress = question.progress;
        shown.answer = ^(NSInteger button) { answer(only_cancel ? -1 : int(button)); };
        HeatLogDebug("app", "the game asks: %s", question.text.c_str());
        OnScreen(^(HeatBootScreen *screen) { screen.ask(shown); });
    };
    console::dialogs.dismiss = [] { OnScreen(^(HeatBootScreen *screen) { screen.ask(nil); }); };
}

#pragma mark - The start and the end

static void Pause(bool on) {
    if (!the_screen) return; // it is ending, and with it the renderer
    if (gpu::GameRenderer *renderer = gpu::GameRenderer::Running()) renderer->Pause(on);
}

static void FollowTheApp(void) {
    for (NSNotificationName name in @[UIApplicationDidReceiveMemoryWarningNotification, UIApplicationDidEnterBackgroundNotification,
                                      UIApplicationWillEnterForegroundNotification]) {
        [NSNotificationCenter.defaultCenter addObserverForName:name object:nil queue:nil usingBlock:^(NSNotification *note) {
            if (!the_screen) return;
            HeatSession *session = HeatSessionNow();
            if (note.name == UIApplicationDidReceiveMemoryWarningNotification) {
                session->memory_warnings++;
            } else {
                const bool background = note.name == UIApplicationDidEnterBackgroundNotification;
                Pause(background);
                session->state = background ? HeatSession::kSessionInBackground : HeatSession::kSessionRuns;
            }
            HeatLog("app", "%s, used %llu MiB, left %zu MiB", note.name.UTF8String, Footprint() >> 20, os_proc_available_memory() >> 20);
        }];
    }
}

// Starting and ending wait for each other.
static dispatch_queue_t GameQueue(void) {
    static dispatch_queue_t queue = dispatch_queue_create("heat.game", dispatch_queue_attr_make_with_qos_class(
        DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
    return queue;
}

static void ConnectOnce(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        HeatCaptureOutput();
        HeatCountGPUMemory();
        HeatWatchGPU();
        FollowTheApp();
        ConnectDialogs();
        kernel::OnEnd([](int32_t status) {
            HeatLog("app", "the game has ended (%d)", status);
            OnScreen(^(HeatBootScreen *screen) { screen.ended(); });
        });
    });
}

void HeatBoot(HeatBootScreen *screen) {
    the_screen = screen;
    ConnectOnce();
    HeatReportCrashes(); // again, in case anything took the signals since the app started
    HeatSessionNow()->state = HeatSession::kSessionRuns;
    StartWatching();
    // Sound also with the ring switch on silent, as games do.
    NSError *audio = nil;
    [AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback error:&audio];
    if (!audio) [AVAudioSession.sharedInstance setActive:YES error:&audio];
    if (audio) HeatLog("audio", "session: %s", audio.localizedDescription.UTF8String);
    HeatStartController();
    HeatCancelPrebuild(false);

    NSString *own = [HeatCacheFolder() stringByAppendingPathComponent:@"pipelines.bin"];
    NSString *shipped = [NSBundle.mainBundle pathForResource:@"pipelines" ofType:@"bin"];
    dispatch_async(GameQueue(), ^{
        if (NSString *problem = StartConsole()) {
            HeatLog("app", "the game can't start: %s", problem.UTF8String);
            Say(problem, true);
            return;
        }
        struct Told {
            std::atomic<uint32_t> most{0};
            std::atomic<bool> queued{false}; // one at a time
        };
        const auto told = std::make_shared<Told>();
        HeatPrebuild(own.fileSystemRepresentation, shipped.fileSystemRepresentation, ^(uint32_t done, uint32_t all) {
            for (uint32_t before = told->most; before < done && !told->most.compare_exchange_weak(before, done);) {}
            if (told->queued.exchange(true)) return;
            dispatch_async(dispatch_get_main_queue(), ^{
                told->queued = false;
                if (the_screen == screen) screen.building(told->most, all);
            });
        });
        OnScreen(^(HeatBootScreen *now) {
            now.built(^{
                if (the_screen == screen) HeatLog("app", "game thread %s", kernel::Start() ? "started" : "could not be started");
            });
        });
    });
}

void HeatEndGame(void (^done)(BOOL ended)) {
    the_screen = nil;
    HeatCancelPrebuild(true);
    HeatStopController();
    dispatch_async(GameQueue(), ^{ // after a start that is still under way
        const CFAbsoluteTime start = CFAbsoluteTimeGetCurrent();
        const uint64_t before = Footprint();
        StopWatching();
        const bool ended = kernel::Stop();
        if (console::rumble) console::rumble(0, 0); // its threads could still ask for it until now
        if (ended) {
            gpu::GameRenderer::Stop();
            kernel::Reset();
            HeatLog("app", "the game is quit after %.1f s: used %llu MiB before, %llu MiB now, left %zu MiB", CFAbsoluteTimeGetCurrent() - start,
                    before >> 20, Footprint() >> 20, os_proc_available_memory() >> 20);
        } else {
            HeatLog("app", "a thread of the game does not end");
        }
        HeatSessionNow()->state = HeatSession::kSessionEnded;
        HeatLogFlush();
        dispatch_async(dispatch_get_main_queue(), ^{ done(ended); });
    });
}
