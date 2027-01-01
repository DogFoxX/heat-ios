#import "CheckList.h"
#import "Sheet.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations" // the insets of buttons without a configuration (Theme.h)

@implementation HeatCheckList {
    NSArray<NSString *> *_names;
    NSMutableIndexSet *_checked;
    NSString *_action;
    void (^_done)(NSIndexSet *);
    NSMutableArray<UIButton *> *_rows;
    UIButton *_go;
}

- (instancetype)initWithTitle:(NSString *)title
                        names:(NSArray<NSString *> *)names
                      checked:(NSIndexSet *)checked
                       action:(NSString *)action
                         done:(void (^)(NSIndexSet *))done {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = title;
        _names = [names copy];
        _checked = [checked mutableCopy];
        _action = [action copy];
        _done = [done copy];
        _rows = [NSMutableArray array];
        HeatGlassHalfSheet(self);
    }
    return self;
}

// A line of the list: a checkmark's width on the left, then the name.
- (UIButton *)row:(NSString *)title {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:title forState:UIControlStateNormal];
    [button setTitleColor:UIColor.whiteColor forState:UIControlStateNormal];
    button.titleLabel.font = [UIFont systemFontOfSize:16];
    button.titleLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    button.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
    button.titleEdgeInsets = UIEdgeInsetsMake(0, 12, 0, -12);
    button.contentEdgeInsets = UIEdgeInsetsMake(0, 16, 0, 28);
    [button.heightAnchor constraintEqualToConstant:48].active = YES;
    return button;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HeatGlassBackdrop(self);
    UIView *close = HeatSheetHeader(self, @[]);

    UIStackView *list = [UIStackView new];
    list.axis = UILayoutConstraintAxisVertical;
    __weak HeatCheckList *weakSelf = self;
    for (NSUInteger i = 0; i < _names.count; i++) {
        UIButton *row = [self row:_names[i]];
        [row addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf tapped:i]; }] forControlEvents:UIControlEventTouchUpInside];
        [_rows addObject:row];
        [list addArrangedSubview:row];
    }
    UIScrollView *scroll = [UIScrollView new];
    [scroll addSubview:list];
    _go = HeatSheetButton(_action, nil, YES, ^{ [weakSelf finish]; });

    for (UIView *view in @[scroll, list, _go]) view.translatesAutoresizingMaskIntoConstraints = NO;
    for (UIView *view in @[scroll, _go]) [self.view addSubview:view];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    NSLayoutConstraint *low = [_go.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12];
    low.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:12],
        [scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24],
        [scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24],
        [scroll.bottomAnchor constraintEqualToAnchor:_go.topAnchor constant:-8],
        [list.topAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.topAnchor],
        [list.bottomAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.bottomAnchor],
        [list.leadingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.leadingAnchor],
        [list.trailingAnchor constraintEqualToAnchor:scroll.contentLayoutGuide.trailingAnchor],
        [list.widthAnchor constraintEqualToAnchor:scroll.frameLayoutGuide.widthAnchor],
        [_go.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-20],
        [_go.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20], // its round corners
        low,
    ]];
    [self showChecks];
}

- (void)tapped:(NSUInteger)i {
    if ([_checked containsIndex:i]) [_checked removeIndex:i];
    else [_checked addIndex:i];
    [self showChecks];
}

- (void)finish {
    if (self.isBeingDismissed) return; // tapped twice
    NSIndexSet *chosen = [_checked copy];
    void (^done)(NSIndexSet *) = _done;
    [self dismissViewControllerAnimated:YES completion:^{ done(chosen); }];
}

- (void)showChecks {
    UIImage *check = [UIImage systemImageNamed:@"checkmark" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:15 weight:UIImageSymbolWeightSemibold]];
    for (NSUInteger i = 0; i < _rows.count; i++) {
        const BOOL on = [_checked containsIndex:i];
        // A clear one keeps the names in line.
        [_rows[i] setImage:[check imageWithTintColor:on ? UIColor.whiteColor : UIColor.clearColor renderingMode:UIImageRenderingModeAlwaysOriginal]
                  forState:UIControlStateNormal];
        _rows[i].accessibilityTraits = on ? UIAccessibilityTraitButton | UIAccessibilityTraitSelected : UIAccessibilityTraitButton;
    }
    _go.enabled = _checked.count > 0;
}

@end
