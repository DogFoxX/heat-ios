#import "AppLog.h"
#import "LiveContainer.h"
#import "Store.h"
#import "Theme.h"
#include "../runtime/core/crash.h"
#include "../runtime/core/log.h"
#include "../runtime/core/memory_limit.h"
#include "../runtime/core/session.h"
#import <Metal/Metal.h>
#include <os/proc.h>
#include <sys/utsname.h>

NSURL *HeatLogFile(void) {
    return [[NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject
        URLByAppendingPathComponent:@"log.txt"];
}

void HeatApplyLogLevel(void) {
    NSString *level = HeatSetting(HeatLogLevelSetting);
    HeatLogSetLevel([level isEqualToString:@"off"] ? kHeatLogOff : [level isEqualToString:@"debug"] ? kHeatLogDebug : kHeatLogNormal);
}

static void Device(void) {
    struct utsname host = {0};
    uname(&host);
    HeatLog("app", "Heat %s, %s, iOS %s, %.2f GiB of memory, %.2f GiB of it at most for the app%s", HeatVersion().UTF8String, host.machine,
            NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String, NSProcessInfo.processInfo.physicalMemory / 1073741824.0,
            HeatMemoryLimit() / 1024.0, HeatInLiveContainer() ? ", in LiveContainer" : "");
    id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
    int family = 0;
    for (int n = 1; n <= 12; n++)
        if ([gpu supportsFamily:(MTLGPUFamily)(MTLGPUFamilyApple1 + n - 1)]) family = n;
    HeatLog("app", "GPU %s, Apple family %d, BC textures %d, largest buffer %llu MiB, recommended in all %llu MiB, log level %s",
            gpu.name.UTF8String, family, gpu.supportsBCTextureCompression, (uint64_t)gpu.maxBufferLength >> 20,
            gpu.recommendedMaxWorkingSetSize >> 20, HeatSetting(HeatLogLevelSetting).UTF8String);
}

// Nothing in the app itself hears of it when iOS closes it for its memory.
static void LastSession(void) {
    NSURL *folder = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask].firstObject;
    [NSFileManager.defaultManager createDirectoryAtURL:folder withIntermediateDirectories:YES attributes:nil error:nil];
    const HeatSession last = HeatSessionOpen([folder URLByAppendingPathComponent:@"session.bin"].fileSystemRepresentation);
    if (last.state != kSessionRuns) return;
    HeatLog("app", "the last session was closed without a crash report, by iOS or by you: after %.0f s and %llu frames, memory "
                   "used %u MiB, left %u MiB, peak %u MiB, %u memory warnings%s", last.seconds, last.frames, last.used, last.left,
            last.peak, last.memory_warnings, last.left < 400 ? "; most likely it had used up its memory" : "");
}

static void Uncaught(NSException *exception) {
    HeatLog("crash", "%s: %s", exception.name.UTF8String, exception.reason.UTF8String);
}

void HeatStartLog(BOOL game) {
    HeatApplyLogLevel();
    HeatLogOpen(HeatLogFile().fileSystemRepresentation, game);
    if (!game) {
        NSSetUncaughtExceptionHandler(Uncaught); // abort() follows, and with it the report (crash.h)
        HeatReportCrashes();
        HeatLog("app", "---- app start ----");
        LastSession();
    }
    Device();
}
