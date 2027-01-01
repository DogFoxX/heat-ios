#import "Alert.h"
#import "PadNav.h"
#import "Sheet.h"
#import "Theme.h"

@interface HeatAlertChoice : NSObject
@property(nonatomic, copy) NSString *title;
@property(nonatomic) UIAlertActionStyle style;
@property(nonatomic, copy) void (^handler)(void);
@end
@implementation HeatAlertChoice
@end

@interface HeatPadAlert : UIViewController
- (instancetype)initWithTitle:(NSString *)title message:(NSString *)message choices:(NSArray<HeatAlertChoice *> *)choices;
@property(nonatomic, copy) NSString *preferred;
@property(nonatomic, copy) NSAttributedString *attributedMessage;
@end

@implementation HeatPadAlert {
    NSString *_message;
    NSArray<HeatAlertChoice *> *_choices;
}

- (instancetype)initWithTitle:(NSString *)title message:(NSString *)message choices:(NSArray<HeatAlertChoice *> *)choices {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = title;
        _message = [message copy];
        _choices = [choices copy];
        self.modalPresentationStyle = UIModalPresentationOverFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}

- (UIButton *)button:(HeatAlertChoice *)choice {
    UIButton *button = HeatButton(choice.title, NO);
    if (choice.style == UIAlertActionStyleDestructive) [button setTitleColor:UIColor.systemRedColor forState:UIControlStateNormal];
    button.backgroundColor = [choice.title isEqualToString:_preferred] ? HeatAccent() : [UIColor colorWithWhite:1 alpha:0.14];
    button.layer.cornerRadius = 22;
    [button.heightAnchor constraintEqualToConstant:44].active = YES;
    void (^handler)(void) = choice.handler;
    __weak HeatPadAlert *weakSelf = self;
    [button addAction:[UIAction actionWithHandler:^(UIAction *action) {
        HeatPadAlert *me = weakSelf;
        if (!me || me.isBeingDismissed) return;
        [me dismissViewControllerAnimated:YES completion:^{ if (handler) handler(); }];
    }] forControlEvents:UIControlEventTouchUpInside];
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.45];
    self.view.accessibilityViewIsModal = YES;
    UILabel *title = HeatBody(self.title), *message = HeatBody(_message);
    title.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    message.textColor = [UIColor colorWithWhite:1 alpha:0.8];
    if (_attributedMessage) {
        message.attributedText = _attributedMessage;
        message.accessibilityLabel = _message;
    }

    UIStackView *buttons = [UIStackView new];
    buttons.spacing = 10;
    buttons.distribution = UIStackViewDistributionFillEqually;
    if (_choices.count > 2) buttons.axis = UILayoutConstraintAxisVertical;
    HeatAlertChoice *safe = _choices.lastObject;
    for (HeatAlertChoice *choice in _choices)
        if (choice.style == UIAlertActionStyleCancel) safe = choice;
    for (HeatAlertChoice *choice in _choices) {
        UIButton *button = [self button:choice];
        if (choice == safe) {
            button.padFirst = YES;
            button.padKey = HeatPadB;
        }
        [buttons addArrangedSubview:button];
    }

    UIStackView *all = [[UIStackView alloc] initWithArrangedSubviews:@[title, message, buttons]];
    all.axis = UILayoutConstraintAxisVertical;
    all.spacing = 8;
    [all setCustomSpacing:20 afterView:message];
    UIScrollView *scroll = [UIScrollView new]; // for a long message in landscape
    UIVisualEffectView *glass = HeatGlassBox(32);
    [scroll addSubview:all];
    [self.view addSubview:glass];
    [self.view addSubview:scroll];
    for (UIView *view in @[glass, scroll, all]) view.translatesAutoresizingMaskIntoConstraints = NO;
    UILayoutGuide *safeArea = self.view.safeAreaLayoutGuide, *content = scroll.contentLayoutGuide;
    NSLayoutConstraint *natural = [scroll.heightAnchor constraintEqualToAnchor:all.heightAnchor constant:40];
    natural.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.centerXAnchor constraintEqualToAnchor:safeArea.centerXAnchor],
        [scroll.centerYAnchor constraintEqualToAnchor:safeArea.centerYAnchor],
        [scroll.widthAnchor constraintEqualToConstant:310],
        [scroll.heightAnchor constraintLessThanOrEqualToAnchor:safeArea.heightAnchor constant:-24],
        natural,
        [glass.topAnchor constraintEqualToAnchor:scroll.topAnchor],
        [glass.bottomAnchor constraintEqualToAnchor:scroll.bottomAnchor],
        [glass.leadingAnchor constraintEqualToAnchor:scroll.leadingAnchor],
        [glass.trailingAnchor constraintEqualToAnchor:scroll.trailingAnchor],
        [all.topAnchor constraintEqualToAnchor:content.topAnchor constant:22],
        [all.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-18],
        [all.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:18],
        [all.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-18],
        [all.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor constant:-36],
    ]];
}

// Over the game: turned as it is.
- (UIInterfaceOrientationMask)supportedInterfaceOrientations {
    UIViewController *under = self.presentingViewController;
    return under ? under.supportedInterfaceOrientations : super.supportedInterfaceOrientations;
}
@end

@implementation HeatAlert {
    NSString *_title, *_message;
    NSMutableArray<HeatAlertChoice *> *_choices;
}

- (instancetype)initWithTitle:(NSString *)title message:(NSString *)message {
    if ((self = [super init])) {
        _title = [title copy];
        _message = [message copy];
        _choices = [NSMutableArray array];
    }
    return self;
}

- (void)add:(NSString *)title style:(UIAlertActionStyle)style handler:(void (^)(void))handler {
    HeatAlertChoice *choice = [HeatAlertChoice new];
    choice.title = title;
    choice.style = style;
    choice.handler = handler;
    [_choices addObject:choice];
}

- (UIViewController *)controller {
    if (HeatPadConnected() || _attributedMessage) {
        HeatPadAlert *ours = [[HeatPadAlert alloc] initWithTitle:_title message:_message choices:_choices];
        ours.preferred = _preferred;
        ours.attributedMessage = _attributedMessage;
        return ours;
    }
    UIAlertController *alert = [UIAlertController alertControllerWithTitle:_title message:_message
                                                            preferredStyle:UIAlertControllerStyleAlert];
    for (HeatAlertChoice *choice in _choices) {
        void (^handler)(void) = choice.handler;
        UIAlertAction *action = [UIAlertAction actionWithTitle:choice.title style:choice.style
                                                       handler:^(UIAlertAction *tapped) { if (handler) handler(); }];
        [alert addAction:action];
        if ([choice.title isEqualToString:_preferred]) alert.preferredAction = action;
    }
    return alert;
}
@end
