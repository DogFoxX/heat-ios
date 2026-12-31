#import "Overlay.h"
#import "Store.h"
#import "Theme.h"
#include "../runtime/video/screen.h"
#include <mach/mach.h>
#include <os/proc.h>
#include <sys/resource.h>

UIColor *HeatOverGame(CGFloat opacity) { return [HeatBackground() colorWithAlphaComponent:opacity]; }

#pragma mark - Frame time graph

static const CFTimeInterval kGraphSeconds = 15;
enum { kGraphSamples = 64 }; // two a second

// The frame time over the last 15 seconds. The scale grows to the largest (at least 16.7 ms), and a gap
// of more than a second breaks the line.
@interface HeatGraph : UIView
- (void)add:(double)ms at:(CFTimeInterval)time;
@end

@implementation HeatGraph {
    struct { CFTimeInterval at; double ms; } _samples[kGraphSamples];
    NSUInteger _count;
}

- (void)add:(double)ms at:(CFTimeInterval)time {
    NSUInteger old = 0;
    while (old < _count && (time - _samples[old].at > kGraphSeconds || _count - old >= kGraphSamples)) old++;
    _count -= old;
    memmove(_samples, _samples + old, _count * sizeof _samples[0]);
    _samples[_count].at = time;
    _samples[_count++].ms = ms;
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect {
    const CGFloat width = self.bounds.size.width, height = self.bounds.size.height;
    UIBezierPath *grid = [UIBezierPath bezierPath];
    for (int i = 0; i < 3; i++) {
        const CGFloat y = 1 + (height - 2) * i / 2;
        [grid moveToPoint:CGPointMake(0, y)];
        [grid addLineToPoint:CGPointMake(width, y)];
    }
    [[UIColor colorWithWhite:1 alpha:0.18] setStroke];
    [grid stroke];
    if (!_count) return;
    double most = 16.7;
    for (NSUInteger i = 0; i < _count; i++) most = MAX(most, _samples[i].ms);
    UIBezierPath *line = [UIBezierPath bezierPath];
    const CFTimeInterval end = _samples[_count - 1].at;
    CFTimeInterval last = 0;
    for (NSUInteger i = 0; i < _count; i++) {
        const CFTimeInterval at = _samples[i].at;
        if (_samples[i].ms <= 0) {
            last = 0;
            continue;
        }
        const CGPoint p = CGPointMake(width * (1 - (end - at) / kGraphSeconds), height - 1 - (height - 2) * _samples[i].ms / most);
        if (last > 0 && at - last <= 1) [line addLineToPoint:p];
        else [line moveToPoint:p];
        last = at;
    }
    line.lineWidth = 2;
    [HeatAccent() setStroke];
    [line stroke];
}
@end

#pragma mark - What is measured

// iOS gives no temperature, only these four states.
static NSString *Temperature(UIColor **color) {
    switch (NSProcessInfo.processInfo.thermalState) {
        case NSProcessInfoThermalStateNominal: *color = [UIColor colorWithRed:0xAE / 255.0 green:0xB4 / 255.0 blue:0x05 / 255.0 alpha:1]; return @"Normal";
        case NSProcessInfoThermalStateFair: *color = [UIColor colorWithRed:1 green:0.84 blue:0.25 alpha:1]; return @"Warm";
        case NSProcessInfoThermalStateSerious:
            *color = [UIColor colorWithRed:1 green:0.55 blue:0.15 alpha:1];
            return @"Hot (Throttling)";
        case NSProcessInfoThermalStateCritical: *color = [UIColor colorWithRed:1 green:0.27 blue:0.23 alpha:1]; return @"Critical";
    }
    return @"—";
}

static NSString *Memory(void) {
    task_vm_info_data_t info = {0};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return @"—";
    const double used = (double)info.phys_footprint, limit = used + (double)os_proc_available_memory();
    return [NSString stringWithFormat:@"%.2f/%.2f GB", used / 1073741824, limit / 1073741824];
}

static double ProcessorSeconds(void) {
    struct rusage use;
    if (getrusage(RUSAGE_SELF, &use)) return -1;
    return use.ru_utime.tv_sec + use.ru_stime.tv_sec + (use.ru_utime.tv_usec + use.ru_stime.tv_usec) / 1e6;
}

#pragma mark - The overlay

static const CGFloat kPoint = 2.0 / 3; // the design's pixels to points
enum { kStamps = 256 };                // frames in a second, more than any display shows

static UILabel *Label(CGFloat size, UIFontWeight weight, UIColor *color, NSTextAlignment alignment, NSString *text) {
    UILabel *label = [UILabel new];
    label.font = [UIFont monospacedSystemFontOfSize:size * kPoint weight:weight];
    label.textColor = color;
    label.textAlignment = alignment;
    label.text = text;
    return label;
}

@implementation HeatOverlay {
    __weak UIView *_host;
    UILabel *_counter; // or:
    UIView *_panel;
    UILabel *_hint;
    NSArray<NSString *> *_keys; // the rows of text, from the top
    NSMutableArray<UILabel *> *_names, *_values;
    UILabel *_fps;
    NSMutableArray<UILabel *> *_rangeNames, *_rangeValues; // Min, Max, Avg
    UILabel *_timeName, *_timeValue; // over the graph
    HeatGraph *_graph;
    NSString *_drawn, *_upscaled; // sizes; nil: upscaling is off
    NSTimer *_timer;
    NSArray<NSLayoutConstraint *> *_counterPlace, *_cornerPlace; // now, and with no gear in its corner
    BOOL _besideGear, _right, _dragged;
    CGPoint _wanted; // where it was dragged to; what shows is kept on the screen
    CGPoint _grab;
    CFTimeInterval _stamps[kStamps]; // when frames were shown, a ring
    NSUInteger _shown;
    CFTimeInterval _last;
    double _lastProcessor;
    HeatScreenStats _lastStats;
    double _least, _most; // frames a second since it came up
}

- (instancetype)initInView:(UIView *)host below:(UIView *)below {
    if (!(self = [super init])) return nil;
    _host = host;
    _lastProcessor = -1;
    _right = [HeatSetting(HeatOverlayCornerSetting) isEqualToString:@"right"];
    UIView *made = nil;
    if (![HeatSetting(HeatOverlaySetting) isEqualToString:@"off"]) made = [self makePanel];
    else if (HeatSettingIsOn(HeatFpsCounterSetting)) made = [self makeCounter];
    if (!made) return self;
    [self applyBackgroundOpacity];
    if (below.superview == host) [host insertSubview:made belowSubview:below];
    else [host addSubview:made];
    if (_counter) {
        UILayoutGuide *safe = host.safeAreaLayoutGuide;
        _counterPlace = _cornerPlace = @[
            [_counter.topAnchor constraintEqualToAnchor:safe.topAnchor constant:8],
            _right ? [_counter.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-8]
                   : [_counter.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:8],
        ];
        [NSLayoutConstraint activateConstraints:_counterPlace];
        [_counter.widthAnchor constraintEqualToConstant:64].active = YES;
        [_counter.heightAnchor constraintEqualToConstant:22].active = YES;
    }
    [self update];
    __weak HeatOverlay *me = self;
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *timer) { [me update]; }];
    return self;
}

- (UIView *)makeCounter {
    _counter = [UILabel new];
    _counter.font = [UIFont monospacedDigitSystemFontOfSize:12 weight:UIFontWeightSemibold];
    _counter.textColor = UIColor.whiteColor;
    _counter.textAlignment = NSTextAlignmentCenter;
    _counter.layer.cornerRadius = 6;
    _counter.clipsToBounds = YES;
    _counter.translatesAutoresizingMaskIntoConstraints = NO;
    return _counter;
}

- (UILabel *)add:(UILabel *)label {
    [_panel addSubview:label];
    return label;
}

- (UIView *)makePanel {
    UIColor *white = UIColor.whiteColor;
    const BOOL graph = HeatOverlayShows(@"Frame Time Graph"), time = HeatOverlayShows(@"Frame Time");
    NSMutableArray<NSString *> *keys = [NSMutableArray array];
    for (NSString *metric in @[@"Internal Resolution", @"MetalFX Upscaling", @"RAM Usage", @"Temperature", @"GPU Time", @"CPU Usage"]) {
        if (HeatOverlayShows(metric)) [keys addObject:metric];
        if ([metric isEqualToString:@"Temperature"] && time && !graph) [keys addObject:@"Frame Time"];
    }
    _keys = keys;
    [self readSizes];
    _panel = [UIView new];
    _panel.layer.cornerRadius = 12 * kPoint;
    _panel.clipsToBounds = YES;
    _names = [NSMutableArray array];
    _values = [NSMutableArray array];
    for (NSString *key in _keys) {
        [_names addObject:[self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentLeft, key)]];
        [_values addObject:[self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentRight, nil)]];
    }
    if (HeatOverlayShows(@"FPS Counter")) {
        _fps = [self add:Label(18, UIFontWeightSemibold, HeatAccent(), NSTextAlignmentLeft, nil)];
        _rangeNames = [NSMutableArray array];
        _rangeValues = [NSMutableArray array];
        for (NSString *name in @[@"Min", @"Max", @"Avg"]) {
            [_rangeNames addObject:[self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentLeft, name)]];
            [_rangeValues addObject:[self add:Label(11, UIFontWeightRegular, HeatAccent(), NSTextAlignmentLeft, nil)]];
        }
    }
    if (time && graph) {
        _timeName = [self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentLeft, @"Frame Time")];
        _timeValue = [self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentRight, nil)];
    }
    if (graph) {
        _graph = [HeatGraph new];
        _graph.backgroundColor = UIColor.clearColor;
        [_panel addSubview:_graph];
    }
    _hint = [self add:Label(11, UIFontWeightRegular, white, NSTextAlignmentCenter, @"Hold to drag")];
    UILongPressGestureRecognizer *hold = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(drag:)];
    hold.minimumPressDuration = 0.5;
    [_panel addGestureRecognizer:hold];
    double x, y;
    if (sscanf(HeatSetting(HeatOverlayPlaceSetting).UTF8String, "%lf %lf", &x, &y) == 2 && isfinite(x) && isfinite(y)) {
        _dragged = YES;
        _wanted = CGPointMake(x, y);
    }
    return _panel;
}

- (void)setClearOf:(UIView *)gear {
    _clearOf = gear;
    [self placeCounter];
}

// The gear is in the corner the overlay starts in.
- (BOOL)besideGear { return !_right && _clearOf && !CGRectIsEmpty(_clearOf.frame); }

- (void)placeCounter {
    if (!_counter || _clearOf.superview != _counter.superview || _besideGear == [self besideGear]) return;
    _besideGear = !_besideGear;
    [NSLayoutConstraint deactivateConstraints:_counterPlace];
    _counterPlace = !_besideGear ? _cornerPlace : @[
        [_counter.leadingAnchor constraintEqualToAnchor:_clearOf.trailingAnchor constant:8],
        [_counter.centerYAnchor constraintEqualToAnchor:_clearOf.centerYAnchor],
    ];
    [NSLayoutConstraint activateConstraints:_counterPlace];
}

- (void)readSizes {
    _drawn = HeatSizeAtScale(HeatDrawnScale());
    _upscaled = HeatUpscales() ? HeatSizeAtScale(HeatRenderScale()) : nil;
}

- (void)applyBackgroundOpacity {
    _panel.backgroundColor = _counter.backgroundColor = HeatOverGame(HeatSetting(HeatOverlayOpacitySetting).doubleValue / 100);
}

static CGPoint OnScreen(CGPoint p, CGSize size, CGSize screen) {
    return CGPointMake(MIN(MAX(p.x, 0), MAX(0, screen.width - size.width)), MIN(MAX(p.y, 0), MAX(0, screen.height - size.height)));
}

- (void)drag:(UILongPressGestureRecognizer *)hold {
    const CGPoint finger = [hold locationInView:_host];
    CGRect frame = _panel.frame;
    if (hold.state == UIGestureRecognizerStateBegan) {
        _grab = CGPointMake(finger.x - frame.origin.x, finger.y - frame.origin.y);
        _dragged = YES;
        _wanted = frame.origin;
        [[[UIImpactFeedbackGenerator alloc] initWithStyle:UIImpactFeedbackStyleLight] impactOccurred];
        return;
    }
    frame.origin = _wanted = OnScreen(CGPointMake(finger.x - _grab.x, finger.y - _grab.y), frame.size, _host.bounds.size);
    _panel.frame = frame;
    if (hold.state == UIGestureRecognizerStateEnded || hold.state == UIGestureRecognizerStateCancelled)
        HeatSetSetting(HeatOverlayPlaceSetting, [NSString stringWithFormat:@"%.0f %.0f", _wanted.x, _wanted.y]);
}

- (void)frameShown { _stamps[_shown++ % kStamps] = CACurrentMediaTime(); }

- (void)update {
    const CFTimeInterval now = CACurrentMediaTime();
    // The frames of the last second, and the time from the first of them to the last.
    NSUInteger frames = 0;
    while (frames < MIN(_shown, kStamps) && now - _stamps[(_shown - 1 - frames) % kStamps] <= 1) frames++;
    const double ms = frames < 2 ? 0 : (_stamps[(_shown - 1) % kStamps] - _stamps[(_shown - frames) % kStamps]) * 1000 / (double)(frames - 1);
    _counter.text = [NSString stringWithFormat:@"%lu FPS", (unsigned long)frames];
    [self placeCounter];
    if (!_panel) return;

    if (frames > 1) {
        _least = _most > 0 ? MIN(_least, frames) : frames;
        _most = MAX(_most, frames);
    }
    const double elapsed = now - _last, processor = ProcessorSeconds();
    const HeatScreenStats stats = HeatScreenNow();
    const uint64_t shown = stats.frames - _lastStats.frames;
    NSString *use = @"—", *graphics = @"—", *average = @"—";
    if (_last > 0 && elapsed > 0) {
        const double cores = MAX(1, NSProcessInfo.processInfo.activeProcessorCount); // 100 %: all of them
        if (_lastProcessor >= 0 && processor >= _lastProcessor)
            use = [NSString stringWithFormat:@"%.0f%%", MIN(100, 100 * (processor - _lastProcessor) / elapsed / cores)];
        if (shown) graphics = [NSString stringWithFormat:@"%.2f ms", (double)(stats.graphics_us - _lastStats.graphics_us) / 1000 / (double)shown];
        average = [NSString stringWithFormat:@"%.1f", (double)shown / elapsed];
    }
    _last = now;
    _lastProcessor = processor;
    _lastStats = stats;

    NSString *time = ms > 0 ? [NSString stringWithFormat:@"%.2f ms", ms] : @"—";
    for (NSUInteger i = 0; i < _keys.count; i++) {
        NSString *key = _keys[i];
        UILabel *value = _values[i];
        if ([key isEqualToString:@"Internal Resolution"]) {
            // As the game draws it now; the setting's until its first picture.
            value.text = stats.width ? [NSString stringWithFormat:@"%u×%u", stats.width, stats.height] : _drawn;
        } else if ([key isEqualToString:@"MetalFX Upscaling"]) {
            value.text = !_upscaled ? @"Disabled" : stats.upscaling_failed ? @"Unavailable" : _upscaled;
        } else if ([key isEqualToString:@"RAM Usage"]) {
            value.text = Memory();
        } else if ([key isEqualToString:@"Temperature"]) {
            UIColor *color = UIColor.whiteColor;
            value.text = Temperature(&color);
            value.textColor = color;
        } else {
            value.text = [key isEqualToString:@"GPU Time"] ? graphics : [key isEqualToString:@"CPU Usage"] ? use : time;
        }
    }
    _fps.text = [NSString stringWithFormat:@"%lu FPS", (unsigned long)frames];
    _rangeValues[0].text = _most > 0 ? [NSString stringWithFormat:@"%.0f", _least] : @"—";
    _rangeValues[1].text = _most > 0 ? [NSString stringWithFormat:@"%.0f", _most] : @"—";
    _rangeValues[2].text = average;
    _timeValue.text = time;
    [_graph add:ms at:now];
    [self layOut];
}

// In the design's pixels: 330 wide with 15 at the edges, rows of 16, the FPS block 42 and the graph 56.
- (void)layOut {
    const CGFloat edge = 15 * kPoint, width = 330 * kPoint, row = 16 * kPoint, inner = width - 2 * edge;
    CGFloat y = edge;
    for (NSUInteger i = 0; i < _keys.count; i++, y += row) _names[i].frame = _values[i].frame = CGRectMake(edge, y, inner, row);
    if (_fps) {
        _fps.frame = CGRectMake(edge, y, 90 * kPoint, 42 * kPoint);
        for (NSUInteger i = 0; i < 3; i++) {
            const CGFloat x = (108 + 30 * (CGFloat)i) * kPoint, wide = (i < 2 ? 30 : 60) * kPoint;
            _rangeNames[i].frame = CGRectMake(x, y + kPoint, wide, row);
            _rangeValues[i].frame = CGRectMake(x, y + 20 * kPoint, wide, row);
        }
        y += 42 * kPoint;
    }
    if (_timeName) {
        _timeName.frame = _timeValue.frame = CGRectMake(edge, y, inner, row);
        y += row;
    }
    if (_graph) {
        _graph.frame = CGRectMake(edge, y, inner, 56 * kPoint);
        y += 56 * kPoint;
    }
    y += edge;
    _hint.frame = CGRectMake(edge, y, inner, row);
    CGRect frame = {.size = CGSizeMake(width, y + row + edge)};
    const CGSize screen = _host.bounds.size;
    const UIEdgeInsets safe = _host.safeAreaInsets;
    if (_dragged) {
        frame.origin = OnScreen(_wanted, frame.size, screen);
    } else {
        frame.origin = CGPointMake(_right ? screen.width - safe.right - 8 - width : safe.left + 8, safe.top + 8);
        if ([self besideGear]) frame.origin.x = MAX(frame.origin.x, CGRectGetMaxX(_clearOf.frame) + 8);
    }
    _panel.frame = frame;
}

- (void)stop {
    [_timer invalidate];
    _timer = nil;
    [_panel removeFromSuperview];
    [_counter removeFromSuperview];
}
@end
