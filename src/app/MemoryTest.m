#import "MemoryTest.h"
#import "Theme.h"
#import <Metal/Metal.h>
#import <mach/mach.h>
#import <os/proc.h>
#import <stdatomic.h>
#import <stdlib.h>
#import <sys/mman.h>
#import <sys/sysctl.h>

// In libSystem and Security on iOS, but the SDK's headers leave them out.
extern kern_return_t mach_vm_remap(vm_map_t, mach_vm_address_t *, mach_vm_size_t, mach_vm_offset_t, int,
                                   vm_map_t, mach_vm_address_t, boolean_t, vm_prot_t *, vm_prot_t *,
                                   vm_inherit_t);
typedef struct __SecTask *SecTaskRef;
extern SecTaskRef SecTaskCreateFromSelf(CFAllocatorRef);
extern CFTypeRef SecTaskCopyValueForEntitlement(SecTaskRef, CFStringRef, CFErrorRef *);

static const uint64_t MiB = 1ull << 20, GiB = 1ull << 30;
// The fill stops this far from the limit: iOS closes an app that reaches it.
static const uint64_t kFillMargin = 300ull << 20;

static double InGiB(uint64_t bytes) { return bytes / (double)GiB; }

// Reserved the way PS4Recomp's runtime reserves the game's memory. Nothing is used until written.
static uint8_t *Reserve(uint64_t hint, uint64_t size) {
    void *p = mmap((void *)(uintptr_t)hint, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

// The largest block that can be reserved now, to 256 MiB.
static uint64_t LargestReservation(void) {
    uint64_t works = 0, fails = 4096 * GiB;
    while (fails - works > 256 * MiB) {
        uint64_t size = (works + (fails - works) / 2) & ~(16 * MiB - 1);
        uint8_t *p = Reserve(0, size);
        if (p) {
            munmap(p, size);
            works = size;
        } else {
            fails = size;
        }
    }
    return works;
}

// Reserves block after block until less than 1 GiB fits in one, then gives everything back. No
// allocation in between: other threads need some address space too.
static uint64_t TotalReservation(int *blocks, uint64_t *highest) {
    enum { kMax = 64 };
    uint8_t *at[kMax];
    uint64_t sizes[kMax], total = 0;
    int count = 0;
    *highest = 0;
    while (count < kMax) {
        uint64_t size = LargestReservation();
        uint8_t *p = size >= GiB ? Reserve(0, size) : NULL;
        if (!p) break;
        at[count] = p;
        sizes[count++] = size;
        total += size;
        if ((uint64_t)p + size > *highest) *highest = (uint64_t)p + size;
    }
    for (int i = 0; i < count; i++) munmap(at[i], sizes[i]);
    *blocks = count;
    return total;
}

// The runtime needs the game's memory at a host address above every game address, plus a second
// block behind it for the console's physical memory.
static BOOL LayoutFits(uint64_t game, uint64_t backing) {
    uint8_t *a = Reserve(game, game);
    if (!a) return NO;
    uint8_t *b = (uint64_t)a >= game ? Reserve(0, backing) : NULL;
    if (b) munmap(b, backing);
    munmap(a, game);
    return b != NULL;
}

// One piece of memory visible at two addresses, and usable by the GPU at the second.
static NSString *AliasResult(id<MTLDevice> device) {
    const uint64_t size = 64 * MiB;
    uint8_t *backing = Reserve(0, size), *view = Reserve(0, size);
    NSString *result = @"could not reserve memory";
    if (backing && view) {
        mach_vm_address_t target = (mach_vm_address_t)view;
        vm_prot_t current = 0, maximum = 0;
        kern_return_t error = mach_vm_remap(mach_task_self(), &target, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                                            mach_task_self(), (mach_vm_address_t)backing, FALSE, &current, &maximum,
                                            VM_INHERIT_SHARE);
        if (error != KERN_SUCCESS) {
            result = [NSString stringWithFormat:@"no (error %d)", error];
        } else {
            volatile uint8_t *one = backing + 5 * MiB, *two = view + 5 * MiB;
            *one = 0x5a;
            BOOL shared = *two == 0x5a;
            *two = 0xa5;
            shared = shared && *one == 0xa5;
            BOOL gpu = NO;
            @autoreleasepool {
                gpu = [device newBufferWithBytesNoCopy:view length:size options:MTLResourceStorageModeShared
                                           deallocator:nil] != nil;
            }
            result = [NSString stringWithFormat:@"%@, GPU buffer on it: %@", shared ? @"yes" : @"no, the copies differ",
                                                gpu ? @"yes" : @"no"];
        }
    }
    if (backing) munmap(backing, size);
    if (view) munmap(view, size);
    return result;
}

static NSString *Entitlement(NSString *name) {
    SecTaskRef task = SecTaskCreateFromSelf(NULL);
    if (!task) return @"unknown";
    id value = CFBridgingRelease(SecTaskCopyValueForEntitlement(task, (__bridge CFStringRef)name, NULL));
    CFRelease(task);
    return [value isKindOfClass:NSNumber.class] && [value boolValue] ? @"yes" : @"no";
}

static uint64_t Footprint(void) {
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
}

static NSURL *ResultFile(void) {
    NSURL *folder = [NSFileManager.defaultManager URLsForDirectory:NSDocumentDirectory inDomains:NSUserDomainMask].firstObject;
    return [folder URLByAppendingPathComponent:@"memory-test.txt"];
}

@implementation HeatMemoryTest {
    UITextView *_text;
    UIButton *_run, *_copy, *_back;
    NSFileHandle *_file;  // test thread only
    atomic_int _warnings;
}

- (UIButton *)button:(NSString *)title primary:(BOOL)primary action:(SEL)action {
    UIButton *button = HeatButton(title, primary);
    [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = HeatBackground();
    _text = [UITextView new];
    _text.editable = NO;
    _text.backgroundColor = UIColor.clearColor;
    _text.textColor = UIColor.whiteColor;
    _text.font = [UIFont monospacedSystemFontOfSize:12 weight:UIFontWeightRegular];
    _run = [self button:@"Run Test" primary:YES action:@selector(run)];
    _copy = [self button:@"Copy" primary:NO action:@selector(copyResult)];
    _back = [self button:@"Back" primary:NO action:@selector(back)];
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[_back, _copy, _run]];
    row.distribution = UIStackViewDistributionFillEqually;
    row.spacing = 12;
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[_text, row]];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = 12;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:stack];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [stack.topAnchor constraintEqualToAnchor:safe.topAnchor constant:12],
        [stack.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
        [stack.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:16],
        [stack.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-16],
        [row.heightAnchor constraintEqualToConstant:44]
    ]];
    // Still there if iOS closed the app during the test.
    NSString *last = [NSString stringWithContentsOfURL:ResultFile() encoding:NSUTF8StringEncoding error:NULL];
    if (!last.length) {
        _text.text = @"Takes a few seconds. Close other apps first.\n\nIf the app closes during the test, open this screen "
                     @"again: the result up to then is kept.";
    } else if ([last containsString:@"Finished."]) {
        _text.text = [@"Last result:\n\n" stringByAppendingString:last];
    } else {
        _text.text = [@"The last test did not finish. Result up to then:\n\n" stringByAppendingString:last];
    }
}

- (void)didReceiveMemoryWarning {
    [super didReceiveMemoryWarning];
    atomic_fetch_add(&_warnings, 1);
}

- (void)back {
    [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)copyResult {
    UIPasteboard.generalPasteboard.string = _text.text;
}

- (void)run {
    _run.enabled = _back.enabled = NO;
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    atomic_store(&_warnings, 0);
    _text.text = @"";
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        [@"" writeToURL:ResultFile() atomically:NO encoding:NSUTF8StringEncoding error:NULL];
        self->_file = [NSFileHandle fileHandleForWritingToURL:ResultFile() error:NULL];
        [self measure];
        [self->_file closeAndReturnError:NULL];
        self->_file = nil;
        dispatch_async(dispatch_get_main_queue(), ^{
            self->_run.enabled = self->_back.enabled = YES;
            UIApplication.sharedApplication.idleTimerDisabled = NO;
        });
    });
}

// Test thread. On disk before the test goes on: iOS may close the app at the next step.
- (void)line:(NSString *)format, ... NS_FORMAT_FUNCTION(1, 2) {
    va_list arguments;
    va_start(arguments, format);
    NSString *line = [[[NSString alloc] initWithFormat:format arguments:arguments] stringByAppendingString:@"\n"];
    va_end(arguments);
    [_file writeData:[line dataUsingEncoding:NSUTF8StringEncoding] error:NULL];
    [_file synchronizeAndReturnError:NULL];
    dispatch_async(dispatch_get_main_queue(), ^{
        self->_text.text = [self->_text.text stringByAppendingString:line];
    });
}

- (void)measure {
    char model[64] = "?";
    size_t length = sizeof(model);
    sysctlbyname("hw.machine", model, &length, NULL, 0);
    NSProcessInfo *process = NSProcessInfo.processInfo;
    [self line:@"Heat %@ memory test", [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"]];
    [self line:@"%s, %@", model, process.operatingSystemVersionString];
    [self line:@"Installed memory: %.2f GiB", InGiB(process.physicalMemory)];
    [self line:@"Run from LiveContainer: %@", getenv("LC_HOME_PATH") ? @"yes" : @"no"];

    [self line:@"\nEntitlements"];
    [self line:@"Increased memory limit: %@", Entitlement(@"com.apple.developer.kernel.increased-memory-limit")];
    [self line:@"Extended addressing: %@", Entitlement(@"com.apple.developer.kernel.extended-virtual-addressing")];

    [self line:@"\nAddress space"];
    [self line:@"Largest block: %.2f GiB", InGiB(LargestReservation())];
    int blocks = 0;
    uint64_t highest = 0, total = TotalReservation(&blocks, &highest);
    [self line:@"All blocks: %.2f GiB in %d, up to address %.2f GiB", InGiB(total), blocks, InGiB(highest)];
    const uint64_t backing = 8 * GiB;
    const int layouts[] = {2048, 512, 128, 64, 48, 32, 24, 20, 16, 12, 10, 8, 6, 4};
    int fits = 0;
    for (size_t i = 0; i < sizeof(layouts) / sizeof(*layouts) && !fits; i++)
        if (LayoutFits(layouts[i] * GiB, backing)) fits = layouts[i];
    if (fits)
        [self line:@"Game layout: %d GiB fits, with 8 GiB behind it", fits];
    else
        [self line:@"Game layout: not even 4 GiB fits with 8 GiB behind it"];

    [self line:@"\nRuntime needs"];
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    [self line:@"Same memory at two addresses: %@", AliasResult(device)];
    [self line:@"Largest GPU buffer: %.2f GiB", InGiB(device.maxBufferLength)];
    [self line:@"GPU's recommended total: %.2f GiB", InGiB(device.recommendedMaxWorkingSetSize)];

    [self line:@"\nMemory limit"];
    uint64_t used = Footprint(), available = os_proc_available_memory();
    [self line:@"Used %.2f GiB + available %.2f GiB = limit %.2f GiB", InGiB(used), InGiB(available), InGiB(used + available)];
    if (available <= kFillMargin) {
        [self line:@"Fill skipped: iOS reports no room"];
    } else {
        [self fill];
    }
    [self line:@"\nFinished."];
}

// Uses real memory up to just below the limit, to see whether iOS keeps its word.
- (void)fill {
    enum { kMax = 1024 };
    const uint64_t step = 64 * MiB;
    static uint8_t *chunks[kMax];
    uint8_t noise[16384];
    // Random, so iOS cannot compress it away.
    arc4random_buf(noise, sizeof(noise));
    int count = 0;
    NSString *reason = @"test maximum reached";
    [self line:@"Filling. If this is the last part, iOS closed the app here:"];
    while (count < kMax) {
        if (os_proc_available_memory() < kFillMargin + step) {
            reason = @"near the limit";
            break;
        }
        uint8_t *chunk = Reserve(0, step);
        if (!chunk) {
            reason = @"no address space left";
            break;
        }
        for (uint64_t at = 0; at < step; at += sizeof(noise)) {
            memcpy(chunk + at, noise, sizeof(noise));
            *(uint64_t *)(chunk + at) = (uint64_t)count << 32 | at;
        }
        chunks[count++] = chunk;
        if (count % 8 == 0) [self line:@"  %.1f GiB", InGiB(count * step)];
    }
    uint64_t used = Footprint();
    for (int i = 0; i < count; i++) munmap(chunks[i], step);
    [self line:@"Filled %.2f GiB (app at %.2f GiB): %@", InGiB(count * step), InGiB(used), reason];
    [self line:@"Memory warnings from iOS: %d", atomic_load(&_warnings)];
}
@end
