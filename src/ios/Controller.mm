#import "Controller.h"

#import <CoreHaptics/CoreHaptics.h>
#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>

#include "../runtime/core/log.h"
#include "../runtime/system/stick.h"
#include "../runtime/system/system.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

using console::Controller;

#pragma mark - Buttons

namespace {
std::mutex lock;
Controller now;
enum { kGame, kApp, kGameOnceLetGo } owner = kGame;
float left_zone = -1, right_zone = -1, strength = 1;
} // namespace

// Changes as they happen, on a queue of their own: the game reads the newest state, not one from the
// last refresh of the screen.
static dispatch_queue_t Queue(void) {
    static dispatch_queue_t queue = dispatch_queue_create(
        "heat.controller", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    return queue;
}

static GCController *First(void) {
    for (GCController *each in GCController.controllers)
        if (each.extendedGamepad) return each;
    return nil;
}

static uint8_t ToByte(float value) { return uint8_t(std::clamp(lroundf(value * 255), 0l, 255l)); }

static void Read(void) {
    Controller read;
    float left, right;
    {
        std::lock_guard hold(lock);
        left = left_zone, right = right_zone;
    }
    if (GCExtendedGamepad *pad = First().extendedGamepad) {
        const struct {
            GCControllerButtonInput *button;
            uint32_t bit;
        } all[] = {
            {pad.buttonA, Controller::kCross}, {pad.buttonB, Controller::kCircle}, {pad.buttonX, Controller::kSquare}, {pad.buttonY, Controller::kTriangle},
            {pad.leftShoulder, Controller::kL1}, {pad.rightShoulder, Controller::kR1}, {pad.dpad.up, Controller::kUp}, {pad.dpad.down, Controller::kDown},
            {pad.dpad.left, Controller::kLeft}, {pad.dpad.right, Controller::kRight}, {pad.leftThumbstickButton, Controller::kL3},
            {pad.rightThumbstickButton, Controller::kR3}, {pad.buttonMenu, Controller::kOptions}, {pad.buttonOptions, Controller::kTouchPad}};
        read.connected = true;
        for (const auto &each : all)
            if (each.button.isPressed) read.buttons |= each.bit;
        if ([pad isKindOfClass:GCDualShockGamepad.class] && ((GCDualShockGamepad *)pad).touchpadButton.isPressed) read.buttons |= Controller::kTouchPad;
        if ([pad isKindOfClass:GCDualSenseGamepad.class] && ((GCDualSenseGamepad *)pad).touchpadButton.isPressed) read.buttons |= Controller::kTouchPad;
        read.l2 = ToByte(pad.leftTrigger.value), read.r2 = ToByte(pad.rightTrigger.value);
        if (read.l2 > 30) read.buttons |= Controller::kL2;
        if (read.r2 > 30) read.buttons |= Controller::kR2;
        console::ReadStick(pad.leftThumbstick.xAxis.value, pad.leftThumbstick.yAxis.value, left, &read.left_x, &read.left_y);
        console::ReadStick(pad.rightThumbstick.xAxis.value, pad.rightThumbstick.yAxis.value, right, &read.right_x, &read.right_y);
    }
    std::lock_guard hold(lock);
    now = read;
    if (owner == kGameOnceLetGo && !read.buttons) owner = kGame;
}

void HeatGivePadsToApp(BOOL app) {
    {
        std::lock_guard hold(lock);
        owner = app ? kApp : kGameOnceLetGo;
    }
    dispatch_async(Queue(), ^{ Read(); });
}

void HeatSetDeadzones(float left, float right) {
    {
        std::lock_guard hold(lock);
        left_zone = left, right_zone = right;
    }
    dispatch_async(Queue(), ^{ Read(); });
}

static void Watch(GCController *controller) {
    controller.handlerQueue = Queue();
    controller.extendedGamepad.valueChangedHandler = ^(GCExtendedGamepad *pad, GCControllerElement *element) { Read(); };
    dispatch_async(Queue(), ^{ Read(); });
    if (!controller.extendedGamepad) return;
    NSArray *where = [controller.haptics.supportedLocalities.allObjects sortedArrayUsingSelector:@selector(compare:)];
    HeatLog("input", "controller: %s (%s), haptics: %s", controller.vendorName.UTF8String ?: "unnamed", controller.productCategory.UTF8String ?: "unknown kind",
            controller.haptics ? [where componentsJoinedByString:@", "].UTF8String : "none");
}

#pragma mark - Rumble

// One of the PS4 controller's motors: an engine on one part of the controller, and an endless haptic
// whose intensity is the motor's speed. Main queue only. As in ProStreet, where it was tried out.
@interface HeatMotor : NSObject
- (instancetype)initWithController:(GCController *)controller locality:(GCHapticsLocality)locality;
- (void)setLevel:(float)level; // 0 to 1
@end

@implementation HeatMotor {
    CHHapticEngine *_engine;
    id<CHHapticPatternPlayer> _player;
    BOOL _active, _stopped; // stopped: by the system, as when the app was away or the controller slept
    int _errors;
}

- (void)failed:(const char *)what error:(NSError *)error {
    _errors++;
    HeatLog("input", "rumble: %s failed: %s", what, error ? error.localizedDescription.UTF8String : "no reason given");
}

- (instancetype)initWithController:(GCController *)controller locality:(GCHapticsLocality)locality {
    if (!(self = [super init])) return nil;
    _engine = [controller.haptics createEngineWithLocality:locality];
    NSError *error = nil;
    if (![_engine startAndReturnError:&error]) {
        [self failed:"starting" error:error];
        return nil;
    }
    __weak HeatMotor *me = self;
    void (^lost)(void) = ^{ dispatch_async(dispatch_get_main_queue(), ^{ [me lost]; }); };
    _engine.stoppedHandler = ^(CHHapticEngineStoppedReason reason) { lost(); };
    _engine.resetHandler = lost;
    return self;
}

- (void)lost {
    _player = nil;
    _active = NO;
    _stopped = YES;
    _errors = 0;
}

- (BOOL)prepare {
    NSError *error = nil;
    if (_stopped) {
        if (![_engine startAndReturnError:&error]) return [self failed:"starting again" error:error], NO;
        _stopped = NO;
    }
    if (_player) return YES;
    CHHapticEventParameter *full = [[CHHapticEventParameter alloc] initWithParameterID:CHHapticEventParameterIDHapticIntensity value:1];
    CHHapticEvent *event = [[CHHapticEvent alloc] initWithEventType:CHHapticEventTypeHapticContinuous parameters:@[full] relativeTime:0
                                                           duration:GCHapticDurationInfinite];
    CHHapticPattern *pattern = [[CHHapticPattern alloc] initWithEvents:@[event] parameters:@[] error:&error];
    _player = pattern ? [_engine createPlayerWithPattern:pattern error:&error] : nil;
    _active = NO;
    if (_player) return YES;
    [self failed:"making the player" error:error];
    _stopped = YES; // it starts again the next time
    return NO;
}

- (void)setLevel:(float)level {
    if (_errors > 8) return;
    if (level <= 0) {
        if (_active) [_player stopAtTime:0 error:nil];
        _active = NO;
        return;
    }
    if (![self prepare]) return;
    NSError *error = nil;
    CHHapticDynamicParameter *intensity = [[CHHapticDynamicParameter alloc] initWithParameterID:CHHapticDynamicParameterIDHapticIntensityControl
                                                                                          value:level relativeTime:0];
    if (![_player sendParameters:@[intensity] atTime:0 error:&error]) [self failed:"setting the speed" error:error];
    if (_active) return;
    if ([_player startAtTime:0 error:&error]) _active = YES, _errors = 0;
    else [self failed:"playing" error:error];
}
@end

static uint16_t wanted; // large motor << 8 | small one
static bool queued;     // both with `lock`

static void Rumble(void) {
    static NSMapTable<GCController *, NSArray<HeatMotor *> *> *all;
    static CFTimeInterval again;
    static int tries;
    uint16_t want;
    float scale;
    {
        std::lock_guard hold(lock);
        want = wanted, queued = false, scale = strength;
    }
    if (scale <= 0) want = 0;
    GCController *controller = First();
    if (!controller.haptics) return;
    if (!all) all = [NSMapTable weakToStrongObjectsMapTable];
    NSArray<HeatMotor *> *motors = [all objectForKey:controller];
    if (!motors) {
        if (!want || tries >= 5 || CACurrentMediaTime() < again) return;
        HeatMotor *large = nil, *small = nil;
        NSSet<GCHapticsLocality> *where = controller.haptics.supportedLocalities;
        if ([where containsObject:GCHapticsLocalityLeftHandle] && [where containsObject:GCHapticsLocalityRightHandle]) {
            large = [[HeatMotor alloc] initWithController:controller locality:GCHapticsLocalityLeftHandle];
            small = [[HeatMotor alloc] initWithController:controller locality:GCHapticsLocalityRightHandle];
        }
        if (large && small) motors = @[large, small];
        else if (HeatMotor *both = [[HeatMotor alloc] initWithController:controller locality:GCHapticsLocalityDefault]) motors = @[both];
        HeatLog("input", "rumble: %s", !motors ? "the haptics failed to start" : motors.count == 2 ? "left and right grips" : "whole controller");
        if (!motors) {
            again = CACurrentMediaTime() + 3, tries++;
            return;
        }
        tries = 0;
        [all setObject:motors forKey:controller];
    }
    // The game asks for speeds. How strong Core Haptics' intensity feels grows about with its square.
    const auto level = [scale](int speed) { return std::sqrt(std::min(1.f, float(speed) / 255 * scale)); };
    const float large = level(want >> 8), small = level(want & 0xFF);
    if (motors.count == 2) [motors[0] setLevel:large], [motors[1] setLevel:small];
    else [motors[0] setLevel:std::max(large, small)];
}

void HeatSetRumble(float value) {
    {
        std::lock_guard hold(lock);
        strength = value;
    }
    dispatch_async(dispatch_get_main_queue(), ^{ Rumble(); }); // what runs now too
}

void HeatStartController(void) {
    console::controller = [] {
        std::lock_guard hold(lock);
        if (owner == kGame) return now;
        Controller idle;
        idle.connected = now.connected;
        return idle;
    };
    console::rumble = [](uint8_t large, uint8_t small) {
        std::lock_guard hold(lock);
        const uint16_t want = uint16_t(large << 8 | small);
        if (want == wanted) return;
        wanted = want;
        if (queued) return;
        queued = true;
        dispatch_async(dispatch_get_main_queue(), ^{ Rumble(); });
    };
    HeatGivePadsToApp(NO);
    for (GCController *controller in GCController.controllers) Watch(controller);
    static bool connected = false; // to what follows, once
    if (std::exchange(connected, true)) return;
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    [center addObserverForName:GCControllerDidConnectNotification object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note) { Watch(note.object); }];
    [center addObserverForName:GCControllerDidDisconnectNotification object:nil queue:NSOperationQueue.mainQueue
                    usingBlock:^(NSNotification *note) {
        HeatLog("input", "controller gone");
        dispatch_async(Queue(), ^{ Read(); });
    }];
}

void HeatStopController(void) {
    HeatGivePadsToApp(YES);
    for (GCController *controller in GCController.controllers) controller.extendedGamepad.valueChangedHandler = nil;
    if (console::rumble) console::rumble(0, 0);
}
