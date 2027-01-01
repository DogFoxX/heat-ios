#import "GpuWatch.h"
#import "Boot.h"
#include "../runtime/core/log.h"
#import <Metal/Metal.h>
#include <objc/runtime.h>
#include <os/lock.h>

void HeatTraceGPU(void); // gpu/commands.mm: what the chip has begun and not finished

enum { kSlots = 256, kMostFailures = 24 };
static const double kLong = 2; // seconds

typedef struct {
    CFAbsoluteTime since; // 0: free
    uintptr_t maker;
    bool told;
    char label[40], queue[32];
} Waiting;
static Waiting slots[kSlots];
static __unsafe_unretained id<MTLCommandBuffer> buffers[kSlots]; // valid while its slot is taken
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static void (*commit)(id, SEL);

static void Failed(id<MTLCommandBuffer> buffer, const Waiting *was) {
    static int failures;
    os_unfair_lock_lock(&lock);
    const int number = ++failures;
    os_unfair_lock_unlock(&lock);
    // All but the one at fault are victims, so that one is said however many came before.
    const bool victim = [buffer.error.localizedDescription containsString:@"ictim"];
    if (number > kMostFailures && (victim || number > 400)) return;
    NSError *error = buffer.error;
    NSError *cause = error.userInfo[NSUnderlyingErrorKey];
    NSString *text = error.localizedDescription ?: @"";
    HeatLog("gpu", "command buffer %s (queue %s, by %s) failed %.1f s after its start, %.1f ms on the GPU: %s (%ld, cause %ld)%s",
            was->label, was->queue, HeatCodePlace(was->maker), CFAbsoluteTimeGetCurrent() - was->since,
            MAX(0, buffer.GPUEndTime - buffer.GPUStartTime) * 1000, text.UTF8String, (long)error.code, (long)cause.code,
            victim ? "; discarded because of another one" : "");
    for (id<MTLCommandBufferEncoderInfo> part in error.userInfo[MTLCommandBufferEncoderInfoErrorKey]) {
        if (part.errorState != MTLCommandEncoderErrorStateFaulted && part.errorState != MTLCommandEncoderErrorStateAffected) continue;
        HeatLog("gpu", "  its part \"%s\": %s", (part.label ?: @"").UTF8String,
                part.errorState == MTLCommandEncoderErrorStateFaulted ? "at fault" : "affected");
    }
}

static void Commit(id self, SEL name) {
    id<MTLCommandBuffer> buffer = self;
    Waiting new = {.since = CFAbsoluteTimeGetCurrent(), .maker = (uintptr_t)__builtin_return_address(0)};
    strlcpy(new.label, buffer.label.UTF8String ?: "without a name", sizeof new.label);
    strlcpy(new.queue, buffer.commandQueue.label.UTF8String ?: "without a name", sizeof new.queue);
    int slot = 0;
    os_unfair_lock_lock(&lock);
    while (slot < kSlots && slots[slot].since) slot++;
    if (slot < kSlots) {
        slots[slot] = new;
        buffers[slot] = buffer;
    }
    os_unfair_lock_unlock(&lock);
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> done) {
        Waiting was = new;
        if (slot < kSlots) {
            os_unfair_lock_lock(&lock);
            was = slots[slot];
            slots[slot].since = 0;
            buffers[slot] = nil;
            os_unfair_lock_unlock(&lock);
        }
        if (done.status == MTLCommandBufferStatusError) Failed(done, &was);
        else if (was.told)
            HeatLog("gpu", "command buffer %s (queue %s) is done after %.1f s, %.1f ms of them on the GPU", was.label,
                    was.queue, CFAbsoluteTimeGetCurrent() - was.since, (done.GPUEndTime - done.GPUStartTime) * 1000);
    }];
    commit(self, name);
}

void HeatWatchGPU(void) {
    id<MTLCommandBuffer> any = [[MTLCreateSystemDefaultDevice() newCommandQueue] commandBuffer];
    Method method = class_getInstanceMethod(object_getClass(any), @selector(commit));
    if (!method || commit) return;
    commit = (void (*)(id, SEL))method_getImplementation(method);
    method_setImplementation(method, (IMP)Commit);
}

double HeatCheckGPU(void) {
    static bool stuck;
    const CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();
    double longest = 0;
    int waiting = 0, count = 0, order[8];
    Waiting list[8];
    long status[8];
    os_unfair_lock_lock(&lock);
    for (int i = 0; i < kSlots; i++) {
        if (!slots[i].since) continue;
        waiting++;
        longest = MAX(longest, now - slots[i].since);
        if (now - slots[i].since < kLong || slots[i].told) continue;
        slots[i].told = true;
        // The oldest first: work that is stuck holds up what comes after it.
        int at = MIN(count, 7);
        if (count == 8 && slots[i].since >= list[7].since) continue;
        for (; at > 0 && list[at - 1].since > slots[i].since; at--) {
            list[at] = list[at - 1];
            order[at] = order[at - 1];
        }
        list[at] = slots[i];
        order[at] = i;
        count = MIN(count + 1, 8);
    }
    for (int i = 0; i < count; i++) status[i] = (long)buffers[order[i]].status;
    os_unfair_lock_unlock(&lock);
    if (count) HeatLog("gpu", "%d command buffers wait, the longest for %.1f s; the oldest:", waiting, longest);
    for (int i = 0; i < count; i++)
        HeatLog("gpu", "  %s (queue %s, by %s): %.1f s, %s", list[i].label, list[i].queue, HeatCodePlace(list[i].maker),
                now - list[i].since, status[i] >= (long)MTLCommandBufferStatusScheduled ? "with the GPU" : "waits for others");
    // On a thread of its own: it asks the driver, and nobody knows whether that answers then.
    if (count && !stuck) dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ HeatTraceGPU(); });
    if (longest >= kLong) stuck = true;
    else if (stuck) {
        stuck = false;
        HeatLog("gpu", "the GPU goes on");
    }
    return longest;
}
