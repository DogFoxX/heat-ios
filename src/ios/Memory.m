// Who holds the GPU memory: live Metal buffers and textures by the code that made them. The runtime
// counts its texture cache only, and in the open world 1 GB more was in use (docs/IOS_PORT.md).
#import "Boot.h"
#import <Metal/Metal.h>
#include <dlfcn.h>
#include "../runtime/core/log.h"
#include <mach-o/loader.h>
#include <objc/runtime.h>
#include <os/lock.h>

enum { kMakers = 256, kShown = 14 };
typedef struct { uintptr_t code; int64_t bytes, count; } Maker;
static Maker makers[kMakers]; // open addressing by code address; a full table counts in slot 0
static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;

static int Count(int slot, uintptr_t code, int64_t bytes) {
    os_unfair_lock_lock(&lock);
    if (slot < 0) {
        slot = 0;
        for (uintptr_t i = 0, at = code >> 2; i < kMakers - 1; i++, at++) {
            Maker *m = &makers[1 + at % (kMakers - 1)];
            if (m->code && m->code != code) continue;
            m->code = code;
            slot = (int)(m - makers);
            break;
        }
    }
    makers[slot].bytes += bytes;
    makers[slot].count += bytes < 0 ? -1 : 1;
    os_unfair_lock_unlock(&lock);
    return slot;
}

// Lives as long as the buffer or texture it is attached to.
@interface HeatAllocation : NSObject
@end
@implementation HeatAllocation {
@public
    int _slot;
    int64_t _bytes;
}
- (void)dealloc { Count(_slot, 0, -_bytes); }
@end

static void Note(id<MTLResource> made, void *caller) {
    static const char key;
    if (!made || !made.allocatedSize) return;
    HeatAllocation *a = [HeatAllocation new];
    a->_bytes = (int64_t)made.allocatedSize;
    a->_slot = Count(-1, (uintptr_t)caller, a->_bytes);
    objc_setAssociatedObject(made, &key, a, OBJC_ASSOCIATION_RETAIN);
}

typedef id (*NewBuffer)(id, SEL, NSUInteger, MTLResourceOptions) NS_RETURNS_RETAINED;
typedef id (*NewTexture)(id, SEL, MTLTextureDescriptor *) NS_RETURNS_RETAINED;
static NewBuffer newBuffer;
static NewTexture newTexture;

static id CountedBuffer(id self, SEL name, NSUInteger length, MTLResourceOptions options) NS_RETURNS_RETAINED;
static id CountedBuffer(id self, SEL name, NSUInteger length, MTLResourceOptions options) {
    id made = newBuffer(self, name, length, options);
    Note(made, __builtin_return_address(0));
    return made;
}

static id CountedTexture(id self, SEL name, MTLTextureDescriptor *what) NS_RETURNS_RETAINED;
static id CountedTexture(id self, SEL name, MTLTextureDescriptor *what) {
    id made = newTexture(self, name, what);
    Note(made, __builtin_return_address(0));
    return made;
}

void HeatCountGPUMemory(void) {
    if (getenv("HEAT_NO_GPU_COUNT")) return;
    Class device = object_getClass(MTLCreateSystemDefaultDevice());
    Method buffer = class_getInstanceMethod(device, @selector(newBufferWithLength:options:));
    Method texture = class_getInstanceMethod(device, @selector(newTextureWithDescriptor:));
    if (!buffer || !texture) return;
    newBuffer = (NewBuffer)method_getImplementation(buffer);
    newTexture = (NewTexture)method_getImplementation(texture);
    method_setImplementation(buffer, (IMP)CountedBuffer);
    method_setImplementation(texture, (IMP)CountedTexture);
}

const char *HeatCodePlace(uintptr_t code) {
    static _Thread_local char text[80];
    extern const struct mach_header __dso_handle; // the start of the app, also inside LiveContainer
    Dl_info from;
    if (!code || !dladdr((void *)code, &from) || !from.dli_fname) return "?";
    const char *file = strrchr(from.dli_fname, '/');
    if (from.dli_fbase == &__dso_handle)
        snprintf(text, sizeof text, "0x%llx", (unsigned long long)(code - (uintptr_t)from.dli_fbase) + 0x100000000ull);
    else
        snprintf(text, sizeof text, "%s+0x%llx", file ? file + 1 : from.dli_fname, (unsigned long long)(code - (uintptr_t)from.dli_fbase));
    return text;
}

void HeatLogGPUMemory(void) {
    Maker list[kMakers];
    os_unfair_lock_lock(&lock);
    memcpy(list, makers, sizeof(list));
    os_unfair_lock_unlock(&lock);
    int64_t total = 0;
    for (int i = 0; i < kMakers; i++) total += list[i].bytes;
    if (!total) return;
    char line[1400];
    int at = snprintf(line, sizeof(line), "%lld MiB in buffers and textures; MiB x count by maker:", total >> 20);
    for (int n = 0; n < kShown && at < (int)sizeof(line) - 120; n++) {
        Maker *most = list;
        for (int i = 1; i < kMakers; i++) if (list[i].bytes > most->bytes) most = &list[i];
        if (most->bytes < 1 << 20) break;
        at += snprintf(line + at, sizeof(line) - (size_t)at, " %s:%lldx%lld", HeatCodePlace(most->code), most->bytes >> 20,
                       most->count);
        most->bytes = 0;
    }
    HeatLogDebug("memory", "%s", line);
}
