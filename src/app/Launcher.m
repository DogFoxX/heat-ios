#import "Launcher.h"
#import "Alert.h"
#import "AppLog.h"
#import "Boot.h"
#import "Game.h"
#import "LiveContainer.h"
#import "PadNav.h"
#import "PlayHistory.h"
#import "Settings.h"
#import "Theme.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations" // the insets of buttons without a configuration (Theme.h)

static UIStackView *Column(NSArray<UIView *> *views, CGFloat spacing) {
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = spacing;
    return stack;
}

// A caption with its value under it, on one line each.
static UIStackView *Fact(NSString *caption, UILabel *value, UIStackViewAlignment alignment) {
    value.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    value.textColor = HeatAccent();
    UIStackView *fact = Column(@[HeatCaption(caption), value], 3);
    fact.alignment = alignment;
    for (UILabel *label in fact.arrangedSubviews) {
        label.numberOfLines = 1;
        [label setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    }
    return fact;
}

@implementation HeatLauncher {
    UIStackView *_main;
    NSLayoutConstraint *_upright, *_sideways; // at the top, or in the middle in landscape
    UILabel *_lastPlayed, *_playTime;
    UIButton *_play;
    UILabel *_missing; // what Play still needs
    HeatPadNav *_pad;  // the launcher with a controller
    UIVisualEffectView *_returnCover; // B is held to return to LiveContainer
    UIProgressView *_returnBar;
    BOOL _returning;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = HeatBackground();
    [self buildHome];
    _play.enabled = NO; // until the packages were looked at
    _play.alpha = 0.45;
    _missing.hidden = YES;
    _pad = [[HeatPadNav alloc] initWithRoot:self];
    if (HeatInLiveContainer()) {
        __weak HeatLauncher *weakSelf = self;
        _pad.holdB = ^(double seconds) { [weakSelf heldToReturn:seconds]; };
    }
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(refresh)
                                               name:UIApplicationWillEnterForegroundNotification object:nil];
}

- (void)viewWillAppear:(BOOL)animated {
    [super viewWillAppear:animated];
    [self refresh];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    [_pad start];
}

- (void)viewIsAppearing:(BOOL)animated {
    [super viewIsAppearing:animated];
    [self arrangeHome]; // the screen's shape is known by now
}

- (void)buildHome {
    UIImage *image = [UIImage imageNamed:@"hero.png"];
    UIImageView *hero = [[UIImageView alloc] initWithImage:image];
    hero.contentMode = UIViewContentModeScaleAspectFit;
    hero.isAccessibilityElement = YES;
    hero.accessibilityLabel = @"Need for Speed Heat";
    if (image)
        [hero.heightAnchor constraintEqualToAnchor:hero.widthAnchor multiplier:image.size.height / image.size.width].active = YES;

    _lastPlayed = HeatBody(@"");
    _playTime = HeatBody(@"");
    UIStackView *facts = [[UIStackView alloc] initWithArrangedSubviews:@[
        Fact(@"Last Played", _lastPlayed, UIStackViewAlignmentLeading),
        Fact(@"Play Time", _playTime, UIStackViewAlignmentTrailing)]];
    facts.distribution = UIStackViewDistributionEqualSpacing;

    _play = HeatButton(@"Play", YES);
    _play.padFirst = YES;
    _play.titleLabel.font = [UIFont systemFontOfSize:18 weight:UIFontWeightBold];
    [_play setTitleColor:UIColor.whiteColor forState:UIControlStateDisabled]; // all of it gets paler (refresh)
    UIImage *icon = [UIImage systemImageNamed:@"play.fill" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:18]];
    [_play setImage:icon forState:UIControlStateNormal];
    [_play setImage:icon forState:UIControlStateDisabled];
    _play.imageEdgeInsets = UIEdgeInsetsMake(0, -6, 0, 6);
    _play.titleEdgeInsets = UIEdgeInsetsMake(0, 6, 0, -6);
    [_play.heightAnchor constraintEqualToConstant:52].active = YES;
    [_play addTarget:self action:@selector(startGame) forControlEvents:UIControlEventTouchUpInside];

    UIButton *settings = [UIButton buttonWithType:UIButtonTypeCustom];
    [settings setImage:[UIImage systemImageNamed:@"slider.horizontal.3" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:26 weight:UIImageSymbolWeightMedium]] forState:UIControlStateNormal];
    settings.tintColor = HeatAccent();
    settings.accessibilityLabel = @"Settings";
    [settings.widthAnchor constraintEqualToConstant:60].active = YES;
    [settings addTarget:self action:@selector(openSettings) forControlEvents:UIControlEventTouchUpInside];
    UIStackView *playRow = [[UIStackView alloc] initWithArrangedSubviews:@[_play, settings]];
    playRow.spacing = 12;

    _missing = HeatHelp(@"");
    _missing.textAlignment = NSTextAlignmentCenter;

    _main = Column(@[hero, facts, playRow, _missing], 28);
    [_main setCustomSpacing:36 afterView:hero];
    [_main setCustomSpacing:10 afterView:playRow];

    UILabel *version = HeatHelp([@"Version: " stringByAppendingString:HeatVersion()]);
    version.font = [UIFont systemFontOfSize:13 weight:UIFontWeightMedium];
    version.textColor = [UIColor colorWithWhite:1 alpha:0.4];

    // Only when LiveContainer runs the app: at the very top left, above all else.
    UIButton *back = HeatInLiveContainer() ? [self liveContainerButton] : nil;
    if (back) [self.view addSubview:back];

    // It scrolls on a screen too small for it.
    UIScrollView *scroll = [UIScrollView new];
    UIView *room = [UIView new];
    [room addSubview:_main];
    [scroll addSubview:room];
    [self.view addSubview:scroll];
    [self.view addSubview:version];
    for (UIView *view in @[scroll, room, _main, version]) view.translatesAutoresizingMaskIntoConstraints = NO;
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide, *content = scroll.contentLayoutGuide, *frame = scroll.frameLayoutGuide;
    NSLayoutConstraint *wide = [_main.widthAnchor constraintEqualToAnchor:room.widthAnchor constant:-48];
    wide.priority = UILayoutPriorityDefaultHigh;
    NSLayoutConstraint *high = [room.heightAnchor constraintEqualToAnchor:frame.heightAnchor];
    high.priority = UILayoutPriorityDefaultLow;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:back ? back.bottomAnchor : safe.topAnchor],
        [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:version.topAnchor constant:-4],
        [room.topAnchor constraintEqualToAnchor:content.topAnchor],
        [room.bottomAnchor constraintEqualToAnchor:content.bottomAnchor],
        [room.leadingAnchor constraintEqualToAnchor:content.leadingAnchor],
        [room.trailingAnchor constraintEqualToAnchor:content.trailingAnchor],
        [room.widthAnchor constraintEqualToAnchor:frame.widthAnchor],
        [room.heightAnchor constraintGreaterThanOrEqualToAnchor:frame.heightAnchor],
        [_main.centerXAnchor constraintEqualToAnchor:room.centerXAnchor],
        [_main.widthAnchor constraintLessThanOrEqualToAnchor:room.widthAnchor constant:-48],
        [_main.topAnchor constraintGreaterThanOrEqualToAnchor:room.topAnchor constant:12],
        [_main.bottomAnchor constraintLessThanOrEqualToAnchor:room.bottomAnchor constant:-12],
        [_main.widthAnchor constraintLessThanOrEqualToConstant:420],
        wide, high,
        [version.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [version.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-4],
    ]];
    if (back)
        [NSLayoutConstraint activateConstraints:@[
            [back.topAnchor constraintEqualToAnchor:safe.topAnchor],
            [back.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:16],
            [back.heightAnchor constraintEqualToConstant:44],
        ]];
    _upright = [_main.topAnchor constraintEqualToAnchor:room.topAnchor constant:28];
    _sideways = [_main.centerYAnchor constraintEqualToAnchor:room.centerYAnchor];
    [self arrangeHome];
    [self registerForTraitChanges:@[UITraitVerticalSizeClass.class] withAction:@selector(arrangeHome)];
}

- (void)arrangeHome {
    const BOOL sideways = self.traitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
    (sideways ? _upright : _sideways).active = NO;
    (sideways ? _sideways : _upright).active = YES;
}

// When it was last played, and whether Play has what it needs.
- (void)refresh {
    _lastPlayed.text = HeatLastPlayed();
    _playTime.text = HeatPlayTime();
    // Looking into a package takes a moment the first time.
    __weak HeatLauncher *weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *problem = HeatBootProblem();
        dispatch_async(dispatch_get_main_queue(), ^{ [weakSelf show:problem]; });
    });
}

- (void)show:(NSString *)problem {
    _play.enabled = !problem;
    _play.alpha = problem ? 0.45 : 1;
    _missing.text = problem;
    _missing.hidden = !problem;
}

- (void)startGame {
    if (self.presentedViewController) return; // tapped twice
    [self show:HeatBootProblem()]; // the folder may have changed since
    if (!_play.enabled) return;
    [_pad stop]; // the controller is the game's from here
    HeatStartPlayHistory();
    HeatStartLog(YES);
    HeatGame *game = [HeatGame new];
    game.modalPresentationStyle = UIModalPresentationFullScreen;
    [self presentViewController:game animated:YES completion:nil];
}

- (void)openSettings {
    if (self.presentedViewController) return; // tapped twice
    HeatSettings *settings = [HeatSettings new];
    __weak HeatLauncher *weakSelf = self;
    settings.closed = ^{ [weakSelf refresh]; }; // packages may have been chosen there; a sheet does not make this view appear again
    [self presentViewController:settings animated:YES completion:nil];
}

#pragma mark - LiveContainer

- (UIButton *)liveContainerButton {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:@"Return to LiveContainer" forState:UIControlStateNormal];
    [button setImage:[UIImage systemImageNamed:@"chevron.backward" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:15 weight:UIImageSymbolWeightSemibold]] forState:UIControlStateNormal];
    button.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    button.tintColor = HeatAccent(); // the text too
    button.contentEdgeInsets = UIEdgeInsetsMake(0, 8, 0, 14);
    button.titleEdgeInsets = UIEdgeInsetsMake(0, 6, 0, -6);
    button.translatesAutoresizingMaskIntoConstraints = NO;
    button.padSkip = YES; // for touch only: a controller has B for it
    [button addTarget:self action:@selector(returnToLiveContainer) forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (void)returnToLiveContainer {
    if (!self.presentedViewController && !HeatReturnToLiveContainer()) [self returnFailed];
}

// B held for 3 seconds on the home screen (PadNav.h, holdB).
- (void)heldToReturn:(double)seconds {
    if (_returning) return;
    if (seconds < 0) {
        [self hideReturnNotice];
        return;
    }
    if (seconds < 0.2) return; // only pressed
    if (!_returnCover) [self showReturnNotice];
    [_returnBar setProgress:(float)MIN(seconds / 3, 1) animated:NO];
    if (seconds < 3) return;
    _returning = YES; // the notice stays until LiveContainer has closed the app
    if (!HeatReturnToLiveContainer()) {
        [self returnFailed];
        return;
    }
    __weak HeatLauncher *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [weakSelf returnFailed]; });
}

- (void)returnFailed {
    _returning = NO;
    [self hideReturnNotice];
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:@"Couldn't return to LiveContainer"
                                                message:@"Close the app and open LiveContainer from the Home Screen."];
    [alert add:@"OK" style:UIAlertActionStyleDefault handler:nil];
    [self presentViewController:alert.controller animated:YES completion:nil];
}

- (void)showReturnNotice {
    UILabel *label = HeatBody(@"Keep holding to return to LiveContainer");
    label.textAlignment = NSTextAlignmentCenter;
    _returnBar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    _returnBar.progressTintColor = HeatAccent();
    _returnBar.trackTintColor = [UIColor colorWithWhite:1 alpha:0.2];
    UIStackView *box = Column(@[label, _returnBar], 8);
    box.backgroundColor = HeatBackground();
    box.layer.cornerRadius = 14;
    box.directionalLayoutMargins = NSDirectionalEdgeInsetsMake(10, 16, 12, 16);
    box.layoutMarginsRelativeArrangement = YES;
    UIVisualEffectView *cover = _returnCover = [[UIVisualEffectView alloc] initWithEffect:nil];
    cover.frame = self.view.bounds;
    cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [cover.contentView addSubview:box];
    [self.view addSubview:cover];
    box.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
        [box.centerXAnchor constraintEqualToAnchor:cover.centerXAnchor],
        [box.centerYAnchor constraintEqualToAnchor:cover.centerYAnchor],
        [box.widthAnchor constraintLessThanOrEqualToAnchor:cover.widthAnchor constant:-32],
        [box.widthAnchor constraintGreaterThanOrEqualToConstant:240],
    ]];
    box.alpha = 0;
    [UIView animateWithDuration:0.2 animations:^{
        cover.effect = [UIBlurEffect effectWithStyle:UIBlurEffectStyleDark]; // a blur fades by its effect, not by alpha
        box.alpha = 1;
    }];
}

- (void)hideReturnNotice {
    UIVisualEffectView *cover = _returnCover;
    if (!cover) return;
    _returnCover = nil;
    _returnBar = nil;
    cover.userInteractionEnabled = NO;
    [UIView animateWithDuration:0.2 animations:^{
        cover.effect = nil;
        cover.contentView.alpha = 0;
    } completion:^(BOOL done) { [cover removeFromSuperview]; }];
}
@end
