#import "PadNav.h"

#import <GameController/GameController.h>
#import <objc/runtime.h>

#import "Theme.h"
#include "../runtime/core/log.h"
#import "Sheet.h"

NSNotificationName const HeatPadChanged = @"HeatPadChanged";

static CGFloat Clamp(CGFloat x, CGFloat low, CGFloat high) { return fmin(fmax(x, low), high); }

BOOL HeatPadConnected(void) {
    for (GCController *c in GCController.controllers)
        if (c.extendedGamepad) return YES;
    return NO;
}

#pragma mark - Xbox or PlayStation

static NSNotificationName const HeatPadStyleChanged = @"HeatPadStyleChanged";

static GCController *CurrentPad(void) {
    GCController *now = GCController.current;
    if (now.extendedGamepad) return now;
    for (GCController *c in GCController.controllers)
        if (c.extendedGamepad) return c;
    return nil;
}

BOOL HeatPadIsPlayStation(void) {
    GCController *c = CurrentPad();
    GCExtendedGamepad *g = c.extendedGamepad;
    if (!g) return NO;
    if ([g isKindOfClass:GCDualSenseGamepad.class] || [g isKindOfClass:GCDualShockGamepad.class]) return YES;
    if ([c.productCategory hasPrefix:@"DualSense"] || [c.productCategory hasPrefix:@"DualShock"]) return YES;
    // Others with PlayStation's buttons (phone grips made for it): their A has a cross on it.
    return [g.buttonA.unmappedSfSymbolsName hasPrefix:@"xmark"];
}

// The system's own names of the two buttons in the middle, which look different on each controller. Nil if it has none.
static NSString *SystemSymbol(HeatPadKey key) {
    GCExtendedGamepad *pad = CurrentPad().extendedGamepad;
    NSString *view = pad.buttonOptions.unmappedSfSymbolsName, *menu = pad.buttonMenu.unmappedSfSymbolsName;
    if (view && menu && [view isEqualToString:menu]) return nil; // then they say nothing
    return key == HeatPadKeyView ? view : menu;
}

NSString *HeatPadName(void) {
    GCController *pad = CurrentPad();
    return pad ? pad.vendorName ?: @"Controller" : nil;
}

NSString *HeatPadTitle(HeatPadKey key) {
    if (!HeatPadIsPlayStation()) return key == HeatPadKeyView ? @"View" : @"Menu";
    if (key == HeatPadKeyMenu) return @"Options";
    return [CurrentPad().productCategory hasPrefix:@"DualShock"] ? @"Share" : @"Create";
}

// One for the app: says so when the controller in use has other icons than the one before.
@interface HeatPadStyleWatch : NSObject
@end
@implementation HeatPadStyleWatch {
    NSString *_was;
}
+ (void)begin {
    static HeatPadStyleWatch *one; // (main thread only)
    if (!one) one = [HeatPadStyleWatch new];
}
- (instancetype)init {
    if ((self = [super init])) {
        _was = [self style];
        HeatLog("input", "controller icons: %s", _was.UTF8String);
        for (NSNotificationName n in @[
                 GCControllerDidConnectNotification, GCControllerDidDisconnectNotification,
                 GCControllerDidBecomeCurrentNotification
             ])
            [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(changed) name:n object:nil];
    }
    return self;
}
// With the two buttons' symbols: the system may know them only a while after it says that the controller is there.
- (NSString *)style {
    if (!HeatPadIsPlayStation()) return @"Xbox";
    return [NSString stringWithFormat:@"PlayStation, %@: %@, %@: %@", HeatPadTitle(HeatPadKeyView), SystemSymbol(HeatPadKeyView) ?: @"no icon",
                                      HeatPadTitle(HeatPadKeyMenu), SystemSymbol(HeatPadKeyMenu) ?: @"no icon"];
}
- (void)changed {
    dispatch_async(dispatch_get_main_queue(), ^{
        NSString *now = [self style];
        if ([now isEqualToString:self->_was]) return;
        self->_was = now;
        HeatLog("input", "controller icons: %s", now.UTF8String);
        [NSNotificationCenter.defaultCenter postNotificationName:HeatPadStyleChanged object:nil];
    });
}
@end

@interface HeatPadIconKeeper : NSObject
@property(nonatomic, copy) void (^set)(void);
@end
@implementation HeatPadIconKeeper
- (void)changed {
    self.set();
}
@end

void HeatPadKeepIcon(NSObject *owner, void (^set)(void)) {
    static char key;
    [HeatPadStyleWatch begin];
    HeatPadIconKeeper *k = [HeatPadIconKeeper new];
    k.set = set;
    [NSNotificationCenter.defaultCenter addObserver:k selector:@selector(changed) name:HeatPadStyleChanged object:nil];
    objc_setAssociatedObject(owner, &key, k, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    set();
}

// The system's glyphs, always white.
UIImage *HeatPadIcon(HeatPadKey key, CGFloat size) {
    NSArray<NSString *> *names = HeatPadIsPlayStation()
        ? @[@"xmark.circle.fill", @"circle.circle.fill", @"square.circle.fill", @"triangle.circle.fill",
            @"l1.button.roundedbottom.horizontal.fill", @"r1.button.roundedbottom.horizontal.fill"]
        : @[@"a.circle.fill", @"b.circle.fill", @"x.circle.fill", @"y.circle.fill",
            @"lb.button.roundedbottom.horizontal.fill", @"rb.button.roundedbottom.horizontal.fill",
            @"rectangle.fill.on.rectangle.fill.circle.fill", @"line.3.horizontal.circle.fill"];
    const NSUInteger place = (NSUInteger)(key - HeatPadA);
    NSString *name = place < names.count ? names[place] : SystemSymbol(key);
    if (place >= names.count && [UIImage systemImageNamed:[name stringByAppendingString:@".fill"] ?: @""])
        name = [name stringByAppendingString:@".fill"]; // as the others
    UIImage *icon = name ? [UIImage systemImageNamed:name withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:size]] : nil;
    return [icon imageWithTintColor:UIColor.whiteColor renderingMode:UIImageRenderingModeAlwaysOriginal];
}

// The big button in the middle of PlayStation's; Xbox's has View for it.
static NSString *TouchPadSymbol(void) {
    GCExtendedGamepad *pad = CurrentPad().extendedGamepad;
    GCControllerButtonInput *button = [pad isKindOfClass:GCDualSenseGamepad.class]   ? ((GCDualSenseGamepad *)pad).touchpadButton
                                      : [pad isKindOfClass:GCDualShockGamepad.class] ? ((GCDualShockGamepad *)pad).touchpadButton
                                                                                     : nil;
    NSString *name = button.unmappedSfSymbolsName, *filled = [name stringByAppendingString:@".fill"];
    return filled && [UIImage systemImageNamed:filled] ? filled : name;
}

UIImage *HeatControlIcon(NSString *control, CGFloat size) {
    static NSDictionary<NSString *, NSNumber *> *keys;
    static NSDictionary<NSString *, NSString *> *both, *xbox, *playStation;
    if (!keys) {
        keys = @{@"cross": @(HeatPadA), @"circle": @(HeatPadB), @"square": @(HeatPadX), @"triangle": @(HeatPadY),
                 @"l1": @(HeatPadLB), @"r1": @(HeatPadRB), @"touchpad": @(HeatPadKeyView)};
        both = @{@"up": @"dpad.up.filled", @"down": @"dpad.down.filled", @"left": @"dpad.left.filled", @"right": @"dpad.right.filled",
                 @"stick-up": @"r.joystick.tilt.up.fill", @"stick-down": @"r.joystick.tilt.down.fill",
                 @"stick-left": @"r.joystick.tilt.left.fill", @"stick-right": @"r.joystick.tilt.right.fill"};
        xbox = @{@"l2": @"lt.button.roundedtop.horizontal.fill", @"r2": @"rt.button.roundedtop.horizontal.fill",
                 @"l3": @"l.joystick.press.down.fill", @"r3": @"r.joystick.press.down.fill"};
        playStation = @{@"l2": @"l2.button.roundedtop.horizontal.fill", @"r2": @"r2.button.roundedtop.horizontal.fill",
                        @"l3": @"l3.button.angledbottom.horizontal.left.fill", @"r3": @"r3.button.angledbottom.horizontal.right.fill"};
    }
    const BOOL theirs = HeatPadIsPlayStation();
    NSString *name = both[control] ?: (theirs ? playStation : xbox)[control];
    if (theirs && [control isEqualToString:@"touchpad"]) name = TouchPadSymbol();
    if (!name) return keys[control] ? HeatPadIcon(keys[control].integerValue, size) : nil;
    UIImage *icon = [UIImage systemImageNamed:name withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:size]];
    return [icon imageWithTintColor:UIColor.whiteColor renderingMode:UIImageRenderingModeAlwaysOriginal];
}

NSString *HeatControlTitle(NSString *control) {
    static NSDictionary<NSString *, NSArray<NSString *> *> *names; // Xbox's, PlayStation's
    if (!names)
        names = @{@"cross": @[@"A", @"Cross"], @"circle": @[@"B", @"Circle"], @"square": @[@"X", @"Square"], @"triangle": @[@"Y", @"Triangle"],
                  @"l1": @[@"LB", @"L1"], @"r1": @[@"RB", @"R1"], @"l2": @[@"LT", @"L2"], @"r2": @[@"RT", @"R2"],
                  @"l3": @[@"Left Stick Press", @"L3"], @"r3": @[@"Right Stick Press", @"R3"], @"touchpad": @[@"View", @"Touch Pad"],
                  @"up": @[@"D-Pad Up", @"D-Pad Up"], @"down": @[@"D-Pad Down", @"D-Pad Down"],
                  @"left": @[@"D-Pad Left", @"D-Pad Left"], @"right": @[@"D-Pad Right", @"D-Pad Right"],
                  @"stick-up": @[@"Right Stick Up", @"Right Stick Up"], @"stick-down": @[@"Right Stick Down", @"Right Stick Down"],
                  @"stick-left": @[@"Right Stick Left", @"Right Stick Left"], @"stick-right": @[@"Right Stick Right", @"Right Stick Right"]};
    return names[control][HeatPadIsPlayStation() ? 1 : 0] ?: @"None";
}

@implementation UIView (HeatPad)
static char g_key, g_skip, g_first, g_step, g_card, g_top;
static void Keep(UIView *v, char *what, NSNumber *n) {
    objc_setAssociatedObject(v, what, n, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
- (HeatPadKey)padKey {
    return (HeatPadKey)[objc_getAssociatedObject(self, &g_key) integerValue];
}
- (void)setPadKey:(HeatPadKey)v {
    Keep(self, &g_key, @(v));
}
- (BOOL)padSkip {
    return [objc_getAssociatedObject(self, &g_skip) boolValue];
}
- (void)setPadSkip:(BOOL)v {
    Keep(self, &g_skip, @(v));
}
- (BOOL)padFirst {
    return [objc_getAssociatedObject(self, &g_first) boolValue];
}
- (void)setPadFirst:(BOOL)v {
    Keep(self, &g_first, @(v));
}
- (float)padStep {
    return [objc_getAssociatedObject(self, &g_step) floatValue];
}
- (void)setPadStep:(float)v {
    Keep(self, &g_step, @(v));
}
- (BOOL)padCard {
    return [objc_getAssociatedObject(self, &g_card) boolValue];
}
- (void)setPadCard:(BOOL)v {
    Keep(self, &g_card, @(v));
}
- (BOOL)padTop {
    return [objc_getAssociatedObject(self, &g_top) boolValue];
}
- (void)setPadTop:(BOOL)v {
    Keep(self, &g_top, @(v));
}
@end

#pragma mark - Dropdowns

static __weak HeatMenuButton *g_menuOpen; // the one whose menu a tap opened

@implementation HeatMenuButton
- (instancetype)initWithRow:(UIView *)row {
    if ((self = [super initWithFrame:CGRectZero])) {
        _rows = [[UIStackView alloc] initWithArrangedSubviews:@[row]];
        _rows.axis = UILayoutConstraintAxisVertical;
        _rows.userInteractionEnabled = NO; // (taps on it are the button's)
        _rows.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:_rows];
        [NSLayoutConstraint activateConstraints:@[
            [_rows.topAnchor constraintEqualToAnchor:self.topAnchor],
            [_rows.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
            [_rows.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
            [_rows.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
        ]];
    }
    return self;
}
- (void)addHelp:(UILabel *)help {
    [_rows addArrangedSubview:help];
    self.accessibilityHint = help.text;
}
- (CGSize)intrinsicContentSize {
    return CGSizeMake(UIViewNoIntrinsicMetric, UIViewNoIntrinsicMetric);
} // (its row's)
- (void)setHighlighted:(BOOL)highlighted {
    [super setHighlighted:highlighted];
    _rows.alpha = highlighted ? 0.5 : 1;
}
// The menu opens at the current choice, on the right and over the help text, not in the middle of it all.
- (CGPoint)menuAttachmentPointForConfiguration:(UIContextMenuConfiguration *)configuration {
    return CGPointMake(CGRectGetMaxX(self.bounds), CGRectGetMaxY(_rows.arrangedSubviews.firstObject.frame));
}
- (void)contextMenuInteraction:(UIContextMenuInteraction *)interaction
    willDisplayMenuForConfiguration:(UIContextMenuConfiguration *)configuration
                           animator:(id<UIContextMenuInteractionAnimating>)animator {
    [super contextMenuInteraction:interaction willDisplayMenuForConfiguration:configuration animator:animator];
    g_menuOpen = self;
}
- (void)contextMenuInteraction:(UIContextMenuInteraction *)interaction
       willEndForConfiguration:(UIContextMenuConfiguration *)configuration
                      animator:(id<UIContextMenuInteractionAnimating>)animator {
    [super contextMenuInteraction:interaction willEndForConfiguration:configuration animator:animator];
    if (g_menuOpen == self) g_menuOpen = nil;
}
@end

// A button's menu as a list next to it, over all of `host`. A tap outside closes it.
@interface HeatPadMenu : UIView
- (instancetype)initFor:(UIButton *)button in:(UIView *)host;
- (void)close;
@end

@implementation HeatPadMenu {
    CGSize _size;
    UIVisualEffectView *_glass;
    UIView *_list;
}

- (UIButton*)row:(UIAction*)a for:(UIButton*)button {
    const BOOL on = a.state == UIMenuElementStateOn;
    UIButtonConfiguration *c = [UIButtonConfiguration plainButtonConfiguration];
    c.title = a.title;
    c.subtitle = a.subtitle;
    c.titleAlignment = UIButtonConfigurationTitleAlignmentLeading;
    c.baseForegroundColor = UIColor.whiteColor;
    UIImage *check =
        [UIImage systemImageNamed:@"checkmark"
                withConfiguration:[UIImageSymbolConfiguration configurationWithPointSize:13
                                                                                  weight:UIImageSymbolWeightSemibold]];
    // (a clear one keeps the names in line)
    c.image = [check imageWithTintColor:on ? HeatAccent() : UIColor.clearColor
                          renderingMode:UIImageRenderingModeAlwaysOriginal];
    c.imagePadding = 10;
    c.contentInsets = NSDirectionalEdgeInsetsMake(10, 12, 10, 18);
    c.cornerStyle = UIButtonConfigurationCornerStyleFixed;
    c.background.cornerRadius = 14;
    UIButton *b = [UIButton buttonWithConfiguration:c primaryAction:nil];
    b.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
    b.enabled = !(a.attributes & UIMenuElementAttributesDisabled);
    b.padFirst = on;
    if (on) b.accessibilityTraits |= UIAccessibilityTraitSelected;
    __weak HeatPadMenu *weakSelf = self;
    __weak UIButton *weakButton = button;
    [b addAction:[UIAction actionWithHandler:^(UIAction *action) {
           HeatPadMenu *me = weakSelf;
           if (!me.userInteractionEnabled) return; // (chosen twice)
           [me close];
           [a performWithSender:weakButton target:nil];
       }]
        forControlEvents:UIControlEventTouchUpInside];
    return b;
}

- (instancetype)initFor:(UIButton *)button in:(UIView *)host {
    if (!(self = [super initWithFrame:host.bounds])) return nil;
    self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.accessibilityViewIsModal = YES;
    _size = host.bounds.size;
    __weak HeatPadMenu *weakSelf = self;
    UIButton *outside = [UIButton buttonWithType:UIButtonTypeCustom];
    outside.frame = self.bounds;
    outside.autoresizingMask = self.autoresizingMask;
    outside.accessibilityLabel = @"Close";
    outside.padSkip = YES;
    [outside addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf close]; }]
        forControlEvents:UIControlEventTouchUpInside];
    [self addSubview:outside];

    UIStackView *rows = [UIStackView new];
    rows.axis = UILayoutConstraintAxisVertical;
    rows.spacing = 2;
    for (UIMenuElement *e in button.menu.children)
        if ([e isKindOfClass:UIAction.class]) [rows addArrangedSubview:[self row:(UIAction*)e for:button]];

    // Under the button, over it, or wherever it fits.
    const CGFloat pad = 8, gap = 6;
    CGRect at = [button convertRect:button.bounds toView:host];
    if ([button isKindOfClass:HeatMenuButton.class]) { // (its first row, not the help text too)
        UIView *row = ((HeatMenuButton *)button).rows.arrangedSubviews.firstObject;
        at = [row convertRect:row.bounds toView:host];
    }
    const CGRect room = CGRectInset(UIEdgeInsetsInsetRect(host.bounds, host.safeAreaInsets), 12, 12);
    const CGSize wants = [rows systemLayoutSizeFittingSize:UILayoutFittingCompressedSize];
    const CGFloat w = fmin(fmax(wants.width + 2 * pad, 200), room.size.width);
    const CGFloat h = fmin(wants.height + 2 * pad, room.size.height);
    const CGFloat x = Clamp(CGRectGetMaxX(at) - w, CGRectGetMinX(room), CGRectGetMaxX(room) - w);
    CGFloat y = CGRectGetMaxY(at) + gap;
    if (y + h > CGRectGetMaxY(room)) y = CGRectGetMinY(at) - gap - h;
    if (y < CGRectGetMinY(room)) y = CGRectGetMaxY(room) - h;

    UIView *panel = [[UIView alloc] initWithFrame:CGRectMake(x, y, w, h)];
    _glass = HeatGlassBox(22); // the system's, as behind its own menus
    _glass.frame = panel.bounds;
    UIScrollView *scroll = [[UIScrollView alloc] initWithFrame:CGRectInset(panel.bounds, pad, pad)];
    scroll.contentInsetAdjustmentBehavior = UIScrollViewContentInsetAdjustmentNever;
    rows.frame = CGRectMake(0, 0, scroll.bounds.size.width, wants.height);
    scroll.contentSize = rows.frame.size;
    [scroll addSubview:rows];
    for (UIView *v in @[_glass, scroll]) [panel addSubview:v];
    _list = scroll;
    [self addSubview:panel];
    [host addSubview:self];
    [self layoutIfNeeded];
    // Glass comes and goes by its effect: it isn't drawn while something it is in is half clear.
    UIVisualEffect *effect = _glass.effect;
    _glass.effect = nil;
    _list.alpha = 0;
    [UIView animateWithDuration:0.2
                     animations:^{
                         self->_glass.effect = effect;
                         self->_list.alpha = 1;
                     }];
    return self;
}

- (void)layoutSubviews {
    [super layoutSubviews];
    // (turned: the button is somewhere else now)
    if (self.superview && !CGSizeEqualToSize(_size, self.bounds.size)) [self close];
}

- (void)close {
    if (!self.userInteractionEnabled) return;
    self.userInteractionEnabled = NO; // (from here on it doesn't count as open)
    [UIView animateWithDuration:0.15
        animations:^{
            self->_glass.effect = nil;
            self->_list.alpha = 0;
        }
        completion:^(BOOL done) { [self removeFromSuperview]; }];
}

@end

#pragma mark - Finding things

typedef enum { kNone, kUp, kDown, kLeft, kRight } Dir;
static unsigned Bit(HeatPadKey k) { return 1u << k; }

// What is held on any of the controllers.
static unsigned ReadPad(Dir *dir) {
    unsigned keys = 0;
    *dir = kNone;
    for (GCController *c in GCController.controllers) {
        GCExtendedGamepad *g = c.extendedGamepad;
        if (!g) continue;
        if (g.buttonA.pressed) keys |= Bit(HeatPadA);
        if (g.buttonB.pressed) keys |= Bit(HeatPadB);
        if (g.buttonX.pressed) keys |= Bit(HeatPadX);
        if (g.buttonY.pressed) keys |= Bit(HeatPadY);
        if (g.leftShoulder.pressed) keys |= Bit(HeatPadLB);
        if (g.rightShoulder.pressed) keys |= Bit(HeatPadRB);
        if (*dir != kNone) continue;
        const float x = g.leftThumbstick.xAxis.value, y = g.leftThumbstick.yAxis.value;
        if (g.dpad.up.pressed)
            *dir = kUp;
        else if (g.dpad.down.pressed)
            *dir = kDown;
        else if (g.dpad.left.pressed)
            *dir = kLeft;
        else if (g.dpad.right.pressed)
            *dir = kRight;
        else if (fabs(y) > 0.55f && fabs(y) >= fabs(x))
            *dir = y > 0 ? kUp : kDown;
        else if (fabs(x) > 0.55f)
            *dir = x > 0 ? kRight : kLeft;
    }
    return keys;
}

// Can't be used, or is a link: those are for touch only, and all have the trait.
static BOOL IsOff(UIView *v) {
    if (v.accessibilityTraits & UIAccessibilityTraitLink) return YES;
    return [v isKindOfClass:UIControl.class] && !((UIControl *)v).enabled;
}
static BOOL Shown(UIView *v) { return !v.hidden && v.alpha > 0.05 && v.userInteractionEnabled && !v.padSkip; }

// Still somewhere the outline can be, in `scope`.
static BOOL Usable(UIView *v, UIView *scope) {
    if (!v.window || IsOff(v)) return NO;
    for (UIView *u = v; u; u = u.superview) {
        if (!Shown(u)) return NO;
        if (u == scope) return YES;
    }
    return NO;
}

// Everything the outline can go to.
static void Collect(UIView *v, NSMutableArray<UIView *> *into) {
    if (!Shown(v)) return;
    if (v.padCard || [v isKindOfClass:UIButton.class] || [v isKindOfClass:UISwitch.class] ||
        [v isKindOfClass:UISlider.class] || [v isKindOfClass:UITextField.class]) {
        if (!IsOff(v)) [into addObject:v];
        return;
    }
    for (UIView *u in v.subviews) Collect(u, into);
}
static NSArray<UIView *> *All(UIView *scope) {
    NSMutableArray<UIView *> *all = [NSMutableArray array];
    Collect(scope, all);
    return all;
}

// The button for `key` in a padCard, also while it doesn't show.
static UIView *FindButton(UIView *v, HeatPadKey key) {
    if (v.padKey == key) return v;
    for (UIView *u in v.subviews) {
        UIView *got = FindButton(u, key);
        if (got) return got;
    }
    return nil;
}

static UIView *FindKey(UIView *v, HeatPadKey key) {
    if (v.hidden || !v.userInteractionEnabled) return nil;
    if (v.padKey == key) return v;
    for (UIView *u in v.subviews) {
        UIView *got = FindKey(u, key);
        if (got) return got;
    }
    return nil;
}

// The text field with the keyboard.
static UITextField *Editing(UIView *v) {
    if ([v isKindOfClass:UITextField.class]) return v.isFirstResponder ? (UITextField *)v : nil;
    for (UIView *u in v.subviews) {
        UITextField *got = Editing(u);
        if (got) return got;
    }
    return nil;
}

// The list or page it is in, which scrolls up and down.
static UIScrollView *ScrollOf(UIView *v, UIView *scope) {
    for (UIView *u = v.superview; u && u != scope; u = u.superview)
        if ([u isKindOfClass:UIScrollView.class] && !((UIScrollView *)u).pagingEnabled &&
            ((UIScrollView *)u).scrollEnabled)
            return (UIScrollView *)u;
    return nil;
}

// How much of a list's lower end can't be seen: what iOS keeps free there, or what is cut off.
static CGFloat CoveredBelow(UIScrollView *list) {
    UIView *window = list.window;
    CGRect seen = CGRectIntersection([list convertRect:list.bounds toView:window], window.bounds);
    for (UIView *u = list.superview; u && u != window; u = u.superview)
        if (u.clipsToBounds) seen = CGRectIntersection(seen, [u convertRect:u.bounds toView:window]);
    if (CGRectIsEmpty(seen)) return list.adjustedContentInset.bottom;
    const CGFloat cut = CGRectGetMaxY(list.bounds) - CGRectGetMaxY([list convertRect:seen fromView:window]);
    return fmax(list.adjustedContentInset.bottom, cut);
}

static BOOL InSight(UIView *v, UIView *scope) {
    UIScrollView *s = ScrollOf(v, scope);
    if (!s) return YES;
    const CGFloat y = CGRectGetMidY([v convertRect:v.bounds toView:s]);
    return y > CGRectGetMinY(s.bounds) && y < CGRectGetMaxY(s.bounds);
}

static CGRect RectIn(UIView *v, UIView *scope) { return [v convertRect:v.bounds toView:scope]; }

// The closest one in that direction, those in line with `from` first. `far`: to the side, also
// those that aren't level with it, if they are wholly next to it (the home screen's other column).
static UIView *Next(NSArray<UIView *> *all, UIView *from, Dir dir, UIView *scope, BOOL far, BOOL (^take)(UIView *)) {
    const CGRect f = RectIn(from, scope);
    UIView *best = nil;
    CGFloat least = CGFLOAT_MAX;
    for (UIView *v in all) {
        if (v == from || !take(v)) continue;
        const CGRect r = RectIn(v, scope);
        // How far apart they are; less than nothing: how much they overlap.
        const CGFloat apartX = fmax(CGRectGetMinX(r) - CGRectGetMaxX(f), CGRectGetMinX(f) - CGRectGetMaxX(r));
        const CGFloat apartY = fmax(CGRectGetMinY(r) - CGRectGetMaxY(f), CGRectGetMinY(f) - CGRectGetMaxY(r));
        const CGFloat gapX = fmax(0, apartX), gapY = fmax(0, apartY);
        const CGFloat dx = CGRectGetMidX(r) - CGRectGetMidX(f), dy = CGRectGetMidY(r) - CGRectGetMidY(f);
        CGFloat score;
        if (dir == kUp || dir == kDown) {
            if ((dir == kDown ? dy : -dy) <= 4 || apartY < -4) continue;
            score = gapY + 2 * gapX + 0.1 * fabs(dx);
        } else {
            if ((dir == kRight ? dx : -dx) <= 4 || apartX < -4 || (!far && gapY > 24)) continue;
            score = gapX + 3 * gapY + 0.1 * fabs(dy);
        }
        if (score < least) least = score, best = v;
    }
    return best;
}

// Where the outline starts: what is meant for it, or the topmost one in sight, from the left.
static UIView *First(NSArray<UIView *> *all, UIView *scope) {
    UIView *best = nil;
    CGRect b = CGRectNull;
    for (UIView *v in all) {
        if (v.padFirst) return v;
        if (!InSight(v, scope)) continue;
        const CGRect r = RectIn(v, scope);
        const CGFloat dy = CGRectGetMidY(r) - CGRectGetMidY(b);
        if (!best || dy < -12 || (dy <= 12 && CGRectGetMinX(r) < CGRectGetMinX(b))) best = v, b = r;
    }
    return best;
}

static UIView *Nearest(NSArray<UIView *> *all, CGRect to, UIView *scope) {
    UIView *best = nil;
    CGFloat least = CGFLOAT_MAX;
    for (UIView *v in all) {
        const CGRect r = RectIn(v, scope);
        const CGFloat d = hypot(CGRectGetMidX(r) - CGRectGetMidX(to), CGRectGetMidY(r) - CGRectGetMidY(to));
        if (d < least) least = d, best = v;
    }
    return best;
}

// What the outline goes around (`on`: the control or its box), and how round it is there.
static CGRect Outline(UIView *v, UIView *__strong *on, CGFloat *radius) {
    *on = v;
    if ([v isKindOfClass:UITextField.class]) {
        if ([v.superview.superview isKindOfClass:UIVisualEffectView.class])
            *on = v.superview.superview;
        else if (v.superview.layer.cornerRadius > 0)
            *on = v.superview;
    }
    const CGFloat out = 3;
    const CGRect b = (*on).bounds;
    if ([v isKindOfClass:UISlider.class]) {
        *radius = 14;
        return CGRectInset(b, -6, 0);
    }
    if ([v isKindOfClass:UIButton.class]) {
        UIButton *button = (UIButton *)v;
        UIButtonConfiguration *c = button.configuration;
        if (c) {
            if (c.cornerStyle == UIButtonConfigurationCornerStyleCapsule) {
                *radius = b.size.height / 2 + out;
                return CGRectInset(b, -out, -out);
            }
            *radius = c.background.cornerRadius; // (a row of HeatPadMenu: the next one is right under it)
            return b;
        }
        if ([v isKindOfClass:HeatMenuButton.class]) { // (its row has no room around it itself)
            *radius = 16;
            return CGRectInset(b, -10, -5);
        }
        if (v.layer.cornerRadius <= 0) { // Only a text or an icon, though the button may be as wide as its card.
            CGRect seen = CGRectNull;
            if (button.currentTitle.length) seen = CGRectUnion(seen, button.titleLabel.frame);
            if (button.currentImage) seen = CGRectUnion(seen, button.imageView.frame);
            *radius = 10;
            return CGRectInset(CGRectIsNull(seen) ? b : seen, -8, -6);
        }
    }
    *radius = ((*on).layer.cornerRadius > 0 ? (*on).layer.cornerRadius : b.size.height / 2) + out;
    return CGRectInset(b, -out, -out);
}

#pragma mark - Moving about

// Where the outline was in something that a pop-up or dropdown was opened over.
@interface HeatPadPlace : NSObject
@property(nonatomic, weak) UIView *view;
@property(nonatomic) CGRect rect;
@end
@implementation HeatPadPlace
@end

@implementation HeatPadNav {
    __weak UIViewController *_root;
    CADisplayLink *_link;
    BOOL _wanted; // between start and stop
    BOOL _connected;
    BOOL _fresh; // what is held already doesn't count
    unsigned _held;
    Dir _dir;
    CFTimeInterval _repeatAt;
    unsigned _hold; // LB or RB, while it is kept down, and when it presses again
    CFTimeInterval _holdAt;
    BOOL _holdingB; // for holdB
    double _heldB;
    CFTimeInterval _heldBAt;

    __weak UIView *_scope; // what it moves about in
    __weak UIView *_focus; // the control with the outline
    CGRect _rect;          // where that was in _scope
    NSMapTable<UIView *, HeatPadPlace *> *_places;
    __weak HeatPadMenu *_menu;
    UIView *_ring;
    __weak UIView *_lit;        // the padCard whose button for Y shows
    BOOL _follow;               // its page still has to scroll to it
    __weak UIScrollView *_list; // that page, and how it is doing
    CGFloat _y, _speed;
    CGFloat _wide;         // how wide _scope was: after a turn its pages are laid out anew
    CFTimeInterval _still; // how long it has been where it should be
    CFTimeInterval _ticked;
}

- (instancetype)initWithRoot:(UIViewController *)root {
    if ((self = [super init])) {
        _root = root;
        _rect = CGRectNull;
        _places = [NSMapTable weakToStrongObjectsMapTable];
        _ring = [UIView new];
        _ring.userInteractionEnabled = NO;
        _ring.layer.borderColor = UIColor.whiteColor.CGColor;
        _ring.layer.borderWidth = 1.5;
        _ring.layer.cornerCurve = kCACornerCurveContinuous;
        _ring.layer.zPosition = 1;
        _connected = HeatPadConnected();
        for (NSNotificationName n in @[GCControllerDidConnectNotification, GCControllerDidDisconnectNotification])
            [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(changed) name:n object:nil];
    }
    return self;
}

- (void)changed {
    dispatch_async(dispatch_get_main_queue(), ^{
        const BOOL now = HeatPadConnected();
        if (now == self->_connected) return;
        self->_connected = now;
        [self update];
        [NSNotificationCenter.defaultCenter postNotificationName:HeatPadChanged object:nil];
    });
}

- (void)start {
    _wanted = YES;
    [self update];
}

- (void)stop {
    _wanted = NO;
    [self update];
}

- (void)update {
    const BOOL run = _wanted && _connected;
    if (run == (_link != nil)) return;
    if (run) {
        _fresh = YES;
        _link = [CADisplayLink displayLinkWithTarget:self selector:@selector(tick)];
        _link.preferredFrameRateRange = CAFrameRateRangeMake(30, 60, 60);
        [_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    } else {
        [_link invalidate];
        _link = nil;
        [self letGoOfB];
        [_ring removeFromSuperview];
        FindButton(_lit, HeatPadY).hidden = YES;
        _lit = nil;
    }
}

- (void)letGoOfB {
    if (!_holdingB) return;
    _holdingB = NO;
    if (_holdB) _holdB(-1);
}

- (void)tick {
    Dir dir;
    const unsigned keys = ReadPad(&dir);
    unsigned down = keys & ~_held;
    _held = keys;
    const CFTimeInterval now = CACurrentMediaTime();
    BOOL move = NO;
    if (dir != _dir) {
        _dir = dir;
        _repeatAt = now + 0.4;
        move = dir != kNone;
    } else if (dir != kNone && now >= _repeatAt) {
        _repeatAt = now + 0.11;
        move = YES;
    }
    if (_fresh) {
        _fresh = NO;
        down = 0;
        move = NO;
        _hold = 0;
    }
    if (!(keys & _hold)) _hold = 0;

    UIViewController *front = _root;
    while (front.presentedViewController) front = front.presentedViewController;
    if (_holdingB) {
        if (_blocked || front != _root || !(keys & Bit(HeatPadB))) {
            [self letGoOfB];
        } else {                                 // (nothing else does anything meanwhile)
            _heldB += fmin(now - _heldBAt, 0.1); // (the time away from the app doesn't count)
            _heldBAt = now;
            _holdB(_heldB);
            return;
        }
    }
    if (_blocked || front.isBeingPresented || front.isBeingDismissed || [front conformsToProtocol:@protocol(HeatPadOwnInput)]) {
        [_ring removeFromSuperview];
        return;
    }
    if ([NSBundle bundleForClass:front.class] != NSBundle.mainBundle) { // the system's: a file picker, a share sheet
        [_ring removeFromSuperview];
        if ((down & Bit(HeatPadB)) && ![front isKindOfClass:UIAlertController.class])
            [front dismissViewControllerAnimated:YES completion:nil];
        return;
    }
    HeatMenuButton *open = g_menuOpen;
    if (open) { // the system's menu, opened with a tap
        if (open.window) {
            if (down & Bit(HeatPadB)) [open.contextMenuInteraction dismissMenu];
            return;
        }
        g_menuOpen = nil;
    }

    HeatPadMenu *menu = _menu;
    if (!menu.superview || !menu.userInteractionEnabled) menu = nil;
    [self enter:menu ?: front.view];
    [self findPlace];
    UIView *scope = _scope;
    if (scope.bounds.size.width != _wide) {
        _wide = scope.bounds.size.width;
        _follow = YES;
        _still = 0;
    }
    // Through the tabs while LB or RB is held, to the last one: not at once, so that a press is one tab,
    // and no faster than a page takes to slide in.
    const unsigned tab = down & (Bit(HeatPadLB) | Bit(HeatPadRB));
    if (tab) {
        _hold = tab & Bit(HeatPadLB) ? Bit(HeatPadLB) : Bit(HeatPadRB);
        _holdAt = now + 0.5;
    } else if (_hold && now >= _holdAt) {
        down |= _hold;
        _holdAt = now + 0.35;
    }
    UITextField *typing = down || move ? Editing(scope) : nil;
    if (typing) { // the keyboard is in the way of the rest
        [typing resignFirstResponder];
        if (move) [self move:dir];
    } else if (down & Bit(HeatPadB)) {
        if (menu) {
            [menu close];
        } else if (front == _root && _holdB) {
            _holdingB = YES;
            _heldB = 0;
            _heldBAt = now;
        } else {
            [self press:FindKey(scope, HeatPadB)];
        }
    } else if (down & Bit(HeatPadA)) {
        UIView *at = _focus;
        [self press:at.padCard ? FindButton(at, HeatPadA) : at];
    } else if (down & Bit(HeatPadY)) {
        if (_focus.padCard) [self press:FindButton(_focus, HeatPadY)];
    } else if (down & Bit(HeatPadX)) {
        [self press:FindKey(scope, HeatPadX)];
    } else if (down & Bit(HeatPadLB)) {
        [self press:FindKey(scope, HeatPadLB)];
    } else if (down & Bit(HeatPadRB)) {
        [self press:FindKey(scope, HeatPadRB)];
    } else if (move) {
        [self move:dir];
    }
    [self light];
    [self follow:fmin(now - _ticked, 0.1)];
    _ticked = now;
    const float rate = _follow ? 120 : 60;
    if (_link.preferredFrameRateRange.preferred != rate)
        _link.preferredFrameRateRange = CAFrameRateRangeMake(30, rate, rate);
    [self drawRing];
}

// Into a pop-up or dropdown, or back from one: where the outline was is kept for each.
- (void)enter:(UIView *)scope {
    UIView *old = _scope;
    if (scope == old) return;
    if (old) {
        HeatPadPlace *p = [HeatPadPlace new];
        p.view = _focus;
        p.rect = _rect;
        [_places setObject:p forKey:old];
    }
    HeatPadPlace *p = [_places objectForKey:scope];
    _scope = scope;
    _follow = NO;
    _hold = 0;
    _focus = p.view;
    _rect = p ? p.rect : CGRectNull;
    // The controller's buttons come to us only, should the system want them for something of its own.
    for (id<UIInteraction> i in scope.interactions)
        if ([i isKindOfClass:GCEventInteraction.class]) return;
    GCEventInteraction *ours = [GCEventInteraction new];
    ours.handledEventTypes = GCUIEventTypeGamepad;
    [scope addInteraction:ours];
}

// Keeps the outline on something that is there: a page is built again after most changes.
- (void)findPlace {
    UIView *scope = _scope;
    UIView *focus = _focus;
    if (!Usable(focus, scope)) {
        BOOL left = NO; // (its tab isn't the one shown now: that starts from its top)
        for (UIView *u = focus.window ? focus : nil; u; u = u.superview) left |= u.padSkip;
        NSArray<UIView *> *all = All(scope);
        focus = left || CGRectIsNull(_rect) ? First(all, scope) : Nearest(all, _rect, scope);
        _focus = focus;
        if (focus.padFirst || ScrollOf(focus, scope).padTop) _follow = YES, _still = 0;
    }
    if (focus) _rect = RectIn(focus, scope);
}

- (void)press:(UIView *)v {
    if (!v || IsOff(v)) return;
    if ([v isKindOfClass:UISwitch.class]) {
        UISwitch *s = (UISwitch *)v;
        [s setOn:!s.on animated:YES];
        [s sendActionsForControlEvents:UIControlEventValueChanged];
    } else if ([v isKindOfClass:UITextField.class]) {
        [v becomeFirstResponder];
    } else if ([v isKindOfClass:UIButton.class]) {
        UIButton *b = (UIButton *)v;
        if (b.menu && b.showsMenuAsPrimaryAction) {
            HeatPadMenu *menu = [[HeatPadMenu alloc] initFor:b in:_scope];
            _menu = menu;
            return;
        }
        if (b.padKey != HeatPadLB && b.padKey != HeatPadRB) { // (those don't flash: the tab changes)
            b.highlighted = YES;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_MSEC), dispatch_get_main_queue(),
                           ^{ b.highlighted = NO; });
        }
        if (b.allControlEvents & UIControlEventTouchUpInside)
            [b sendActionsForControlEvents:UIControlEventTouchUpInside];
        else
            [b performPrimaryAction];
    }
}

- (void)move:(Dir)dir {
    UIView *scope = _scope;
    UIView *from = _focus;
    if (!from) return;
    const BOOL sideways = dir == kLeft || dir == kRight;
    if (sideways && [from isKindOfClass:UISlider.class]) {
        UISlider *s = (UISlider *)from;
        const float step = s.padStep > 0 ? s.padStep : (s.maximumValue - s.minimumValue) / 20;
        const float to = Clamp(s.value + (dir == kRight ? step : -step), s.minimumValue, s.maximumValue);
        if (to == s.value) return;
        s.value = to;
        [s sendActionsForControlEvents:UIControlEventValueChanged];
        [s sendActionsForControlEvents:UIControlEventTouchUpInside]; // (that saves it)
        return;
    }
    UIScrollView *list = ScrollOf(from, scope);
    NSArray<UIView *> *all = All(scope);
    BOOL (^inList)(UIView *) = ^BOOL(UIView *v) { return ScrollOf(v, scope) == list; };
    UIView *to = Next(all, from, dir, scope, NO, inList);
    if (!to && !sideways && list) {
        // No more that way in the list: first what is left of it (text, or cards not made yet).
        const UIEdgeInsets edge = list.adjustedContentInset;
        const CGFloat top = -edge.top,
                      bottom = fmax(top, list.contentSize.height + edge.bottom - list.bounds.size.height);
        const CGFloat now = list.contentOffset.y, half = list.bounds.size.height / 2;
        const CGFloat y = Clamp(now + (dir == kDown ? half : -half), top, bottom);
        if (fabs(y - now) > 1) {
            _follow = NO;
            [UIView animateWithDuration:0.2
                             animations:^{
                                 list.contentOffset = CGPointMake(list.contentOffset.x, y);
                                 [list layoutIfNeeded];
                             }];
            [self findPlace];
            from = _focus;
            if (from) to = Next(All(scope), from, dir, scope, NO, inList);
            if (!to) return;
        }
    }
    BOOL (^around)(UIView *) = ^BOOL(UIView *v) { return InSight(v, scope); };
    if (!to) to = Next(all, from, dir, scope, NO, around);
    if (!to && sideways) to = Next(all, from, dir, scope, YES, around);
    if (!to) return;
    _focus = to;
    _rect = RectIn(to, scope);
    _follow = YES;
    _still = 0;
}

// The Y button of the card the outline is at.
- (void)light {
    UIView *card = _focus.padCard ? _focus : nil;
    UIView *old = _lit;
    if (card == old) return;
    if (!card && old && ![old isDescendantOfView:_scope]) return; // (an alert or so is over it: it stays as it was)
    FindButton(old, HeatPadY).hidden = YES;
    FindButton(card, HeatPadY).hidden = NO;
    _lit = card;
}

// Scrolls the page until the control, the text of its row and some room around them are in view, or
// in a padTop list until it is at the top. A bit each time, and not with the system's own animation:
// that ends as soon as the page is laid out again.
- (void)follow:(CFTimeInterval)dt {
    UIView *v = _focus;
    UIScrollView *list = _follow && v ? ScrollOf(v, _scope) : nil;
    if (!list || list.tracking) { // (a finger has it now)
        _follow = NO;
        _list = nil;
        return;
    }
    const CGFloat now = list.contentOffset.y;
    if (list != _list) {
        _list = list;
        _y = now;
        _speed = 0;
    } else if (fabs(_y - now) > 1) {
        _y = now;
    }
    CGRect r = [v convertRect:v.bounds toView:list];
    const CGFloat top = list.adjustedContentInset.top, height = list.bounds.size.height;
    CGFloat to = now;
    if (list.padTop) {
        to = CGRectGetMinY(r) - 4 - top; // (the outline is 3 wide of it)
        // The last ones get there too: room under them, as much as that takes.
        UIEdgeInsets own = list.contentInset;
        const CGFloat lowest =
            list.contentSize.height + list.adjustedContentInset.bottom - height; // as far as it goes now
        const CGFloat more = fmax(to - lowest, -own.bottom);
        if (more > 0.5 || (more < -0.5 && now <= lowest + more)) { // (no less while it is still scrolled into it)
            own.bottom += more;
            list.contentInset = own;
        }
    } else {
        UIView *row = v.superview;
        if (row != list && row.bounds.size.height < 130) r = CGRectUnion(r, [row convertRect:row.bounds toView:list]);
        const CGFloat covered = CoveredBelow(list), high = height - top - covered;
        const CGFloat room = Clamp((high - r.size.height) / 2, 0, 44);
        to = fmax(to, CGRectGetMaxY(r) + room - high - top); // its bottom in view
        to = fmin(to, CGRectGetMinY(r) - room - top);        // and, before that, its top
        to = fmin(to, list.contentSize.height + covered - height);
    }
    to = fmax(to, -top);

    // It stays with it a little longer: the page may only get its size now.
    _still = fabs(to - now) < 1 ? _still + dt : 0;
    if (_still > 0.3) {
        _follow = NO;
        _list = nil;
        return;
    }
    // A spring that doesn't swing: it starts and ends softly, also when the outline moves on meanwhile.
    const CGFloat pull = list.padTop ? 13 : 18, away = _y - to, e = exp(-pull * dt);
    const CGFloat step = (_speed + pull * away) * dt;
    _y = to + (away + step) * e;
    _speed = (_speed - pull * step) * e;
    if (fabs(_y - to) < 0.5 && fabs(_speed) < 20) _y = to, _speed = 0;
    if (fabs(_y - now) > 0.1) list.contentOffset = CGPointMake(list.contentOffset.x, _y);
}

// The outline is in the page or list the control is in, so it scrolls with it.
- (void)drawRing {
    UIView *v = _focus;
    if (!v.window) {
        [_ring removeFromSuperview];
        return;
    }
    UIView *on;
    CGFloat radius;
    const CGRect r = Outline(v, &on, &radius);
    // (Not in its row: that would lay the page out again each time, which stops its scrolling.)
    UIView *host = ScrollOf(v, _scope) ?: on.superview;
    if (_ring.superview != host) [host addSubview:_ring];
    _ring.frame = [on convertRect:r toView:host];
    _ring.layer.cornerRadius = fmin(radius, r.size.height / 2);
}

@end
