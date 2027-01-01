#import "Settings.h"
#import "Fold.h"
#import "Alert.h"
#import "Boot.h"
#import "GameFiles.h"
#import "Import.h"
#import "AppLog.h"
#import "PadNav.h"
#import "Remap.h"
#import "Rows.h"
#import "Sheet.h"
#import "Store.h"
#import "Theme.h"
#import <GameController/GameController.h>
#include "../runtime/core/log.h"
#include "../runtime/gpu/prebuild.h"

typedef NS_ENUM(NSInteger, HeatTab) { kDisplay, kPerformance, kGame, kControls, kCheats, kSystem };

// The pages side by side: they follow the finger and snap to the nearest. A drag that starts on a
// button, switch or dropdown still pages; one on a slider stays the slider's.
@interface HeatPager : UIScrollView
@property(nonatomic) NSInteger page; // the one to stay on when the width changes
@property(nonatomic, copy) void (^resized)(void);
- (void)slideTo:(NSInteger)page;
@end

@implementation HeatPager {
    CGFloat _width;
    BOOL _hold; // since it got another width: nothing has moved it on purpose yet
}

- (void)slideTo:(NSInteger)page {
    _page = page;
    _hold = NO;
    [self setContentOffset:CGPointMake(page * self.bounds.size.width, 0) animated:YES];
}

// Turning the phone changes the width, and the offset that was right for the old one is between two
// pages then. It is put right here, and each time until it is moved again: iOS moves it too while it turns.
- (void)layoutSubviews {
    [super layoutSubviews];
    const CGFloat width = self.bounds.size.width;
    if (width <= 0) return;
    if (width != _width) {
        _width = width;
        _hold = YES;
        if (self.resized) self.resized();
    } else if (self.tracking || self.dragging || self.decelerating) {
        _hold = NO;
    }
    const CGFloat x = _page * width;
    if (_hold && fabs(self.contentOffset.x - x) > 0.5) self.contentOffset = CGPointMake(x, 0);
}

- (BOOL)touchesShouldCancelInContentView:(UIView *)view {
    for (UIView *v = view; v && v != self; v = v.superview)
        if ([v isKindOfClass:UISlider.class]) return NO;
    return YES;
}
@end

@interface HeatSettings () <UIScrollViewDelegate>
@end

@implementation HeatSettings {
    UIStackView *_tabs;
    UIScrollView *_tabScroll;
    NSArray<UIView *> *_tabKeys; // LB and RB, at the tabs' ends while a controller is connected
    HeatPager *_pager;
    NSArray<UIScrollView *> *_pages; // one for each tab, scrolling up and down
    BOOL _dlcOpen;
    UILabel *_padName; // in Controls
}

static NSInteger g_tab; // it opens at the tab that was open last

- (instancetype)init {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = @"Settings";
        HeatGlassSheet(self);
    }
    return self;
}

- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    if (self.beingDismissed && _closed) _closed();
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HeatGlassBackdrop(self);
    __weak HeatSettings *me = self;
    UIView *close = HeatSheetHeader(self, @[HeatSheetHeaderButton(nil, @"Defaults", HeatPadX, @"Defaults",
                                                                  ^{ [me askForDefaults]; })]);
    NSArray<NSString *> *names = @[@"Display", @"Performance", @"Game", @"Controls", @"Cheats", @"System"];

    _tabs = [UIStackView new];
    _tabs.spacing = 6;
    _tabs.padSkip = YES; // a controller has LB and RB for them
    for (NSString *name in names) {
        UIButton *tab = HeatButton(name, NO);
        tab.tag = (NSInteger)_tabs.arrangedSubviews.count;
        [tab addTarget:self action:@selector(tabTapped:) forControlEvents:UIControlEventTouchUpInside];
        [_tabs addArrangedSubview:tab];
    }
    _tabScroll = [UIScrollView new];
    _tabScroll.showsHorizontalScrollIndicator = NO;
    _tabScroll.alwaysBounceHorizontal = YES;
    [_tabScroll addSubview:_tabs];
    _tabKeys = @[[self tabKey:HeatPadLB label:@"Previous tab" by:-1], [self tabKey:HeatPadRB label:@"Next tab" by:1]];
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[_tabKeys[0], _tabScroll, _tabKeys[1]]];

    _pager = [HeatPager new];
    _pager.pagingEnabled = YES;
    _pager.showsHorizontalScrollIndicator = NO;
    _pager.alwaysBounceHorizontal = YES;
    _pager.directionalLockEnabled = YES;
    _pager.delegate = self;
    _pager.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever; // its pages do it
    _pager.page = g_tab;
    __weak HeatSettings *weakSelf = self;
    _pager.resized = ^{ // once the tabs have their new width too
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf showTabButton:NO]; });
    };
    NSMutableArray<UIScrollView *> *pages = [NSMutableArray array];
    for (NSUInteger i = 0; i < names.count; i++) {
        UIScrollView *page = [UIScrollView new];
        page.alwaysBounceVertical = YES;
        [pages addObject:page];
    }
    _pages = pages;
    UIStackView *strip = [[UIStackView alloc] initWithArrangedSubviews:_pages];
    [_pager addSubview:strip];

    [self.view addSubview:row];
    [self.view addSubview:_pager];
    for (UIView *view in @[row, _tabs, _pager, strip]) view.translatesAutoresizingMaskIntoConstraints = NO;
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide, *tabs = _tabScroll.contentLayoutGuide,
                  *content = _pager.contentLayoutGuide, *frame = _pager.frameLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [row.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:14],
        [row.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [row.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [_tabScroll.heightAnchor constraintEqualToAnchor:_tabs.heightAnchor],
        [_tabs.topAnchor constraintEqualToAnchor:tabs.topAnchor],
        [_tabs.bottomAnchor constraintEqualToAnchor:tabs.bottomAnchor],
        [_tabs.leadingAnchor constraintEqualToAnchor:tabs.leadingAnchor constant:14],
        [_tabs.trailingAnchor constraintEqualToAnchor:tabs.trailingAnchor constant:-14],
        [_pager.topAnchor constraintEqualToAnchor:row.bottomAnchor constant:12],
        [_pager.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [_pager.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [_pager.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor], // it scrolls under the home indicator
        [strip.topAnchor constraintEqualToAnchor:content.topAnchor],
        [strip.bottomAnchor constraintEqualToAnchor:content.bottomAnchor],
        [strip.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [strip.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [strip.heightAnchor constraintEqualToAnchor:frame.heightAnchor],
    ]];
    for (UIView *page in _pages) [page.widthAnchor constraintEqualToAnchor:frame.widthAnchor].active = YES;

    [self fillDisplay];
    [self fillControls];
    [self fillSystem];
    [self showCurrentTab];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(padChanged) name:HeatPadChanged object:nil];
    for (NSNotificationName name in @[GCControllerDidConnectNotification, GCControllerDidDisconnectNotification, GCControllerDidBecomeCurrentNotification])
        [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(otherPad) name:name object:nil];
}

#pragma mark - The pages

- (void)askForDefaults {
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:@"Reset all settings?"
                                                message:@"Every tab goes back to its defaults. Other profiles keep their Game, Controls and "
                                                         @"Cheats settings. The game, your profiles and their saves stay as they are."];
    [alert add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
    __weak HeatSettings *me = self;
    [alert add:@"Reset" style:UIAlertActionStyleDestructive handler:^{
        HeatResetSettings();
        HeatApplyLogLevel();
        [me change:kDisplay];
        [me change:kControls];
        [me change:kSystem];
    }];
    [self presentViewController:alert.controller animated:YES completion:nil];
}

- (void)askToResetCache {
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:@"Reset cache?"
                                                message:@"Deletes the saved shaders and pipelines. They are built again while you play"];
    [alert add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
    __weak HeatSettings *me = self;
    [alert add:@"Reset" style:UIAlertActionStyleDestructive handler:^{
        NSError *error = nil;
        if (![NSFileManager.defaultManager removeItemAtPath:HeatCacheFolder() error:&error])
            HeatLog("cache", "not reset: %s", error.localizedDescription.UTF8String);
        else HeatLog("cache", "reset");
        [me change:kSystem];
    }];
    [self presentViewController:alert.controller animated:YES completion:nil];
}

- (UIStackView *)emptyPage:(HeatTab)tab {
    UIScrollView *scroll = _pages[(NSUInteger)tab];
    for (UIView *old in scroll.subviews)
        if ([old isKindOfClass:UIStackView.class]) [old removeFromSuperview];
    return HeatPage(scroll);
}

static NSArray<NSString *> *Names(NSArray<NSString *> *values, NSString *(*name)(NSString *)) {
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    for (NSString *value in values) [names addObject:name(value)];
    return names;
}

// The values that the phone has no memory for beside the other settings.
static NSArray<NSString *> *TooMuch(NSString *setting) {
    NSMutableArray<NSString *> *values = [NSMutableArray array];
    for (NSString *value in HeatSettingValues(setting))
        if (!HeatChoiceFits(setting, value)) [values addObject:value];
    return values;
}

static NSString *Capitalized(NSString *value) { return value.capitalizedString; }

// A page again after a change, as its texts and rows depend on it: at once, and laid out at once, so that a
// controller's outline stays where it is. What comes or goes opens or closes smoothly.
- (void)change:(HeatTab)tab {
    UIScrollView *scroll = _pages[(NSUInteger)tab];
    UIStackView *(^content)(void) = ^UIStackView * {
        for (UIView *view in scroll.subviews)
            if ([view isKindOfClass:UIStackView.class]) return (UIStackView *)view;
        return nil;
    };
    UIStackView *was = content();
    if (tab == kDisplay) [self fillDisplay];
    else if (tab == kControls) [self fillControls];
    else [self fillSystem];
    HeatFoldChanges(was, content(), scroll, HeatFlippedNow());
}

- (void)set:(NSString *)setting to:(NSString *)value {
    HeatSetSetting(setting, value);
    [self change:kDisplay];
}

- (void)fillDisplay {
    UIStackView *page = [self emptyPage:kDisplay], *graphics = HeatSection(page, @"Graphics");
    __weak HeatSettings *me = self;
    const BOOL upscales = HeatUpscales();
    const int most = HeatMostRenderScale();
    const BOOL normal_fits = HeatChoiceFits(HeatTextureQualitySetting, @"normal");
    NSString *(^sizeText)(void) = ^{
        if (most == [HeatSettingValues(HeatRenderScaleSetting).lastObject intValue]) return HeatRenderScaleHelp();
        return [HeatRenderScaleHelp() stringByAppendingFormat:@". More than %d%% needs more memory than iOS gives Heat", most];
    };
    UILabel *size = HeatHelp(sizeText()), *drawn = HeatHelp(@"");
    void (^showDrawn)(void) = ^{ drawn.text = [@"Internal resolution: " stringByAppendingString:HeatSizeAtScale(HeatDrawnScale())]; };
    showDrawn();
    [graphics addArrangedSubview:HeatSlider(@"Render Scale", @"#%", 25, most, 5, (int)HeatRenderScale(), size,
                                            ^(int value) {
        HeatMoveSetting(HeatRenderScaleSetting, @(value).stringValue);
        size.text = sizeText();
        showDrawn();
    }, ^(int value) {
        HeatSaveSettings();
        // Whether there is room for all textures may have changed.
        if (HeatChoiceFits(HeatTextureQualitySetting, @"normal") != normal_fits) [me set:HeatRenderScaleSetting to:@(value).stringValue];
    })];
    [graphics addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *textures = HeatSettingValues(HeatTextureQualitySetting);
    [graphics addArrangedSubview:HeatDropdownWithout(TooMuch(HeatTextureQualitySetting), @"Texture Quality", textures,
                                                     Names(textures, HeatTextureQualityName), HeatTextureQuality(),
                                                     HeatTextureQualityHelp(), ^(NSString *value) {
        [me set:HeatTextureQualitySetting to:value];
    })];
    [graphics addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *smooth = HeatSettingValues(HeatAntiAliasingSetting), *filters = HeatSettingValues(HeatAnisotropySetting);
    [graphics addArrangedSubview:HeatDropdown(@"Anti-Aliasing", smooth, Names(smooth, HeatAntiAliasingName),
                                              HeatSetting(HeatAntiAliasingSetting), nil, ^(NSString *value) {
        [me set:HeatAntiAliasingSetting to:value];
    })];
    [graphics addArrangedSubview:HeatDivider()];
    [graphics addArrangedSubview:HeatDropdown(@"Anisotropic Filtering", filters, Names(filters, HeatAnisotropyName),
                                              HeatSetting(HeatAnisotropySetting), nil, ^(NSString *value) {
        [me set:HeatAnisotropySetting to:value];
    })];
    [graphics addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *reflections = HeatSettingValues(HeatReflectionsSetting);
    [graphics addArrangedSubview:HeatDropdown(@"Reflection Quality", reflections, Names(reflections, HeatReflectionsName),
                                              HeatSetting(HeatReflectionsSetting), HeatReflectionsHelp, ^(NSString *value) {
        [me set:HeatReflectionsSetting to:value];
    })];
    [graphics addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *details = HeatSettingValues(HeatGeometrySetting);
    [graphics addArrangedSubview:HeatDropdown(@"Geometry Detail", details, Names(details, HeatGeometryName),
                                              HeatSetting(HeatGeometrySetting), HeatGeometryHelp, ^(NSString *value) {
        [me set:HeatGeometrySetting to:value];
    })];

    UIStackView *upscaling = HeatSection(page, @"Upscaling");
    UIView *enable = HeatToggle(@"MetalFX Upscaling", @"Draws the game at a lower resolution and upscales it to the Render Scale's. "
                                @"Native draws at the full resolution, so it increases battery usage and heat", upscales, ^(BOOL on) {
        [me set:HeatUpscalingSetting to:on ? @"on" : @"off"];
    });
    if (!HeatCanUpscale()) HeatGreyOut(enable);
    [upscaling addArrangedSubview:enable];
    [upscaling addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *targets = HeatSettingValues(HeatUpscalingTargetSetting);
    HeatMenuButton *target = HeatDropdownWithout(TooMuch(HeatUpscalingTargetSetting), @"Upscaling Target", targets, Names(targets, HeatUpscalingTargetName),
                                          HeatSetting(HeatUpscalingTargetSetting), nil, ^(NSString *value) {
        [me set:HeatUpscalingTargetSetting to:value];
    });
    if (upscales) [target addHelp:drawn];
    else HeatGreyOut(target);
    [upscaling addArrangedSubview:target];

    UIStackView *frames = HeatSection(page, @"Frame Rate");
    UIView *(^toggle)(NSString *, NSString *, NSString *) = ^(NSString *title, NSString *help, NSString *setting) {
        return HeatToggle(title, help, HeatSettingIsOn(setting), ^(BOOL on) { [me set:setting to:on ? @"on" : @"off"]; });
    };
    NSArray<NSString *> *rates = HeatSettingValues(HeatFrameRateSetting);
    [frames addArrangedSubview:HeatDropdown(@"Frame Rate Limit", rates, rates, HeatSetting(HeatFrameRateSetting), nil, ^(NSString *value) {
        [me set:HeatFrameRateSetting to:value];
    })];
    [frames addArrangedSubview:HeatDivider()];
    UIView *match = toggle(@"Match Screen Refresh Rate", @"Sets the device's screen refresh rate to match the Frame Rate Limit. "
                           @"Only on devices with a 120Hz screen", HeatMatchRefreshSetting);
    if (!HeatCanMatchRefresh()) HeatGreyOut(match);
    [frames addArrangedSubview:match];
    [frames addArrangedSubview:HeatDivider()];
    [frames addArrangedSubview:toggle(@"Frame Buffer", @"Adds one frame of latency to the display to smooth out frames", HeatFrameBufferSetting)];
    if (HeatSettingIsOn(HeatFrameBufferSetting))
        [frames addArrangedSubview:toggle(@"Triple Buffer", @"Queues a second frame: absorbs slow frames, adds another frame of latency",
                                          HeatTripleBufferSetting)];
    [frames addArrangedSubview:HeatDivider()];
    [frames addArrangedSubview:toggle(@"Hold frames when late", @"A late frame waits for the next frame slot, keeping an even pace; the frame "
                                      @"before it stays on screen a little longer", HeatHoldFramesSetting)];

    UIStackView *stats = HeatSection(page, @"Stats Overlay");
    NSString *overlay = HeatSetting(HeatOverlaySetting);
    const BOOL counter = HeatSettingIsOn(HeatFpsCounterSetting), over = ![overlay isEqualToString:@"off"];
    // The overlay shows the FPS itself: the switch then only keeps what it is.
    UIView *fps = HeatToggle(@"Show FPS Counter", nil, counter, ^(BOOL on) { [me set:HeatFpsCounterSetting to:on ? @"on" : @"off"]; });
    if (over) HeatGreyOut(fps);
    [stats addArrangedSubview:fps];
    if (counter || over)
        [stats addArrangedSubview:HeatDropdown(@"Position", @[@"left", @"right"], @[@"Left", @"Right"],
                                               HeatSetting(HeatOverlayCornerSetting), nil, ^(NSString *value) {
            HeatSetSetting(HeatOverlayPlaceSetting, @""); // dragged elsewhere before: it goes there now
            [me set:HeatOverlayCornerSetting to:value];
        })];
    [stats addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *modes = HeatSettingValues(HeatOverlaySetting);
    [stats addArrangedSubview:HeatDropdown(@"Performance Overlay", modes, Names(modes, Capitalized), overlay, nil,
                                           ^(NSString *value) { [me set:HeatOverlaySetting to:value]; })];
    if ([overlay isEqualToString:@"custom"])
        for (NSString *metric in HeatOverlayMetrics())
            [stats addArrangedSubview:HeatToggle(metric, nil, HeatOverlayShows(metric), ^(BOOL on) {
                NSMutableArray<NSString *> *hidden = [NSMutableArray array];
                for (NSString *each in HeatOverlayMetrics())
                    if ([each isEqualToString:metric] ? !on : !HeatOverlayShows(each)) [hidden addObject:each];
                HeatSetSetting(HeatHiddenMetricsSetting, [hidden componentsJoinedByString:@","]);
            })];
    [stats addArrangedSubview:HeatDivider()];
    [stats addArrangedSubview:HeatSlider(@"Background Opacity", @"#%", 5, 100, 5, HeatSetting(HeatOverlayOpacitySetting).intValue, nil,
                                         ^(int value) { HeatMoveSetting(HeatOverlayOpacitySetting, @(value).stringValue); },
                                         ^(int value) { HeatSaveSettings(); })];
}

static NSString *SizeText(uint64_t bytes) {
    return [NSByteCountFormatter stringFromByteCount:(long long)bytes countStyle:NSByteCountFormatterCountStyleFile];
}

// A name and its value in one line, the value in the accent colour.
static UILabel *Fact(NSString *name, NSString *value) {
    UILabel *label = HeatBody(@"");
    NSMutableAttributedString *text = [[NSMutableAttributedString alloc]
        initWithString:[name stringByAppendingString:@" "] attributes:@{NSFontAttributeName: [UIFont systemFontOfSize:16]}];
    [text appendAttributedString:[[NSAttributedString alloc] initWithString:value attributes:@{
        NSFontAttributeName: [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold], NSForegroundColorAttributeName: HeatAccent()}]];
    label.attributedText = text;
    return label;
}

- (void)showPadName {
    NSString *name = HeatPadName();
    _padName.attributedText = name ? Fact(@"Connected:", name).attributedText
                                   : [[NSAttributedString alloc] initWithString:@"Connected: None" attributes:@{NSFontAttributeName: [UIFont systemFontOfSize:16]}];
}

- (void)fillControls {
    UIStackView *page = [self emptyPage:kControls], *controller = HeatSection(page, @"Controller");
    __weak HeatSettings *me = self;
    _padName = HeatBody(@"");
    [self showPadName];
    [controller addArrangedSubview:_padName];
    [controller addArrangedSubview:HeatDivider()];
    [controller addArrangedSubview:HeatOpenRow(@"Remap Controls", @"Choose the button for each driving control", ^{
        if (!me.presentedViewController) [me presentViewController:HeatRemapSheet(nil) animated:YES completion:nil];
    })];
    [controller addArrangedSubview:HeatDivider()];
    const BOOL rumble = HeatSettingIsOn(HeatRumbleSetting);
    [controller addArrangedSubview:HeatToggle(@"Rumble", nil, rumble, ^(BOOL on) {
        HeatSetSetting(HeatRumbleSetting, on ? @"on" : @"off");
        [me change:kControls];
    })];
    if (rumble) [controller addArrangedSubview:HeatRumbleSlider(nil)];
    [controller addArrangedSubview:HeatDivider()];
    NSArray<NSString *> *zones = HeatSettingValues(HeatLeftDeadzoneSetting);
    for (NSString *setting in @[HeatLeftDeadzoneSetting, HeatRightDeadzoneSetting]) {
        NSString *title = setting == HeatLeftDeadzoneSetting ? @"Left stick deadzone" : @"Right stick deadzone";
        [controller addArrangedSubview:HeatDropdown(title, zones, Names(zones, HeatDeadzoneName), HeatSetting(setting), nil,
                                                    ^(NSString *value) { HeatSetSetting(setting, value); })];
    }
}

static UIStackView *Pair(UIView *over, UIView *under) {
    UIStackView *pair = [[UIStackView alloc] initWithArrangedSubviews:@[over, under]];
    pair.axis = UILayoutConstraintAxisVertical;
    pair.spacing = 2;
    return pair;
}

- (UIView *)chooser:(NSString *)title of:(HeatPkgKind)kind help:(NSString *)help {
    __weak HeatSettings *me = self;
    return Pair(HeatLink(title, ^(UIButton *button) { HeatImportPkg(me, kind, ^{ [me change:kSystem]; }); }), HeatHelp(help));
}

- (void)fillFiles:(UIStackView *)page {
    HeatGameFiles *files = [HeatGameFiles found];
    UIStackView *game = HeatSection(page, @"Game PKG");
    if (files.game) {
        [game addArrangedSubview:Pair(Fact(@"Loaded PKG:", files.game.name), HeatHelp([@"CUSA15081, " stringByAppendingString:SizeText(files.game.bytes)]))];
    } else {
        [game addArrangedSubview:HeatBody(@"No PKG loaded")];
        [game addArrangedSubview:HeatHelp(@"Put the game's PKG in the Heat folder in Files, or choose it below.")];
    }
    for (HeatPkg *pkg in files.ignored)
        if (pkg.kind != HeatPkgDlc) [game addArrangedSubview:HeatHelp([NSString stringWithFormat:@"Ignored %@: %@", pkg.name, pkg.problem])];
    [game addArrangedSubview:[self chooser:@"Choose PKG from Files" of:HeatPkgGame help:@"Accepts the .pkg of the USA version, CUSA15081"]];

    UIStackView *update = HeatSection(page, @"Update 1.07 (Required)");
    if (files.update) {
        [update addArrangedSubview:Pair(Fact(@"Found update:", files.update.name), HeatHelp(@"Applied when the game starts"))];
    } else {
        [update addArrangedSubview:HeatBody(@"Found update: None")];
        [update addArrangedSubview:HeatHelp(@"The game needs update 1.07 to run")];
    }
    [update addArrangedSubview:[self chooser:@"Choose Update from Files" of:HeatPkgUpdate help:@"Accepts the .pkg of update 1.07"]];

    [self fillDlc:HeatSection(page, @"DLC") files:files];
}

// How many were found, and a list of all of them that opens and closes from that line.
- (void)fillDlc:(UIStackView *)section files:(HeatGameFiles *)files {
    NSArray<HeatDlc *> *all = HeatAllDlc();
    NSUInteger count = 0;
    for (HeatDlc *dlc in all) count += [files hasDlc:dlc];
    __weak HeatSettings *me = self;
    UIButton *found = HeatLink([NSString stringWithFormat:@"Found %lu/%lu DLCs", (unsigned long)count, (unsigned long)all.count], ^(UIButton *button) {
        HeatSettings *settings = me;
        if (!settings) return;
        settings->_dlcOpen = !settings->_dlcOpen;
        [settings change:kSystem];
    });
    [found setTitleColor:HeatAccent() forState:UIControlStateNormal];
    found.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
    UIImage *arrow = [UIImage systemImageNamed:_dlcOpen ? @"chevron.down" : @"chevron.right"
                             withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:12 weight:UIImageSymbolWeightSemibold]];
    [found setImage:[arrow imageWithTintColor:HeatAccent() renderingMode:UIImageRenderingModeAlwaysOriginal] forState:UIControlStateNormal];
    found.semanticContentAttribute = UISemanticContentAttributeForceRightToLeft; // the arrow after the text
    found.contentHorizontalAlignment = UIControlContentHorizontalAlignmentTrailing; // so this is the left side
    found.accessibilityValue = _dlcOpen ? @"Expanded" : @"Collapsed";
    [section addArrangedSubview:found];
    if (_dlcOpen) {
        UIStackView *list = [UIStackView new];
        list.axis = UILayoutConstraintAxisVertical;
        list.spacing = 8;
        list.layoutMargins = UIEdgeInsetsMake(0, 12, 0, 0);
        list.layoutMarginsRelativeArrangement = YES;
        for (HeatDlc *dlc in all) {
            const BOOL have = [files hasDlc:dlc];
            UILabel *name = HeatBody(dlc.name);
            name.textColor = have ? HeatAccent() : [UIColor colorWithWhite:1 alpha:0.4];
            name.accessibilityValue = have ? @"Found" : @"Not found";
            [list addArrangedSubview:name];
        }
        [section addArrangedSubview:list];
    }
    for (HeatPkg *pkg in files.ignored)
        if (pkg.kind == HeatPkgDlc) [section addArrangedSubview:HeatHelp([NSString stringWithFormat:@"Ignored %@: %@", pkg.name, pkg.problem])];
    [section addArrangedSubview:[self chooser:@"Choose DLC from Files" of:HeatPkgDlc help:@"Accepts one or more .pkg files, or .zip files with one or more DLCs"]];
}

static uint64_t BytesIn(NSString *folder) {
    NSFileManager *files = NSFileManager.defaultManager;
    uint64_t bytes = 0;
    for (NSString *name in [files enumeratorAtPath:folder])
        bytes += [files attributesOfItemAtPath:[folder stringByAppendingPathComponent:name] error:nil].fileSize;
    return bytes;
}

- (void)fillSystem {
    UIStackView *page = [self emptyPage:kSystem];
    __weak HeatSettings *me = self;
    [self fillFiles:page];

    UIStackView *cache = HeatSection(page, @"Cache");
    [cache addArrangedSubview:Fact(@"Cache size:", [NSString stringWithFormat:@"%.1f MB", (double)BytesIn(HeatCacheFolder()) / (1024.0 * 1024.0)])];
    NSString *list = [HeatCacheFolder() stringByAppendingPathComponent:@"pipelines.bin"];
    [cache addArrangedSubview:Fact(@"Pipelines:", @(HeatCountPipelines(list.fileSystemRepresentation)).stringValue)];
    UIButton *reset = HeatLink(@"Reset cache", ^(UIButton *button) { [me askToResetCache]; });
    reset.enabled = [NSFileManager.defaultManager fileExistsAtPath:HeatCacheFolder()];
    [cache addArrangedSubview:reset];

    UIStackView *logging = HeatSection(page, @"Logging");
    NSString *level = HeatSetting(HeatLogLevelSetting);
    NSDictionary<NSString *, NSString *> *help = @{
        @"off": @"Nothing is logged. The last log stays",
        @"normal": @"The game's start, crashes, settings and the device: enough to look into a problem",
        @"debug": @"Increases battery usage and heat",
    };
    [logging addArrangedSubview:HeatDropdown(@"Log Level", @[@"off", @"normal", @"debug"], @[@"Off", @"Normal", @"Debug"], level,
                                             help[level], ^(NSString *value) {
        HeatSetSetting(HeatLogLevelSetting, value);
        HeatApplyLogLevel();
        [me change:kSystem];
    })];
    [logging addArrangedSubview:HeatDivider()];
    UIButton *open = HeatLink(@"Open Latest Log", ^(UIButton *button) { [me openLog:button]; });
    open.enabled = ![level isEqualToString:@"off"];
    [logging addArrangedSubview:open];
}

// In the Files app, or if that doesn't take it, to share.
- (void)openLog:(UIButton *)button {
    HeatLogFlush();
    NSURL *log = HeatLogFile();
    NSURL *files = [NSURL URLWithString:[@"shareddocuments://" stringByAppendingString:
        [log.path stringByAddingPercentEncodingWithAllowedCharacters:NSCharacterSet.URLPathAllowedCharacterSet]]];
    [UIApplication.sharedApplication openURL:files options:@{} completionHandler:^(BOOL opened) {
        if (opened) return;
        UIActivityViewController *share = [[UIActivityViewController alloc] initWithActivityItems:@[log] applicationActivities:nil];
        share.popoverPresentationController.sourceView = button;
        [self presentViewController:share animated:YES completion:nil];
    }];
}

#pragma mark - The tabs

- (UIButton *)tabKey:(HeatPadKey)key label:(NSString *)label by:(NSInteger)by {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeCustom];
    __weak UIButton *weakButton = button;
    HeatPadKeepIcon(button, ^{
        for (NSNumber *state in @[@(UIControlStateNormal), @(UIControlStateHighlighted)]) // it doesn't change when pressed
            [weakButton setImage:HeatPadIcon(key, 24) forState:state.unsignedIntegerValue];
    });
    button.accessibilityLabel = label;
    button.padKey = key;
    button.padSkip = YES;
    button.hidden = !HeatPadConnected();
    [button.widthAnchor constraintEqualToConstant:48].active = YES;
    __weak HeatSettings *weakSelf = self;
    [button addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf selectTab:g_tab + by]; }]
        forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (void)padChanged {
    for (UIView *key in _tabKeys) key.hidden = !HeatPadConnected();
}

- (void)otherPad {
    dispatch_async(dispatch_get_main_queue(), ^{ [self showPadName]; });
}

- (void)tabTapped:(UIButton *)tab { [self selectTab:tab.tag]; }

- (void)selectTab:(NSInteger)tab {
    if (tab < 0 || tab >= (NSInteger)_pages.count) return;
    [self setCurrentTab:tab];
    [_pager slideTo:tab];
}

- (void)setCurrentTab:(NSInteger)tab {
    if (tab == g_tab) return;
    g_tab = _pager.page = tab;
    [self showCurrentTab];
    [self showTabButton:YES];
}

- (void)showCurrentTab {
    for (NSInteger i = 0; i < (NSInteger)_pages.count; i++) {
        HeatStyleChoice(_tabs.arrangedSubviews[(NSUInteger)i], i == g_tab);
        _pages[(NSUInteger)i].padSkip = i != g_tab; // a controller stays on the page shown
    }
}

- (void)showTabButton:(BOOL)animated {
    UIView *tab = _tabs.arrangedSubviews[(NSUInteger)g_tab];
    [_tabScroll scrollRectToVisible:CGRectInset([tab convertRect:tab.bounds toView:_tabScroll], -14, 0) animated:animated];
}

// While dragging: the tab whose page covers most of the screen is the current one.
- (void)scrollViewDidScroll:(UIScrollView *)scroll {
    if (!_pager.dragging && !_pager.decelerating) return; // a tap's animation already set it
    const CGFloat width = _pager.bounds.size.width;
    if (width <= 0) return;
    const NSInteger page = lround(_pager.contentOffset.x / width);
    [self setCurrentTab:MIN(MAX(page, 0), (NSInteger)_pages.count - 1)];
}
@end
