#import "Game.h"
#import "Alert.h"
#import "Boot.h"
#import "Controller.h"
#import "GameMenu.h"
#import "Icon.h"
#import "Overlay.h"
#import "PadNav.h"
#import "PlayHistory.h"
#import "Remap.h"
#import "Store.h"
#import "Theme.h"
#include "../runtime/core/log.h"
#include "../runtime/core/session.h"
#include "../runtime/game/game.h"
#include "../runtime/video/screen.h"
#import <GameController/GameController.h>

static const CFTimeInterval kFade = 0.5, kStartMessage = 3, kHoldToQuit = 3, kGearBright = 5;
static const CGFloat kWarningOpacity = 0.6;

// "Hold [View] + [Menu] to quit the game", with the connected controller's icons.
static NSAttributedString *HoldToQuit(void) {
    UIFont *font = [UIFont systemFontOfSize:17];
    NSDictionary *look = @{NSFontAttributeName: font, NSForegroundColorAttributeName: UIColor.whiteColor};
    NSMutableAttributedString *text = [NSMutableAttributedString new];
    for (id part in @[@"Hold ", @(HeatPadKeyView), @" + ", @(HeatPadKeyMenu), @" to quit the game"]) {
        if ([part isKindOfClass:NSString.class]) {
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:part attributes:look]];
            continue;
        }
        UIImage *glyph = HeatPadIcon([part integerValue], font.pointSize * 1.15);
        if (!glyph) {
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:HeatPadTitle([part integerValue]) attributes:look]];
            continue;
        }
        NSTextAttachment *icon = [NSTextAttachment new];
        icon.image = glyph;
        const CGSize size = icon.image.size;
        icon.bounds = CGRectMake(0, (font.capHeight - size.height) / 2, size.width, size.height); // in the middle of the capitals
        [text appendAttributedString:[NSAttributedString attributedStringWithAttachment:icon]];
    }
    return text;
}

static BOOL QuitIsHeld(void) {
    for (GCController *c in GCController.controllers)
        if (c.extendedGamepad.buttonOptions.isPressed && c.extendedGamepad.buttonMenu.isPressed) return YES;
    return NO;
}

static UILabel *Line(NSString *text) {
    UILabel *label = HeatBody(text);
    label.font = [UIFont preferredFontForTextStyle:UIFontTextStyleSubheadline];
    label.textAlignment = NSTextAlignmentCenter;
    return label;
}

static UIProgressView *Bar(void) {
    UIProgressView *bar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    bar.progressTintColor = HeatAccent();
    bar.trackTintColor = [UIColor colorWithWhite:1 alpha:0.2];
    return bar;
}

static UIStackView *Under(NSArray<UIView *> *views, CGFloat spacing) {
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = spacing;
    return stack;
}

@implementation HeatGame {
    HeatOverlay *_overlay;
    HeatGameMenu *_menu;
    CADisplayLink *_link;
    uint64_t _frames; // the last of the game's frames that was counted
    UIView *_start; // black, over the game until its first picture
    UIView *_load;  // on it first: the load screen
    UIView *_startContent; // and then the start message
    BOOL _startLeaves; // it fades out
    void (^_startGame)(void);
    UILabel *_loadText;
    UIProgressView *_loadBar;
    CFTimeInterval _startedAt;
    UIStackView *_notes; // the messages at the top
    UIView *_quitNotice, *_quitAsk, *_kept, *_heat;
    UIProgressView *_quitBar;
    CFTimeInterval _heldSince;
    BOOL _heatDismissed;
    UIViewController *_question; // what the game asks, with buttons
    UIView *_message;            // or without
    HeatPadNav *_pad;            // for a question, and for Remap Controls
    UIViewController *_remap;
    id<NSObject> _heatChanges;
    BOOL _quitting;
}

- (void)applyScale {
    HeatGameSetScale(HeatDrawnScale());
    HeatScreenSetUpscaling(HeatUpscales(), HeatRenderScale());
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = UIColor.blackColor;
    HeatStartTextures();
    [self applyScale];
    HeatApplyAntiAliasing();
    HeatApplyAnisotropy();
    HeatApplyReflections();
    HeatApplyGeometry();
    // On the PS4 its job threads own their cores. Here each look for work costs power, and the renderer its core.
    HeatGameSetJobWait(20);
    HeatApplyPacing();
    HeatApplyControls();
    HeatApplyRumble();
    HeatApplyDeadzones();
    HeatPadKeepIcon(self, ^{ HeatApplyButtonIcons(); });
    UIView *screen = HeatScreenView();
    screen.hidden = NO;
    screen.frame = self.view.bounds;
    screen.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:screen];
    __weak HeatGame *me = self;
    _overlay = [[HeatOverlay alloc] initInView:self.view below:nil];
    _menu = [[HeatGameMenu alloc] initInView:self.view apply:^(NSString *what) { [me apply:what]; }];
    _overlay.clearOf = _menu.gear;
    _start = [[UIView alloc] initWithFrame:self.view.bounds]; // it takes the touches too
    _start.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _start.backgroundColor = UIColor.blackColor;
    [self.view addSubview:_start];
    _notes = Under(@[], 8);
    _notes.alignment = UIStackViewAlignmentCenter;
    _notes.translatesAutoresizingMaskIntoConstraints = NO;
    [self.view addSubview:_notes];
    [NSLayoutConstraint activateConstraints:@[
        [_notes.topAnchor constraintEqualToAnchor:self.view.safeAreaLayoutGuide.topAnchor constant:12],
        [_notes.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
        [_notes.widthAnchor constraintLessThanOrEqualToAnchor:self.view.safeAreaLayoutGuide.widthAnchor constant:-24],
    ]];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (_link) return;
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick:)];
    [self applyRefresh];
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    __weak HeatGame *me = self;
    _heatChanges = [NSNotificationCenter.defaultCenter addObserverForName:NSProcessInfoThermalStateDidChangeNotification object:nil
                                                                    queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *note) { [me checkHeat]; }];
    [self checkHeat];
    HeatBootScreen *screen = [HeatBootScreen new];
    screen.building = ^(uint32_t done, uint32_t all) { [me built:done of:all]; };
    screen.built = ^(void (^start)(void)) { [me showStartMessage:start]; };
    screen.say = ^(NSString *text, BOOL stays) { [me say:text stays:stays]; };
    screen.ask = ^(HeatQuestion *question) { [me ask:question]; };
    screen.ended = ^{ [me quit]; };
    HeatBoot(screen);
}

// The screen may refresh as slowly as is asked for here.
- (void)applyRefresh {
    const float rate = HeatSetting(HeatFrameRateSetting).floatValue;
    _link.preferredFrameRateRange = HeatMatchesRefresh() ? CAFrameRateRangeMake(rate, rate, rate) : CAFrameRateRangeMake(rate, 60, 60);
}

- (void)tick:(CADisplayLink *)link {
    HeatScreenRefreshed(link.timestamp, link.duration);
    const uint64_t frames = HeatScreenNow().frames;
    for (uint64_t n = MIN(frames - _frames, 4); n; n--) [_overlay frameShown];
    _frames = frames;
    if (_startContent && !_startLeaves && link.timestamp - _startedAt >= kFade + kStartMessage) [self hideStartMessage];
    if (_start && frames) [self showGame];

    if (QuitIsHeld() && !_remap) {
        if (!_quitNotice) {
            _heldSince = link.timestamp;
            [self showQuitNotice];
        }
        const CFTimeInterval held = link.timestamp - _heldSince;
        [_quitBar setProgress:(float)MIN(held / kHoldToQuit, 1) animated:NO];
        if (held >= kHoldToQuit) [self quit];
    } else if (_quitNotice) {
        [_quitNotice removeFromSuperview];
        _quitNotice = nil;
    }
}

// The in-game menu changed a setting.
- (void)apply:(NSString *)what {
    HeatLog("app", "in-game menu: %s", what.UTF8String);
    if ([what isEqualToString:@"quit"]) {
        [self askToQuit];
    } else if ([what isEqualToString:@"opacity"]) {
        [_overlay applyBackgroundOpacity];
    } else if ([what isEqualToString:@"overlay"]) {
        [_overlay stop];
        _overlay = [[HeatOverlay alloc] initInView:self.view below:_menu.gear];
        _overlay.clearOf = _menu.gear;
    } else if ([what isEqualToString:@"upscaling"]) {
        [self applyScale];
        [_overlay readSizes];
    } else if ([what isEqualToString:@"refresh"]) {
        [self applyRefresh];
    } else if ([what isEqualToString:@"pacing"]) {
        HeatApplyPacing();
    } else if ([what isEqualToString:HeatAntiAliasingSetting]) {
        HeatApplyAntiAliasing();
    } else if ([what isEqualToString:HeatAnisotropySetting]) {
        HeatApplyAnisotropy();
    } else if ([what isEqualToString:HeatGeometrySetting]) {
        HeatApplyGeometry();
    } else if ([what isEqualToString:HeatReflectionsSetting]) {
        HeatApplyReflections();
    } else if ([what isEqualToString:@"remap"]) {
        [self showRemap];
    } else if ([what isEqualToString:@"rumble"]) {
        HeatApplyRumble();
    } else if ([what isEqualToString:@"deadzones"]) {
        HeatApplyDeadzones();
    }
}

// The launcher's sheet, over the game, which runs on. Meanwhile the controller is the app's.
- (void)showRemap {
    if (_quitting || self.presentedViewController) return;
    __weak HeatGame *me = self;
    _remap = HeatRemapSheet(^{ [me remapClosed]; });
    [self takePad];
    [self presentViewController:_remap animated:YES completion:nil];
}

- (void)remapClosed {
    _remap = nil;
    if (!_question) [self givePadBack];
}

- (void)takePad {
    HeatGivePadsToApp(YES);
    if (!_pad) _pad = [[HeatPadNav alloc] initWithRoot:self];
    [_pad start];
}

- (void)givePadBack {
    [_pad stop];
    HeatGivePadsToApp(NO);
}

#pragma mark - The load screen and the start message

// "Building #/# pipelines" and a bar, as in ProStreet.
- (void)showLoadScreen {
    _loadText = Line(@"");
    _loadText.font = [UIFont monospacedDigitSystemFontOfSize:_loadText.font.pointSize weight:UIFontWeightRegular];
    _loadBar = Bar();
    _load = HeatMessageBox(Under(@[_loadText, _loadBar], 8), UIEdgeInsetsMake(10, 16, 12, 16), 1);
    _load.userInteractionEnabled = NO;
    [_start addSubview:_load];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [_load.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [_load.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
        [_load.widthAnchor constraintGreaterThanOrEqualToConstant:260],
    ]];
}

- (void)built:(uint32_t)done of:(uint32_t)all {
    if (!_load) [self showLoadScreen];
    _loadText.text = [NSString stringWithFormat:@"Building %u/%u pipelines", done, all];
    [_loadBar setProgress:(float)done / (float)all animated:NO];
}

// Long enough to be read. The game starts once it has gone, so that nothing of its first film is missed.
- (void)showStartMessage:(void (^)(void))start {
    [_load removeFromSuperview];
    _load = nil;
    _startGame = start;
    UIImageView *controller = [[UIImageView alloc] initWithImage:HeatIcon(@"controller", 98)];
    controller.tintColor = UIColor.whiteColor;
    UILabel *best = HeatBody(@"This game is best experienced with a controller");
    best.font = [UIFont systemFontOfSize:22 weight:UIFontWeightBold];
    best.textAlignment = NSTextAlignmentCenter;
    best.numberOfLines = 1;
    best.adjustsFontSizeToFitWidth = YES;
    UILabel *hold = [UILabel new];
    __weak UILabel *weakHold = hold;
    HeatPadKeepIcon(hold, ^{ weakHold.attributedText = HoldToQuit(); });
    UIStackView *content = Under(@[controller, best, hold], 12);
    content.alignment = UIStackViewAlignmentCenter;
    [content setCustomSpacing:24 afterView:controller];
    content.translatesAutoresizingMaskIntoConstraints = NO;
    [_start addSubview:content];
    [NSLayoutConstraint activateConstraints:@[
        [content.centerXAnchor constraintEqualToAnchor:_start.centerXAnchor],
        [content.centerYAnchor constraintEqualToAnchor:_start.centerYAnchor],
        [content.widthAnchor constraintLessThanOrEqualToAnchor:_start.widthAnchor constant:-80],
    ]];
    _startContent = content;
    _startedAt = CACurrentMediaTime();
    content.alpha = 0;
    [UIView animateWithDuration:kFade animations:^{ content.alpha = 1; }];
}

- (void)hideStartMessage {
    _startLeaves = YES;
    [UIView animateWithDuration:kFade animations:^{ self->_startContent.alpha = 0; } completion:^(BOOL done) {
        [self->_startContent removeFromSuperview];
        self->_startContent = nil;
        if (self->_startGame) self->_startGame();
        self->_startGame = nil;
    }];
}

- (void)showGame {
    UIView *cover = _start;
    _start = nil;
    [UIView animateWithDuration:0.3 animations:^{ cover.alpha = 0; } completion:^(BOOL over) {
        [cover removeFromSuperview];
        self->_menu.available = !self->_quitting;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(kGearBright * NSEC_PER_SEC)), dispatch_get_main_queue(),
                       ^{ self->_menu.dimmed = YES; });
    }];
}

#pragma mark - Quitting

- (void)showQuitNotice {
    _quitBar = Bar();
    _quitNotice = HeatMessageBox(Under(@[Line(@"Keep holding to quit game"), _quitBar], 8), UIEdgeInsetsMake(10, 16, 12, 16), 1);
    _quitNotice.userInteractionEnabled = NO;
    [_quitNotice.widthAnchor constraintGreaterThanOrEqualToConstant:240].active = YES;
    [_notes insertArrangedSubview:_quitNotice atIndex:0];
}

- (void)askToQuit {
    if (_quitAsk) return;
    UIView *cover = _quitAsk = [[UIView alloc] initWithFrame:self.view.bounds];
    cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    __weak HeatGame *me = self;
    UIButton *(^button)(NSString *, UIColor *, void (^)(void)) = ^(NSString *title, UIColor *color, void (^tapped)(void)) {
        UIButton *made = [UIButton buttonWithType:UIButtonTypeSystem];
        [made setTitle:title forState:UIControlStateNormal];
        [made setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
        made.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
        made.backgroundColor = color;
        made.layer.cornerRadius = 10;
        made.layer.cornerCurve = kCACornerCurveContinuous;
        [made.heightAnchor constraintEqualToConstant:40].active = YES;
        [made addAction:[UIAction actionWithHandler:^(UIAction *action) {
            [me closeAsk];
            tapped();
        }] forControlEvents:UIControlEventTouchUpInside];
        return made;
    };
    HeatGameMenu *menu = _menu;
    UIStackView *buttons = [[UIStackView alloc] initWithArrangedSubviews:@[
        button(@"Cancel", [UIColor colorWithWhite:1 alpha:0.15], ^{ [menu open]; }),
        button(@"Quit", UIColor.systemRedColor, ^{ [me quit]; })]];
    buttons.distribution = UIStackViewDistributionFillEqually;
    buttons.spacing = 10;
    UIView *box = HeatMessageBox(Under(@[Line(@"Are you sure you want to quit? Any unsaved progress will be lost."), buttons], 16),
                                 UIEdgeInsetsMake(18, 18, 18, 18), 1);
    [cover addSubview:box];
    NSLayoutConstraint *wide = [box.widthAnchor constraintEqualToConstant:300];
    wide.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [box.centerXAnchor constraintEqualToAnchor:cover.centerXAnchor],
        [box.centerYAnchor constraintEqualToAnchor:cover.centerYAnchor],
        [box.widthAnchor constraintLessThanOrEqualToAnchor:cover.widthAnchor constant:-32],
        wide,
    ]];
    [self.view addSubview:cover];
    box.alpha = 0;
    [UIView animateWithDuration:0.15 animations:^{ box.alpha = 1; }];
}

- (void)closeAsk {
    [_quitAsk removeFromSuperview];
    _quitAsk = nil;
}

// Ends the game and goes back to the launcher, as in ProStreet.
- (void)quit {
    if (_quitting) return;
    _quitting = YES;
    HeatLog("app", "quit");
    [_link invalidate];
    _link = nil;
    [NSNotificationCenter.defaultCenter removeObserver:_heatChanges];
    [self ask:nil];
    [self closeAsk];
    [self closeRemap];
    [_overlay stop];
    _menu.available = NO;
    _startGame = nil;
    HeatScreenView().hidden = YES;
    for (UIView *view in @[_notes, _start ?: _notes, _heat ?: _notes]) [view removeFromSuperview];
    _start = _heat = nil;
    UIView *box = HeatMessageBox(Line(@"Quitting…"), UIEdgeInsetsMake(12, 18, 12, 18), 1);
    [self.view addSubview:box];
    [NSLayoutConstraint activateConstraints:@[
        [box.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor], [box.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
    ]];
    HeatEndGame(^(BOOL ended) {
        if (!ended) _exit(0); // the game would go on without a screen, and could not be started again
        HeatEndTextures();
        HeatStopPlayHistory();
        UIApplication.sharedApplication.idleTimerDisabled = NO;
        UIViewController *launcher = self.presentingViewController;
        [launcher dismissViewControllerAnimated:YES completion:^{ // the launcher's own edges and home indicator again
            [launcher setNeedsUpdateOfScreenEdgesDeferringSystemGestures];
            [launcher setNeedsUpdateOfHomeIndicatorAutoHidden];
        }];
    });
}

#pragma mark - What the game asks

// The PS4's own dialogs: an alert with the game's buttons, or while it is busy a box with a bar. The
// controller is the app's while there is something to press.
- (void)ask:(HeatQuestion *)question {
    [_message removeFromSuperview];
    _message = nil;
    if (_question) {
        UIViewController *before = _question;
        _question = nil;
        [before dismissViewControllerAnimated:NO completion:nil];
        if (!_remap) [self givePadBack];
    }
    if (!question) return;
    if (!question.buttons.count) {
        UIStackView *content = Under(@[Line(question.text)], 10);
        if (question.progress >= 0) {
            UIProgressView *bar = Bar();
            bar.progress = (float)question.progress / 100;
            [content addArrangedSubview:bar];
        }
        _message = HeatMessageBox(content, UIEdgeInsetsMake(18, 18, 18, 18), 1);
        [self.view addSubview:_message];
        [NSLayoutConstraint activateConstraints:@[
            [_message.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
            [_message.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
            [_message.widthAnchor constraintLessThanOrEqualToConstant:360],
            [_message.widthAnchor constraintGreaterThanOrEqualToConstant:260],
        ]];
        return;
    }
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:@"Need for Speed Heat" message:question.text];
    __weak HeatGame *me = self;
    [question.buttons enumerateObjectsUsingBlock:^(NSString *title, NSUInteger i, BOOL *stop) {
        [alert add:title style:UIAlertActionStyleDefault handler:^{
            [me answered];
            question.answer((NSInteger)i);
        }];
    }];
    _question = alert.controller;
    [self takePad];
    [self closeRemap];
    [self presentViewController:_question animated:YES completion:nil];
}

- (void)answered {
    _question = nil;
    if (!_remap) [self givePadBack];
}

- (void)closeRemap {
    if (_remap) [self dismissViewControllerAnimated:NO completion:nil];
    _remap = nil;
}

#pragma mark - Messages

// At the top, for a few seconds or until the next one.
- (void)say:(NSString *)text stays:(BOOL)stays {
    [_kept removeFromSuperview];
    UIView *box = HeatMessageBox(Line(text), UIEdgeInsetsMake(10, 16, 10, 16), 1);
    box.userInteractionEnabled = NO;
    [_notes addArrangedSubview:box];
    _kept = stays ? box : nil;
    if (!stays)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [box removeFromSuperview]; });
}

// Once each time the phone gets hot.
- (void)checkHeat {
    if (NSProcessInfo.processInfo.thermalState < NSProcessInfoThermalStateSerious) {
        [_heat removeFromSuperview];
        _heat = nil;
        _heatDismissed = NO;
    } else if (!_heat && !_heatDismissed) {
        [self showHeatWarning];
    }
}

- (void)showHeatWarning {
    UIFont *font = [UIFont systemFontOfSize:14], *bold = [UIFont systemFontOfSize:14 weight:UIFontWeightSemibold];
    UIColor *orange = [UIColor colorWithRed:1 green:0.55 blue:0.15 alpha:1]; // the overlay's "Hot"
    UIImageView *icon = [[UIImageView alloc] initWithImage:
        [[UIImage systemImageNamed:@"thermometer.sun.fill" withConfiguration:[UIImageSymbolConfiguration configurationWithFont:bold]]
            imageWithTintColor:orange renderingMode:UIImageRenderingModeAlwaysOriginal]];
    UILabel *title = HeatBody(@"Temperature Warning"), *text = HeatBody(@"The device is hot. Its performance may drop until it cools down.");
    title.font = bold;
    text.font = font;
    text.textColor = [UIColor colorWithWhite:1 alpha:0.9];
    UIButtonConfiguration *look = [UIButtonConfiguration filledButtonConfiguration];
    look.attributedTitle = [[NSAttributedString alloc] initWithString:@"Dismiss" attributes:@{NSFontAttributeName: bold}];
    look.baseBackgroundColor = [UIColor colorWithWhite:1 alpha:0.2];
    look.baseForegroundColor = UIColor.whiteColor;
    look.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    look.contentInsets = NSDirectionalEdgeInsetsMake(4, 14, 4, 14);
    __weak HeatGame *me = self;
    UIButton *dismiss = [UIButton buttonWithConfiguration:look primaryAction:nil];
    [dismiss addAction:[UIAction actionWithHandler:^(UIAction *action) { [me dismissHeat]; }] forControlEvents:UIControlEventTouchUpInside];
    UIStackView *content = [[UIStackView alloc] initWithArrangedSubviews:@[icon, Under(@[title, text], 0), dismiss]];
    content.alignment = UIStackViewAlignmentCenter;
    content.spacing = 20;
    for (UIView *view in @[icon, dismiss]) {
        [view setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
        [view setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    }
    _heat = HeatMessageBox(content, UIEdgeInsetsMake(10, 14, 10, 12), kWarningOpacity);
    [self.view addSubview:_heat];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [_heat.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [_heat.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12],
        [_heat.widthAnchor constraintLessThanOrEqualToAnchor:safe.widthAnchor constant:-24],
    ]];
    HeatLog("app", "temperature warning shown");
}

- (void)dismissHeat {
    [_heat removeFromSuperview];
    _heat = nil;
    _heatDismissed = YES;
}

#pragma mark - The screen's edges

- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
- (BOOL)prefersStatusBarHidden { return YES; }
- (BOOL)prefersHomeIndicatorAutoHidden { return YES; }
- (UIRectEdge)preferredScreenEdgesDeferringSystemGestures { return UIRectEdgeAll; }
@end
