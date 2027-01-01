#import "GameMenu.h"
#import "Boot.h"
#import "Overlay.h"
#import "Rows.h"
#import "Store.h"
#import "Theme.h"

static const CGFloat kGear = 40, kGearDimmed = 0.4;

UIView *HeatMessageBox(UIView *content, UIEdgeInsets margins, CGFloat opacity) {
    UIView *box = [UIView new];
    box.backgroundColor = HeatOverGame(opacity);
    box.layer.cornerRadius = 14;
    box.clipsToBounds = YES;
    box.translatesAutoresizingMaskIntoConstraints = content.translatesAutoresizingMaskIntoConstraints = NO;
    [box addSubview:content];
    [NSLayoutConstraint activateConstraints:@[
        [content.topAnchor constraintEqualToAnchor:box.topAnchor constant:margins.top],
        [content.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-margins.bottom],
        [content.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:margins.left],
        [content.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-margins.right],
    ]];
    return box;
}

// A drag that starts on a row scrolls; one on a slider is the slider's.
@interface HeatMenuScroll : UIScrollView
@end
@implementation HeatMenuScroll
- (BOOL)touchesShouldCancelInContentView:(UIView *)view {
    for (UIView *v = view; v && v != self; v = v.superview)
        if ([v isKindOfClass:UISlider.class]) return NO;
    return YES;
}
@end

static UIImageView *Symbol(NSString *name, CGFloat size, CGFloat alpha) {
    UIImageView *view = [[UIImageView alloc] initWithImage:[UIImage systemImageNamed:name withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:size weight:UIImageSymbolWeightSemibold]]];
    view.tintColor = [UIColor colorWithWhite:1 alpha:alpha];
    return view;
}

typedef NS_ENUM(NSInteger, Mark) { kNoMark, kTicked, kOpens, kBack };

// Overlay: the performance overlay's modes, and between "off" and them the counter on its own.
static NSArray<NSString *> *OverlayNames(void) { return @[@"Off", @"FPS Counter", @"Minimal", @"Detailed", @"Custom"]; }
static NSArray<NSString *> *OverlayModes(void) { return @[@"off", @"off", @"minimal", @"detailed", @"custom"]; }
static NSUInteger OverlayNow(void) {
    NSString *mode = HeatSetting(HeatOverlaySetting);
    if ([mode isEqualToString:@"off"]) return HeatSettingIsOn(HeatFpsCounterSetting) ? 1 : 0;
    return [OverlayModes() indexOfObject:mode];
}

@implementation HeatGameMenu {
    __weak UIView *_host;
    void (^_apply)(NSString *);
    UIButton *_gear;
    UIView *_outside; // closes the menu when tapped
    UIView *_panel;
    UIScrollView *_scroll;
    UIStackView *_rows;
    NSString *_page; // nil: the first one
}

- (instancetype)initInView:(UIView *)host apply:(void (^)(NSString *))apply {
    if (!(self = [super init])) return nil;
    _host = host;
    _apply = apply;
    _gear = [UIButton buttonWithType:UIButtonTypeSystem];
    [_gear setImage:[UIImage systemImageNamed:@"gearshape.fill" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:18 weight:UIImageSymbolWeightRegular]] forState:UIControlStateNormal];
    _gear.tintColor = UIColor.whiteColor;
    _gear.backgroundColor = HeatOverGame(1);
    _gear.layer.cornerRadius = kGear / 2;
    _gear.clipsToBounds = YES;
    _gear.accessibilityLabel = @"Menu";
    _gear.hidden = YES;
    _gear.translatesAutoresizingMaskIntoConstraints = NO;
    __weak HeatGameMenu *me = self;
    [_gear addAction:[UIAction actionWithHandler:^(UIAction *action) { [me toggle]; }] forControlEvents:UIControlEventTouchUpInside];
    [host addSubview:_gear];
    [NSLayoutConstraint activateConstraints:@[
        [_gear.leadingAnchor constraintEqualToAnchor:host.safeAreaLayoutGuide.leadingAnchor constant:12],
        [_gear.topAnchor constraintEqualToAnchor:host.topAnchor constant:10],
        [_gear.widthAnchor constraintEqualToConstant:kGear],
        [_gear.heightAnchor constraintEqualToConstant:kGear],
    ]];
    return self;
}

- (UIView *)gear { return _gear; }

- (void)setAvailable:(BOOL)available {
    _available = available;
    _gear.hidden = !available;
    if (!available) [self close];
}

- (void)setDimmed:(BOOL)dimmed {
    _dimmed = dimmed;
    [self fadeGear];
}

- (void)fadeGear {
    const CGFloat alpha = _dimmed && !_panel ? kGearDimmed : 1;
    UIView *gear = _gear;
    [UIView animateWithDuration:0.3 delay:0 options:UIViewAnimationOptionAllowUserInteraction animations:^{ gear.alpha = alpha; }
                     completion:nil];
}

- (void)toggle {
    if (_panel) [self close];
    else [self open];
}

- (void)open {
    UIView *host = _host;
    if (!host || _panel) return;
    HeatReportGame(@"the in-game menu opens");
    _page = nil;
    _outside = [[UIView alloc] initWithFrame:host.bounds];
    _outside.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [_outside addGestureRecognizer:[[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(close)]];
    [host insertSubview:_outside belowSubview:_gear];
    UIView *panel = _panel = [UIView new];
    panel.backgroundColor = HeatOverGame(1);
    panel.layer.cornerRadius = 20;
    panel.clipsToBounds = YES;
    _scroll = [HeatMenuScroll new];
    _scroll.delaysContentTouches = NO;
    _scroll.directionalLockEnabled = YES;
    _scroll.showsHorizontalScrollIndicator = NO;
    _scroll.indicatorStyle = UIScrollViewIndicatorStyleWhite;
    _rows = [UIStackView new];
    _rows.axis = UILayoutConstraintAxisVertical;
    [_scroll addSubview:_rows];
    [panel addSubview:_scroll];
    [host addSubview:panel];
    for (UIView *view in @[panel, _scroll, _rows]) view.translatesAutoresizingMaskIntoConstraints = NO;
    // As wide as its rows need and no wider; half the screen high on every page.
    NSLayoutConstraint *narrow = [panel.widthAnchor constraintEqualToConstant:0];
    narrow.priority = UILayoutPriorityDefaultLow - 50;
    UILayoutGuide *content = _scroll.contentLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [panel.leadingAnchor constraintEqualToAnchor:_gear.trailingAnchor constant:8],
        [panel.topAnchor constraintEqualToAnchor:_gear.topAnchor],
        [panel.widthAnchor constraintGreaterThanOrEqualToConstant:320],
        [panel.trailingAnchor constraintLessThanOrEqualToAnchor:host.safeAreaLayoutGuide.trailingAnchor constant:-12],
        [panel.heightAnchor constraintEqualToAnchor:host.heightAnchor multiplier:0.5],
        narrow,
        [_scroll.topAnchor constraintEqualToAnchor:panel.topAnchor constant:8],
        [_scroll.bottomAnchor constraintEqualToAnchor:panel.bottomAnchor constant:-8],
        [_scroll.leadingAnchor constraintEqualToAnchor:panel.leadingAnchor],
        [_scroll.trailingAnchor constraintEqualToAnchor:panel.trailingAnchor],
        [_rows.topAnchor constraintEqualToAnchor:content.topAnchor],
        [_rows.bottomAnchor constraintEqualToAnchor:content.bottomAnchor],
        [_rows.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [_rows.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [_rows.widthAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.widthAnchor],
    ]];
    [self build];
    [self fadeGear];
    panel.alpha = 0;
    panel.transform = CGAffineTransformMakeScale(0.92, 0.92);
    [UIView animateWithDuration:0.18 animations:^{
        panel.alpha = 1;
        panel.transform = CGAffineTransformIdentity;
    }];
}

- (void)close {
    [_outside removeFromSuperview];
    UIView *panel = _panel;
    _outside = _panel = _rows = nil;
    _scroll = nil;
    if (!panel) return;
    [self fadeGear];
    [UIView animateWithDuration:0.15 animations:^{ panel.alpha = 0; } completion:^(BOOL done) { [panel removeFromSuperview]; }];
}

- (void)go:(NSString *)page {
    _page = page;
    [self build];
    [_panel.superview layoutIfNeeded]; // it has the new page's width at once
    [_scroll setContentOffset:CGPointZero animated:NO];
}

#pragma mark - Rows

- (UILabel *)add:(NSString *)title detail:(NSString *)detail mark:(Mark)mark enabled:(BOOL)enabled action:(void (^)(void))action {
    UIControl *row = [UIControl new];
    row.enabled = enabled;
    row.alpha = enabled ? 1 : 0.4;
    row.isAccessibilityElement = YES;
    row.accessibilityLabel = title;
    row.accessibilityValue = detail;
    row.accessibilityTraits = UIAccessibilityTraitButton | (mark == kTicked ? UIAccessibilityTraitSelected : 0);
    // In front of every title there is room for a tick, so that they line up.
    UIView *slot = [UIView new];
    UIImageView *sign = Symbol(mark == kBack ? @"chevron.left" : @"checkmark", 13, 1);
    sign.hidden = mark != kBack && mark != kTicked;
    sign.translatesAutoresizingMaskIntoConstraints = NO;
    [slot addSubview:sign];
    [NSLayoutConstraint activateConstraints:@[
        [slot.widthAnchor constraintEqualToConstant:18], [slot.heightAnchor constraintEqualToConstant:20],
        [sign.leadingAnchor constraintEqualToAnchor:slot.leadingAnchor], [sign.centerYAnchor constraintEqualToAnchor:slot.centerYAnchor],
    ]];
    UILabel *name = HeatBody(title);
    name.font = [UIFont systemFontOfSize:14 weight:mark == kBack ? UIFontWeightSemibold : UIFontWeightRegular];
    [name setContentHuggingPriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];
    UIStackView *line = [[UIStackView alloc] initWithArrangedSubviews:@[slot, name]];
    if (detail) {
        UILabel *value = HeatBody(detail);
        value.font = [UIFont systemFontOfSize:13];
        value.textColor = [UIColor colorWithWhite:1 alpha:0.75];
        [line addArrangedSubview:value];
    }
    if (mark == kOpens) [line addArrangedSubview:Symbol(@"chevron.right", 11, 0.75)];
    for (NSUInteger i = 2; i < line.arrangedSubviews.count; i++)
        [line.arrangedSubviews[i] setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    line.alignment = UIStackViewAlignmentCenter;
    line.spacing = 8;
    line.userInteractionEnabled = NO;
    line.translatesAutoresizingMaskIntoConstraints = NO;
    [row addSubview:line];
    [NSLayoutConstraint activateConstraints:@[
        [row.heightAnchor constraintGreaterThanOrEqualToConstant:38],
        [line.leadingAnchor constraintEqualToAnchor:row.leadingAnchor constant:14],
        [line.trailingAnchor constraintEqualToAnchor:row.trailingAnchor constant:-14],
        [line.topAnchor constraintEqualToAnchor:row.topAnchor constant:9],
        [line.bottomAnchor constraintEqualToAnchor:row.bottomAnchor constant:-9],
    ]];
    [row addAction:[UIAction actionWithHandler:^(UIAction *a) { action(); }] forControlEvents:UIControlEventTouchUpInside];
    [_rows addArrangedSubview:row];
    return name;
}

- (void)addInset:(UIView *)view {
    UIStackView *inset = [[UIStackView alloc] initWithArrangedSubviews:@[view]];
    inset.layoutMarginsRelativeArrangement = YES;
    inset.layoutMargins = UIEdgeInsetsMake(4, 14, 4, 14);
    [_rows addArrangedSubview:inset];
}

- (void)divider {
    UIView *line = [UIView new];
    line.backgroundColor = [UIColor colorWithWhite:1 alpha:0.15];
    [line.heightAnchor constraintEqualToConstant:1 / UIScreen.mainScreen.scale].active = YES;
    [self addInset:line];
}

- (void)back:(NSString *)title { [self back:title to:nil]; }

// `page`: the one it is in; nil: the first.
- (void)back:(NSString *)title to:(NSString *)page {
    __weak HeatGameMenu *me = self;
    [self add:title detail:nil mark:kBack enabled:YES action:^{ [me go:page]; }];
}

// Saved, applied, and the page again with the new choice.
- (void)set:(NSString *)setting to:(NSString *)value apply:(NSString *)what {
    HeatSetSetting(setting, value);
    _apply(what);
    [self build];
}

#pragma mark - The pages

- (void)build {
    for (UIView *view in _rows.arrangedSubviews) [view removeFromSuperview];
    __weak HeatGameMenu *me = self;
    if ([_page isEqualToString:@"overlay"]) [self buildOverlay];
    else if ([_page isEqualToString:@"upscaling"]) [self buildUpscaling];
    else if ([_page isEqualToString:@"graphics"]) [self buildGraphics];
    else if ([_page isEqualToString:HeatGraphicsPresetSetting]) [self buildPreset];
    else if ([_page isEqualToString:HeatTextureQualitySetting]) [self buildTextures];
    else if ([_page isEqualToString:@"frames"]) [self buildFrameRate];
    else if ([_page isEqualToString:@"buffer"]) [self buildFrameBuffer];
    else if ([_page isEqualToString:@"controls"]) {
        [self back:@"Controls"];
        [self add:@"Controller" detail:nil mark:kOpens enabled:YES action:^{ [me go:@"controller"]; }];
    }
    else if ([_page isEqualToString:@"controller"]) [self buildController];
    else if ([_page isEqualToString:@"leftZone"]) [self buildDeadzone:@"Left stick deadzone" of:HeatLeftDeadzoneSetting];
    else if ([_page isEqualToString:@"rightZone"]) [self buildDeadzone:@"Right stick deadzone" of:HeatRightDeadzoneSetting];
    else if ([HeatPresetSettings() containsObject:_page] || [_page isEqualToString:HeatDepthOfFieldSetting]) [self buildChoice:_page];
    else {
        [self add:@"Graphics" detail:nil mark:kOpens enabled:YES action:^{ [me go:@"graphics"]; }];
        [self divider];
        NSString *target = HeatUpscales() ? HeatUpscalingTargetName(HeatSetting(HeatUpscalingTargetSetting)) : @"Off";
        [self add:@"Upscaling" detail:target mark:kOpens enabled:HeatCanUpscale() action:^{ [me go:@"upscaling"]; }];
        [self divider];
        [self add:@"Overlay" detail:OverlayNames()[OverlayNow()] mark:kOpens enabled:YES action:^{ [me go:@"overlay"]; }];
        [self divider];
        [self add:@"Controls" detail:nil mark:kOpens enabled:YES action:^{ [me go:@"controls"]; }];
        [self divider];
        void (^apply)(NSString *) = _apply;
        UILabel *quit = [self add:@"Quit Game" detail:nil mark:kNoMark enabled:YES action:^{
            [me close];
            apply(@"quit"); // asks first
        }];
        quit.textColor = UIColor.systemRedColor;
        quit.font = [UIFont systemFontOfSize:14 weight:UIFontWeightSemibold];
    }
}

- (void)buildOverlay {
    [self back:@"Overlay"];
    void (^apply)(NSString *) = _apply;
    [self addInset:HeatSlider(@"Background Opacity", @"#%", 5, 100, 5, HeatSetting(HeatOverlayOpacitySetting).intValue, nil,
                              ^(int value) {
        HeatMoveSetting(HeatOverlayOpacitySetting, @(value).stringValue);
        apply(@"opacity");
    }, ^(int value) { HeatSaveSettings(); })];
    [self divider];
    __weak HeatGameMenu *me = self;
    const NSUInteger now = OverlayNow();
    [OverlayNames() enumerateObjectsUsingBlock:^(NSString *name, NSUInteger i, BOOL *stop) {
        [self add:name detail:nil mark:i == now ? kTicked : kNoMark enabled:YES action:^{
            if (i < 2) HeatSetSetting(HeatFpsCounterSetting, i ? @"on" : @"off"); // the others leave the Display tab's switch alone
            [me set:HeatOverlaySetting to:OverlayModes()[i] apply:@"overlay"];
        }];
    }];
}

// As the Controls tab's Controller.
- (void)buildController {
    [self back:@"Controller" to:@"controls"];
    __weak HeatGameMenu *me = self;
    void (^apply)(NSString *) = _apply;
    [self add:@"Remap Controls" detail:nil mark:kOpens enabled:YES action:^{
        [me close];
        apply(@"remap");
    }];
    [self add:@"Rumble" toggles:HeatRumbleSetting enabled:YES apply:@"rumble"];
    if (HeatSettingIsOn(HeatRumbleSetting)) [self addInset:HeatRumbleSlider(^{ apply(@"rumble"); })];
    [self add:@"Left stick deadzone" detail:HeatDeadzoneName(HeatSetting(HeatLeftDeadzoneSetting)) mark:kOpens enabled:YES
       action:^{ [me go:@"leftZone"]; }];
    [self add:@"Right stick deadzone" detail:HeatDeadzoneName(HeatSetting(HeatRightDeadzoneSetting)) mark:kOpens enabled:YES
       action:^{ [me go:@"rightZone"]; }];
}

- (void)buildDeadzone:(NSString *)title of:(NSString *)setting {
    [self back:title to:@"controller"];
    __weak HeatGameMenu *me = self;
    for (NSString *zone in HeatSettingValues(setting))
        [self add:HeatDeadzoneName(zone) detail:nil mark:[zone isEqualToString:HeatSetting(setting)] ? kTicked : kNoMark enabled:YES action:^{
            [me set:setting to:zone apply:@"deadzones"];
        }];
}

- (void)buildGraphics {
    [self back:@"Graphics"];
    __weak HeatGameMenu *me = self;
    [self add:@"Frame Rate" detail:HeatSetting(HeatFrameRateSetting) mark:kOpens enabled:YES action:^{ [me go:@"frames"]; }];
    void (^opens)(NSString *) = ^(NSString *setting) {
        NSString *now = [setting isEqualToString:HeatTextureQualitySetting] ? HeatTextureQuality() : HeatSetting(setting);
        [me add:HeatGraphicsTitle(setting) detail:HeatGraphicsName(setting, now) mark:kOpens enabled:YES action:^{ [me go:setting]; }];
    };
    NSString *preset = HeatSetting(HeatGraphicsPresetSetting);
    [self add:@"Graphics Preset" detail:HeatPresetName(preset) mark:kOpens enabled:YES action:^{ [me go:HeatGraphicsPresetSetting]; }];
    if ([preset isEqualToString:@"custom"])
        for (NSString *setting in HeatPresetSettings()) opens(setting);
    [self add:@"Motion Blur" toggles:HeatMotionBlurSetting enabled:YES apply:HeatMotionBlurSetting];
    opens(HeatDepthOfFieldSetting);
}

- (void)buildPreset {
    [self back:@"Graphics Preset" to:@"graphics"];
    __weak HeatGameMenu *me = self;
    for (NSString *value in HeatSettingValues(HeatGraphicsPresetSetting))
        [self add:HeatPresetName(value) detail:nil mark:[value isEqualToString:HeatSetting(HeatGraphicsPresetSetting)] ? kTicked : kNoMark enabled:YES
           action:^{ [me set:HeatGraphicsPresetSetting to:value apply:HeatGraphicsPresetSetting]; }];
}

// The game makes room for them at its start. Only such a setting has a help text in this menu.
- (void)buildTextures {
    [self back:@"Texture Quality" to:@"graphics"];
    __weak HeatGameMenu *me = self;
    for (NSString *value in HeatSettingValues(HeatTextureQualitySetting)) {
        const BOOL fits = HeatChoiceFits(HeatTextureQualitySetting, value);
        [self add:HeatGraphicsName(HeatTextureQualitySetting, value) detail:fits ? nil : @"Needs more memory"
             mark:[value isEqualToString:HeatTextureQuality()] ? kTicked : kNoMark enabled:fits action:^{
            [me set:HeatTextureQualitySetting to:value apply:HeatTextureQualitySetting];
        }];
    }
    [self addInset:HeatHelp(@"Requires a game restart")];
}

// A page of Graphics with one setting's values.
- (void)buildChoice:(NSString *)setting {
    [self back:HeatGraphicsTitle(setting) to:@"graphics"];
    __weak HeatGameMenu *me = self;
    for (NSString *value in HeatSettingValues(setting))
        [self add:HeatGraphicsName(setting, value) detail:nil mark:[value isEqualToString:HeatSetting(setting)] ? kTicked : kNoMark enabled:YES action:^{
            [me set:setting to:value apply:setting];
        }];
}

// A row that turns a setting on and off.
- (void)add:(NSString *)title toggles:(NSString *)setting enabled:(BOOL)enabled apply:(NSString *)what {
    __weak HeatGameMenu *me = self;
    const BOOL on = HeatSettingIsOn(setting);
    [self add:title detail:nil mark:on && enabled ? kTicked : kNoMark enabled:enabled action:^{
        [me set:setting to:on ? @"off" : @"on" apply:what];
    }];
}

- (void)buildFrameRate {
    [self back:@"Frame Rate" to:@"graphics"];
    __weak HeatGameMenu *me = self;
    for (NSString *rate in HeatSettingValues(HeatFrameRateSetting))
        [self add:rate detail:nil mark:[rate isEqualToString:HeatSetting(HeatFrameRateSetting)] ? kTicked : kNoMark enabled:YES action:^{
            [me set:HeatFrameRateSetting to:rate apply:@"refresh"];
        }];
    [self divider];
    [self add:@"Match Refresh Rate" toggles:HeatMatchRefreshSetting enabled:HeatCanMatchRefresh() apply:@"refresh"];
    [self add:@"Frame Buffer" detail:!HeatSettingIsOn(HeatFrameBufferSetting) ? @"Off" : HeatSettingIsOn(HeatTripleBufferSetting) ? @"Triple" : @"On"
         mark:kOpens enabled:YES action:^{ [me go:@"buffer"]; }];
    [self add:@"Hold Frames" toggles:HeatHoldFramesSetting enabled:YES apply:@"pacing"];
}

- (void)buildFrameBuffer {
    [self back:@"Frame Buffer" to:@"frames"];
    [self add:@"Enable" toggles:HeatFrameBufferSetting enabled:YES apply:@"pacing"];
    [self add:@"Triple Buffer" toggles:HeatTripleBufferSetting enabled:HeatSettingIsOn(HeatFrameBufferSetting) apply:@"pacing"];
}

- (void)buildUpscaling {
    [self back:@"Upscaling"];
    __weak HeatGameMenu *me = self;
    const BOOL on = HeatUpscales();
    [self add:@"Enable" detail:nil mark:on ? kTicked : kNoMark enabled:YES action:^{
        [me set:HeatUpscalingSetting to:on ? @"off" : @"on" apply:@"upscaling"];
    }];
    [self divider];
    NSString *now = HeatSetting(HeatUpscalingTargetSetting);
    for (NSString *target in HeatSettingValues(HeatUpscalingTargetSetting))
        [self add:HeatUpscalingTargetName(target) detail:nil mark:[target isEqualToString:now] ? kTicked : kNoMark
          enabled:on && HeatChoiceFits(HeatUpscalingTargetSetting, target) action:^{
            [me set:HeatUpscalingTargetSetting to:target apply:@"upscaling"];
        }];
}
@end
