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

void HeatGlassSheet(UIViewController *vc) {
    vc.modalPresentationStyle = UIModalPresentationPageSheet;
    UISheetPresentationController *sheet = vc.sheetPresentationController;
    sheet.detents = @[[UISheetPresentationControllerDetent
        customDetentWithIdentifier:@"tall"
                          resolver:^CGFloat(id<UISheetPresentationControllerDetentResolutionContext> context) {
                              return context.maximumDetentValue * kGlassHeight;
                          }]];
    sheet.prefersScrollingExpandsWhenScrolledToEdge = NO; // a short drag scrolls a long list
    sheet.prefersEdgeAttachedInCompactHeight = YES;       // a sheet in landscape too, not the whole screen
}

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

UIView *HeatSheetHeader(UIViewController *vc, NSArray<UIView *> *right) {
    __weak UIViewController *weakVc = vc;
    UIImage *cross = [UIImage systemImageNamed:@"xmark" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:16 weight:UIImageSymbolWeightSemibold]];
    UIView *close = HeatSheetHeaderButton(cross, @"Close", HeatPadB, @"Back",
                                          ^{ [weakVc dismissViewControllerAnimated:YES completion:nil]; });
    UILabel *title = HeatBody(vc.title);
    title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    title.accessibilityTraits = UIAccessibilityTraitHeader;
    UIStackView *actions = [[UIStackView alloc] initWithArrangedSubviews:right];
    actions.spacing = 8;
    for (UIView *view in @[close, title, actions]) {
        view.translatesAutoresizingMaskIntoConstraints = NO;
        [vc.view addSubview:view];
    }
    UILayoutGuide *safe = vc.view.safeAreaLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [close.topAnchor constraintEqualToAnchor:safe.topAnchor constant:16],
        [close.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:18],
        [title.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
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
