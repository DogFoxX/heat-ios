#import "Remap.h"
extern "C" { // they are C's
#import "Alert.h"
#import "PadNav.h"
#import "Rows.h"
#import "Sheet.h"
#import "Store.h"
#import "Theme.h"
}
#include "../runtime/core/log.h"
#include "../runtime/game/controls.h"
#include "../runtime/game/game.h"

#import <GameController/GameController.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cmath>

using game::Control;

static constexpr size_t kControls = size_t(Control::kCount);

static NSString *NameOf(Control control) { return @(game::kControlNames[size_t(control)]); }
static NSString *SettingOf(const game::Action &action) { return [@"control." stringByAppendingString:@(action.name)]; }
static BOOL TakesTwo(const game::Action &action) { return action.second != Control::kNone; }

NSDictionary<NSString *, NSString *> *HeatControlDefaults(void) {
    NSMutableDictionary *all = [NSMutableDictionary dictionary];
    for (const game::Action &action : game::kActions) all[SettingOf(action)] = @(game::Text(game::Default(action)).c_str());
    return all;
}

NSDictionary<NSString *, NSArray<NSString *> *> *HeatControlValues(void) {
    NSMutableArray<NSString *> *one = [NSMutableArray array], *two = [NSMutableArray array];
    for (size_t a = 0; a < kControls; a++) {
        [one addObject:NameOf(Control(a))];
        for (size_t b = 1; a && b < kControls; b++)
            if (a != b) [two addObject:[NSString stringWithFormat:@"%@+%@", NameOf(Control(a)), NameOf(Control(b))]];
    }
    NSArray *both = [one arrayByAddingObjectsFromArray:two];
    NSMutableDictionary *all = [NSMutableDictionary dictionary];
    for (const game::Action &action : game::kActions) all[SettingOf(action)] = TakesTwo(action) ? both : one;
    return all;
}

void HeatApplyControls(void) {
    for (const game::Action &action : game::kActions) HeatGameSetControl(action.name, HeatSetting(SettingOf(action)).UTF8String);
}

static NSArray<NSString *> *Parts(NSString *binding) { return binding.length ? [binding componentsSeparatedByString:@"+"] : @[]; }

static NSString *TitleOf(NSString *binding) {
    NSMutableArray<NSString *> *titles = [NSMutableArray array];
    for (NSString *part in Parts(binding)) [titles addObject:HeatControlTitle(part)];
    return titles.count ? [titles componentsJoinedByString:@" + "] : @"None";
}

// "<icon> is already mapped to ..." with the icons in the line; the name of one that has none.
static NSAttributedString *WithIcons(NSString *before, NSString *binding, NSString *rest, UIFont *font) {
    NSMutableAttributedString *text = [[NSMutableAttributedString alloc] initWithString:before];
    for (NSString *part in Parts(binding)) {
        if (part != Parts(binding).firstObject && text.length > before.length) [text appendAttributedString:[[NSAttributedString alloc] initWithString:@" + "]];
        if (UIImage *icon = HeatControlIcon(part, font.pointSize * 1.15)) {
            NSTextAttachment *picture = [NSTextAttachment new];
            picture.image = icon;
            picture.bounds = CGRectMake(0, (font.capHeight - icon.size.height) / 2, icon.size.width, icon.size.height);
            [text appendAttributedString:[NSAttributedString attributedStringWithAttachment:picture]];
        } else {
            [text appendAttributedString:[[NSAttributedString alloc] initWithString:HeatControlTitle(part)]];
        }
    }
    [text appendAttributedString:[[NSAttributedString alloc] initWithString:rest]];
    [text addAttributes:@{NSFontAttributeName: font, NSForegroundColorAttributeName: [UIColor colorWithWhite:1 alpha:0.8]} range:NSMakeRange(0, text.length)];
    return text;
}

#pragma mark - What is pressed

// How far each control is pressed, 0 to 1, the most of any controller.
static void ReadLevels(float (&levels)[kControls]) {
    std::fill(std::begin(levels), std::end(levels), 0.f);
    const auto set = [&](Control control, float value) { levels[size_t(control)] = std::max(levels[size_t(control)], value); };
    for (GCController *each in GCController.controllers) {
        GCExtendedGamepad *pad = each.extendedGamepad;
        if (!pad) continue;
        set(Control::kCross, pad.buttonA.value), set(Control::kCircle, pad.buttonB.value);
        set(Control::kSquare, pad.buttonX.value), set(Control::kTriangle, pad.buttonY.value);
        set(Control::kL1, pad.leftShoulder.value), set(Control::kR1, pad.rightShoulder.value);
        set(Control::kL2, pad.leftTrigger.value), set(Control::kR2, pad.rightTrigger.value);
        set(Control::kL3, pad.leftThumbstickButton.value), set(Control::kR3, pad.rightThumbstickButton.value);
        set(Control::kUp, pad.dpad.up.value), set(Control::kDown, pad.dpad.down.value);
        set(Control::kLeft, pad.dpad.left.value), set(Control::kRight, pad.dpad.right.value);
        set(Control::kTouchPad, pad.buttonOptions.value);
        if ([pad isKindOfClass:GCDualShockGamepad.class]) set(Control::kTouchPad, ((GCDualShockGamepad *)pad).touchpadButton.value);
        if ([pad isKindOfClass:GCDualSenseGamepad.class]) set(Control::kTouchPad, ((GCDualSenseGamepad *)pad).touchpadButton.value);
        // A direction only while the stick is more that way than across, so that a slanted push is one.
        const float x = pad.rightThumbstick.xAxis.value, y = pad.rightThumbstick.yAxis.value;
        if (std::fabs(y) >= std::fabs(x)) set(Control::kStickUp, y), set(Control::kStickDown, -y);
        else set(Control::kStickLeft, -x), set(Control::kStickRight, x);
    }
}

// The message while a control is waited for. It reads the controller itself: one pressed after it opened is taken when
// it is let go, with `two` both that are down then. B held for a second cancels instead.
@interface HeatBindPrompt : UIViewController <HeatPadOwnInput>
- (instancetype)initWithTitle:(NSString *)title two:(BOOL)two caught:(void (^)(NSString *binding))caught;
@end

@implementation HeatBindPrompt {
    void (^_caught)(NSString *);
    BOOL _two, _done;
    CADisplayLink *_link;
    uint32_t _down;  // pressed now, with some give, so that a trigger at the edge doesn't flicker
    uint32_t _fresh; // and since it opened
    CFTimeInterval _circleAt;
}

- (instancetype)initWithTitle:(NSString *)title two:(BOOL)two caught:(void (^)(NSString *))caught {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = title;
        _two = two;
        _caught = [caught copy];
        self.modalPresentationStyle = UIModalPresentationOverFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
    self.view.accessibilityViewIsModal = YES;
    // The controller's buttons come to us only: the system would take B as "back".
    GCEventInteraction *ours = [GCEventInteraction new];
    ours.handledEventTypes = GCUIEventTypeGamepad;
    [self.view addInteraction:ours];

    UILabel *title = HeatBody(self.title), *message = HeatBody(@"");
    title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    NSString *what = _two ? @"Press one button, or two together, to bind the control. Tap Cancel or hold " : @"Press a button to bind the control. Tap Cancel or hold ";
    __weak UILabel *weakMessage = message;
    HeatPadKeepIcon(message, ^{
        UILabel *label = weakMessage;
        label.attributedText = WithIcons(what, @"circle", @" to cancel.", [UIFont systemFontOfSize:15]);
        label.accessibilityLabel = [NSString stringWithFormat:@"%@%@ to cancel.", what, HeatControlTitle(@"circle")];
    });
    UIButton *cancel = HeatButton(@"Cancel", NO);
    cancel.backgroundColor = [UIColor colorWithWhite:1 alpha:0.14];
    cancel.layer.cornerRadius = 22;
    [cancel.heightAnchor constraintEqualToConstant:44].active = YES;
    __weak HeatBindPrompt *me = self;
    [cancel addAction:[UIAction actionWithHandler:^(UIAction *action) { [me finish:nil]; }] forControlEvents:UIControlEventTouchUpInside];

    UIStackView *all = HeatColumn(@[title, message, cancel], 8);
    [all setCustomSpacing:20 afterView:message];
    UIVisualEffectView *glass = HeatGlassBox(32);
    for (UIView *view in @[glass, all]) {
        view.translatesAutoresizingMaskIntoConstraints = NO;
        [self.view addSubview:view];
    }
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [glass.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [glass.centerYAnchor constraintEqualToAnchor:safe.centerYAnchor],
        [glass.widthAnchor constraintEqualToConstant:310],
        [all.topAnchor constraintEqualToAnchor:glass.topAnchor constant:22],
        [all.bottomAnchor constraintEqualToAnchor:glass.bottomAnchor constant:-18],
        [all.leadingAnchor constraintEqualToAnchor:glass.leadingAnchor constant:18],
        [all.trailingAnchor constraintEqualToAnchor:glass.trailingAnchor constant:-18],
    ]];
}

- (void)viewDidAppear:(BOOL)animated {
    [super viewDidAppear:animated];
    if (_link || _done) return;
    // What is held already, as the button that opened it, doesn't count until it has been let go.
    float levels[kControls];
    ReadLevels(levels);
    for (size_t i = 1; i < kControls; i++)
        if (levels[i] >= 0.5f) _down |= 1u << i;
    _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
    [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
}

- (void)viewWillDisappear:(BOOL)animated {
    [super viewWillDisappear:animated];
    [_link invalidate];
    _link = nil;
}

- (void)tick {
    float levels[kControls];
    ReadLevels(levels);
    const CFTimeInterval now = CACurrentMediaTime();
    const uint32_t circle = 1u << size_t(Control::kCircle), before = _down & _fresh;
    uint32_t let_go = 0;
    for (size_t i = 1; i < kControls; i++) {
        const uint32_t bit = 1u << i;
        const bool was = _down & bit, is = levels[i] >= (was ? 0.25f : 0.5f);
        if (is && !was) {
            _down |= bit, _fresh |= bit;
            if (bit == circle) _circleAt = now;
        } else if (!is && was) {
            _down &= ~bit;
            let_go |= bit & _fresh;
        }
    }
    if (let_go) {
        NSMutableArray<NSString *> *taken = [NSMutableArray array];
        for (size_t i = kControls - 1; i; i--) // L1 before Square, as the game has it
            if ((_two ? before : let_go) >> i & 1 && taken.count < (_two ? 2u : 1u)) [taken addObject:NameOf(Control(i))];
        return [self finish:[taken componentsJoinedByString:@"+"]];
    }
    if (_down & _fresh & circle && (_down & _fresh) == circle && now - _circleAt >= 1) [self finish:nil];
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    UIViewController *under = self.presentingViewController;
    return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}

- (void)finish:(NSString *)binding {
    if (_done) return;
    _done = YES;
    [_link invalidate];
    _link = nil;
    void (^caught)(NSString *) = _caught;
    [self dismissViewControllerAnimated:YES completion:^{ if (binding) caught(binding); }];
}
@end

#pragma mark - The sheet

@interface HeatRemap : UIViewController
@property(nonatomic, copy) void (^closed)(void);
@end

@implementation HeatRemap {
    NSMutableArray<UIButton *> *_rows;
    NSMutableArray<UIStackView *> *_icons; // on the right of each
}

- (instancetype)init {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = @"Remap Controls";
        HeatGlassSheet(self);
    }
    return self;
}

- (UIButton *)row:(size_t)i {
    UILabel *name = HeatBody(@(game::kActions[i].title));
    name.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    UIStackView *icons = [UIStackView new];
    icons.spacing = 6;
    icons.alignment = UIStackViewAlignmentCenter;
    [_icons addObject:icons];
    UIStackView *line = [[UIStackView alloc] initWithArrangedSubviews:@[name, [UIView new], icons]]; // the empty one takes the room left
    line.spacing = 12;
    line.alignment = UIStackViewAlignmentCenter;
    [line.heightAnchor constraintGreaterThanOrEqualToConstant:36].active = YES;
    HeatMenuButton *button = [[HeatMenuButton alloc] initWithRow:line];
    button.isAccessibilityElement = YES;
    button.accessibilityLabel = name.text;
    __weak HeatRemap *me = self;
    [button addAction:[UIAction actionWithHandler:^(UIAction *action) { [me remap:i]; }] forControlEvents:UIControlEventTouchUpInside];
    [_rows addObject:button];
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HeatGlassBackdrop(self);
    __weak HeatRemap *me = self;
    UIView *close = HeatSheetHeader(self, @[HeatSheetHeaderButton(nil, @"Defaults", HeatPadX, @"Defaults", ^{ [me putBack]; })]);
    _rows = [NSMutableArray array], _icons = [NSMutableArray array];
    UIStackView *list = [UIStackView new];
    list.axis = UILayoutConstraintAxisVertical;
    list.spacing = 4;
    for (size_t i = 0; i < std::size(game::kActions); i++) {
        if (i) [list addArrangedSubview:HeatDivider()];
        [list addArrangedSubview:[self row:i]];
    }
    _rows.firstObject.padFirst = YES;
    UIView *card = [UIView new];
    card.backgroundColor = [HeatBackground() colorWithAlphaComponent:0.5];
    card.layer.cornerRadius = 16;
    card.layer.cornerCurve = kCACornerCurveContinuous;
    [card addSubview:list];
    UIScrollView *scroll = [UIScrollView new];
    scroll.alwaysBounceVertical = YES;
    [HeatPage(scroll) addArrangedSubview:card];
    [self.view addSubview:scroll];
    for (UIView *view in @[list, scroll]) view.translatesAutoresizingMaskIntoConstraints = NO;
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [list.topAnchor constraintEqualToAnchor:card.topAnchor constant:8],
        [list.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-8],
        [list.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:18],
        [list.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-18],
        [scroll.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:14],
        [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [scroll.bottomAnchor constraintEqualToAnchor:self.view.bottomAnchor],
    ]];
    HeatPadKeepIcon(list, ^{ [me refresh]; });
}

- (void)viewDidDisappear:(BOOL)animated {
    [super viewDidDisappear:animated];
    if (self.beingDismissed && _closed) _closed();
}

- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    UIViewController *under = self.presentingViewController;
    return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}

- (void)refresh {
    for (size_t i = 0; i < std::size(game::kActions); i++) {
        UIStackView *icons = _icons[i];
        for (UIView *old in icons.arrangedSubviews) [old removeFromSuperview];
        NSString *binding = HeatSetting(SettingOf(game::kActions[i]));
        _rows[i].accessibilityValue = TitleOf(binding);
        void (^add)(UIView *) = ^(UIView *view) { // never wider or narrower than it is
            [view setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
            [view setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
            [icons addArrangedSubview:view];
        };
        void (^write)(NSString *) = ^(NSString *text) {
            UILabel *label = HeatBody(text);
            label.textColor = [UIColor colorWithWhite:1 alpha:0.4];
            add(label);
        };
        for (NSString *part in Parts(binding)) {
            if (icons.arrangedSubviews.count) write(@"+");
            UIImage *icon = HeatControlIcon(part, 23);
            if (icon) {
                UIImageView *view = [[UIImageView alloc] initWithImage:icon];
                view.contentMode = UIViewContentModeScaleAspectFit;
                add(view);
            } else {
                write(HeatControlTitle(part));
            }
        }
        if (!binding.length) write(@"None");
    }
}

- (void)putBack {
    NSDictionary<NSString *, NSString *> *defaults = HeatControlDefaults();
    for (NSString *setting in defaults) HeatMoveSetting(setting, defaults[setting]);
    [self changed:@"all at their defaults"];
}

- (void)changed:(NSString *)what {
    HeatSaveSettings();
    HeatApplyControls();
    HeatLog("settings", "controls: %s", what.UTF8String);
    [self refresh];
}

- (void)bind:(NSString *)binding to:(size_t)i {
    for (const game::Action &other : game::kActions)
        if ([HeatSetting(SettingOf(other)) isEqualToString:binding]) HeatMoveSetting(SettingOf(other), @"");
    HeatMoveSetting(SettingOf(game::kActions[i]), binding);
    [self changed:[NSString stringWithFormat:@"%s on %@", game::kActions[i].name, binding]];
}

- (void)remap:(size_t)i {
    if (self.presentedViewController) return;
    const game::Action &action = game::kActions[i];
    __weak HeatRemap *me = self;
    HeatBindPrompt *prompt = [[HeatBindPrompt alloc] initWithTitle:@(action.title) two:TakesTwo(action) caught:^(NSString *binding) { [me caught:binding for:i]; }];
    [self presentViewController:prompt animated:YES completion:nil];
}

// Two together may have buttons that do something else on their own, as in the game.
- (void)caught:(NSString *)binding for:(size_t)i {
    if ([HeatSetting(SettingOf(game::kActions[i])) isEqualToString:binding]) return;
    const game::Action *other = nullptr;
    for (const game::Action &each : game::kActions)
        if (&each != &game::kActions[i] && [HeatSetting(SettingOf(each)) isEqualToString:binding]) other = &each;
    if (!other) return [self bind:binding to:i];
    NSString *rest = [NSString stringWithFormat:@" is already mapped to %s. Continuing will clear its bind.", other->title];
    HeatAlert *ask = [[HeatAlert alloc] initWithTitle:@(game::kActions[i].title) message:[TitleOf(binding) stringByAppendingString:rest]];
    ask.attributedMessage = WithIcons(@"", binding, rest, [UIFont systemFontOfSize:15]);
    [ask add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
    __weak HeatRemap *me = self;
    [ask add:@"OK" style:UIAlertActionStyleDefault handler:^{ [me bind:binding to:i]; }];
    ask.preferred = @"OK";
    [self presentViewController:ask.controller animated:YES completion:nil];
}
@end

UIViewController *HeatRemapSheet(void (^closed)(void)) {
    HeatRemap *sheet = [HeatRemap new];
    sheet.closed = closed;
    return sheet;
}
