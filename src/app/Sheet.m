#import "Sheet.h"
#import "Theme.h"

// What @available asks for versions newer than the one the app is built for. It is part of clang's
// runtime library for iOS, which isn't there when building on Windows.
int32_t __isPlatformVersionAtLeast(uint32_t platform, uint32_t major, uint32_t minor, uint32_t patch);
int32_t __isPlatformVersionAtLeast(uint32_t platform, uint32_t major, uint32_t minor, uint32_t patch) {
    return [NSProcessInfo.processInfo isOperatingSystemAtLeastVersion:(NSOperatingSystemVersion){major, minor, patch}];
}

#pragma mark - Glass

// iOS 26 and later draw sheets in their own glass by themselves, as long as nothing here gives them a
// background. Only a sheet that stays under the full height is glass; at the full height it is opaque.
static const CGFloat kGlassHeight = 0.85;

static void Sheet(UIViewController *vc, BOOL half) {
    vc.modalPresentationStyle = UIModalPresentationPageSheet;
    UISheetPresentationController *sheet = vc.sheetPresentationController;
    UISheetPresentationControllerDetent *tall = [UISheetPresentationControllerDetent
        customDetentWithIdentifier:@"tall"
                          resolver:^CGFloat(id<UISheetPresentationControllerDetentResolutionContext> context) {
                              // In landscape the system has no half height, so a half sheet is this high too.
                              if (half && context.containerTraitCollection.verticalSizeClass != UIUserInterfaceSizeClassCompact)
                                  return UISheetPresentationControllerDetentInactive;
                              return context.maximumDetentValue * kGlassHeight;
                          }];
    sheet.detents = half ? @[UISheetPresentationControllerDetent.mediumDetent, tall, UISheetPresentationControllerDetent.largeDetent] : @[tall];
    sheet.prefersGrabberVisible = half;
    sheet.prefersScrollingExpandsWhenScrolledToEdge = NO; // a short drag scrolls a long list
    sheet.prefersEdgeAttachedInCompactHeight = YES;       // a sheet in landscape too, not the whole screen
}
void HeatGlassSheet(UIViewController *vc) { Sheet(vc, NO); }
void HeatGlassHalfSheet(UIViewController *vc) { Sheet(vc, YES); }

// What glass was before iOS 26.
static UIVisualEffect *Blur(void) { return [UIBlurEffect effectWithStyle:UIBlurEffectStyleSystemThickMaterialDark]; }

void HeatGlassBackdrop(UIViewController *vc) {
    if (@available(iOS 26.0, *)) return; // the sheet itself is glass
    vc.view.backgroundColor = UIColor.clearColor;
    UIVisualEffectView *back = [[UIVisualEffectView alloc] initWithEffect:Blur()];
    back.frame = vc.view.bounds;
    back.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [vc.view insertSubview:back atIndex:0];
}

UIVisualEffectView *HeatGlassBox(CGFloat radius) {
    UIVisualEffectView *box = [UIVisualEffectView new];
    if (@available(iOS 26.0, *)) {
        box.effect = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
        box.cornerConfiguration = [UICornerConfiguration configurationWithUniformRadius:[UICornerRadius fixedRadius:radius]];
    } else {
        box.effect = Blur();
        box.layer.cornerRadius = radius;
        box.layer.cornerCurve = kCACornerCurveContinuous;
        box.clipsToBounds = YES;
    }
    return box;
}

#pragma mark - The top

UIImage *HeatSheetSymbol(NSString *name) {
    return [UIImage systemImageNamed:name withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:16 weight:UIImageSymbolWeightSemibold]];
}

UIView *HeatSheetHeader(UIViewController *vc, NSArray<UIView *> *right) {
    __weak UIViewController *weakVc = vc;
    UIView *close = HeatSheetHeaderButton(HeatSheetSymbol(@"xmark"), @"Close", HeatPadB, @"Back",
                                          ^{ [weakVc dismissViewControllerAnimated:YES completion:nil]; });
    UILabel *title = HeatBody(vc.title);
    title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    title.accessibilityTraits = UIAccessibilityTraitHeader;
    // In the middle, but never under the buttons, which are wide with a controller: it moves over, then gets smaller.
    title.numberOfLines = 1;
    title.adjustsFontSizeToFitWidth = YES;
    title.minimumScaleFactor = 0.7;
    [title setContentCompressionResistancePriority:740 forAxis:UILayoutConstraintAxisHorizontal];
    UIStackView *actions = [[UIStackView alloc] initWithArrangedSubviews:right];
    actions.spacing = 8;
    for (UIView *view in @[close, title, actions]) {
        view.translatesAutoresizingMaskIntoConstraints = NO;
        [vc.view addSubview:view];
    }
    UILayoutGuide *safe = vc.view.safeAreaLayoutGuide;
    NSLayoutConstraint *middle = [title.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor];
    middle.priority = 700;
    if (right.count) [title.trailingAnchor constraintLessThanOrEqualToAnchor:actions.leadingAnchor constant:-8].active = YES;
    [NSLayoutConstraint activateConstraints:@[
        [close.topAnchor constraintEqualToAnchor:safe.topAnchor constant:16],
        [close.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:18],
        middle,
        [title.leadingAnchor constraintGreaterThanOrEqualToAnchor:close.trailingAnchor constant:8],
        [title.trailingAnchor constraintLessThanOrEqualToAnchor:safe.trailingAnchor constant:-18],
        [title.centerYAnchor constraintEqualToAnchor:close.centerYAnchor],
        [actions.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-18],
        [actions.centerYAnchor constraintEqualToAnchor:close.centerYAnchor],
    ]];
    return close;
}

// 44 pt high: round with only an icon, rounded with a title. One that can't be used is flat and paler.
static UIButton *GlassButton(UIImage *icon, NSString *title, NSDirectionalEdgeInsets insets, void (^tapped)(void)) {
    UIButtonConfiguration *style;
    if (!tapped) {
        style = [UIButtonConfiguration plainButtonConfiguration];
        style.background.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
        style.background.backgroundColorTransformer = ^(UIColor *color) { return color; };
    } else if (@available(iOS 26.0, *)) {
        style = [UIButtonConfiguration glassButtonConfiguration];
    } else {
        style = [UIButtonConfiguration grayButtonConfiguration];
    }
    style.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
    style.baseForegroundColor = [UIColor colorWithWhite:1 alpha:tapped ? 1 : 0.35];
    UIColor *ink = style.baseForegroundColor;
    style.image = icon;
    style.imageColorTransformer = ^(UIColor *color) { return ink; };
    style.contentInsets = insets;
    if (title) {
        style.title = title;
        style.titleTextAttributesTransformer = ^(NSDictionary<NSAttributedStringKey, id> *now) {
            NSMutableDictionary *text = [now mutableCopy];
            text[NSFontAttributeName] = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
            text[NSForegroundColorAttributeName] = ink;
            return (NSDictionary<NSAttributedStringKey, id> *)text;
        };
        style.titleLineBreakMode = NSLineBreakByTruncatingTail;
        style.imagePadding = 7;
    }
    UIAction *action = tapped ? [UIAction actionWithHandler:^(UIAction *a) { tapped(); }] : nil;
    UIButton *button = [UIButton buttonWithConfiguration:style primaryAction:action];
    button.tintColor = UIColor.whiteColor;
    button.enabled = tapped != nil;
    [button.heightAnchor constraintEqualToConstant:44].active = YES;
    [button.widthAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    return button;
}

// The two looks of a button at a sheet's top: one of them shows.
@interface HeatPadSwap : UIStackView
@end
@implementation HeatPadSwap
- (void)choose {
    const BOOL pad = HeatPadConnected();
    self.arrangedSubviews[0].hidden = pad;
    self.arrangedSubviews[1].hidden = !pad;
}
@end

UIView *HeatSheetHeaderButton(UIImage *icon, NSString *title, HeatPadKey key, NSString *padTitle, void (^tapped)(void)) {
    UIButton *touch = GlassButton(icon, icon ? nil : title,
                                  icon ? NSDirectionalEdgeInsetsZero : NSDirectionalEdgeInsetsMake(0, 18, 0, 18), tapped);
    touch.accessibilityLabel = title;
    if (icon) [touch.widthAnchor constraintEqualToConstant:44].active = YES;
    UIButton *pad = GlassButton(nil, padTitle, NSDirectionalEdgeInsetsMake(0, 13, 0, 16), tapped);
    __weak UIButton *weakPad = pad;
    const BOOL usable = tapped != nil;
    HeatPadKeepIcon(pad, ^{
        UIButtonConfiguration *now = weakPad.configuration;
        UIImage *glyph = HeatPadIcon(key, 19);
        now.image = usable ? glyph : [glyph imageWithTintColor:[UIColor colorWithWhite:1 alpha:0.35]
                                                 renderingMode:UIImageRenderingModeAlwaysOriginal];
        weakPad.configuration = now;
    });
    pad.padKey = key;
    HeatPadSwap *both = [[HeatPadSwap alloc] initWithArrangedSubviews:@[touch, pad]];
    [NSNotificationCenter.defaultCenter addObserver:both selector:@selector(choose) name:HeatPadChanged object:nil];
    [both choose];
    both.padSkip = YES;
    return both;
}

#pragma mark - The bottom

static NSDictionary<NSAttributedStringKey, id> *(^White(void))(NSDictionary<NSAttributedStringKey, id> *) {
    return ^(NSDictionary<NSAttributedStringKey, id> *now) {
        NSMutableDictionary *text = [now mutableCopy];
        text[NSFontAttributeName] = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
        text[NSForegroundColorAttributeName] = UIColor.whiteColor;
        return (NSDictionary<NSAttributedStringKey, id> *)text;
    };
}

UIButton *HeatSheetButton(NSString *title, UIImage *icon, BOOL primary, void (^tapped)(void)) {
    UIButtonConfiguration *on;
    if (!primary) {
        if (@available(iOS 26.0, *)) on = [UIButtonConfiguration glassButtonConfiguration];
        else on = [UIButtonConfiguration grayButtonConfiguration];
    } else {
        // A plain button with the glass behind it, as in ProStreet: the system's own prominent one changes the colours it is given.
        on = [UIButtonConfiguration plainButtonConfiguration];
        if (@available(iOS 26.0, *)) {
            UIGlassEffect *glass = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
            glass.tintColor = HeatAccent();
            UIVisualEffectView *back = [[UIVisualEffectView alloc] initWithEffect:glass];
            back.cornerConfiguration = [UICornerConfiguration capsuleConfiguration];
            back.userInteractionEnabled = NO;
            on.background.customView = back;
        } else {
            on.background.backgroundColor = HeatAccent();
            on.background.backgroundColorTransformer = ^(UIColor *color) { return color; };
        }
    }
    // One that is off: flat and paler, with the same text.
    UIButtonConfiguration *off = [UIButtonConfiguration plainButtonConfiguration];
    off.background.backgroundColor = primary ? [HeatAccent() colorWithAlphaComponent:0.45] : [UIColor colorWithWhite:1 alpha:0.12];
    off.background.backgroundColorTransformer = ^(UIColor *color) { return color; };
    for (UIButtonConfiguration *style in @[on, off]) {
        style.cornerStyle = UIButtonConfigurationCornerStyleCapsule;
        style.baseForegroundColor = UIColor.whiteColor;
        style.title = title;
        style.titleTextAttributesTransformer = White();
        style.titleLineBreakMode = NSLineBreakByTruncatingTail;
        style.image = icon;
        style.imageColorTransformer = ^(UIColor *color) { return UIColor.whiteColor; };
        style.imagePadding = 8;
        style.contentInsets = NSDirectionalEdgeInsetsMake(0, 18, 0, 18);
    }
    UIButton *button = [UIButton buttonWithConfiguration:on primaryAction:[UIAction actionWithHandler:^(UIAction *action) { tapped(); }]];
    button.tintColor = UIColor.whiteColor;
    __block BOOL was = YES;
    button.configurationUpdateHandler = ^(UIButton *me) {
        if (primary) { // the system's glass buttons grow a little under the finger too
            const CGAffineTransform size = me.highlighted ? CGAffineTransformMakeScale(1.04, 1.04) : CGAffineTransformIdentity;
            if (!CGAffineTransformEqualToTransform(me.transform, size))
                [UIView animateWithDuration:0.15 delay:0 options:UIViewAnimationOptionAllowUserInteraction | UIViewAnimationOptionBeginFromCurrentState
                                 animations:^{ me.transform = size; } completion:nil];
        }
        if (me.enabled == was) return;
        was = me.enabled;
        me.configuration = was ? on : off;
    };
    [button.heightAnchor constraintEqualToConstant:44].active = YES;
    [button.widthAnchor constraintGreaterThanOrEqualToConstant:primary ? 100 : 44].active = YES;
    return button;
}
