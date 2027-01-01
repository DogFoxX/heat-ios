#import "NameSheet.h"
#import "Sheet.h"
#import "Theme.h"

@implementation HeatNameSheet {
    NSString *_help;
    NSUInteger _max;
    NSString *(^_create)(NSString *);
    UIScrollView *_scroll;
    UITextField *_field;
    UILabel *_problem;
    UIButton *_go;
    UIStackView *_line;   // the field, and in landscape "Continue" next to it
    UIStackView *_bottom; // "Continue" otherwise
    NSLayoutConstraint *_bottomHeight;
}

- (instancetype)initWithHelp:(NSString *)help maxLength:(NSUInteger)max create:(NSString *(^)(NSString *))create {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = @"New Profile";
        _help = [help copy];
        _max = max;
        _create = [create copy];
        HeatGlassHalfSheet(self);
    }
    return self;
}

- (UITextField *)makeField {
    UITextField *field = [UITextField new];
    field.accessibilityLabel = @"Name";
    field.attributedPlaceholder = [[NSAttributedString alloc] initWithString:@"Name" attributes:@{
        NSForegroundColorAttributeName: [UIColor colorWithWhite:1 alpha:0.45]}];
    field.font = [UIFont systemFontOfSize:16];
    field.textColor = UIColor.whiteColor;
    field.tintColor = HeatAccent();
    field.leftView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 18, 44)];
    field.leftViewMode = UITextFieldViewModeAlways;
    field.clearButtonMode = UITextFieldViewModeWhileEditing;
    field.autocorrectionType = UITextAutocorrectionTypeNo;
    field.spellCheckingType = UITextSpellCheckingTypeNo;
    field.autocapitalizationType = UITextAutocapitalizationTypeWords;
    field.keyboardType = UIKeyboardTypeASCIICapable;
    field.keyboardAppearance = UIKeyboardAppearanceDark;
    field.returnKeyType = UIReturnKeyContinue;
    field.enablesReturnKeyAutomatically = YES;
    [field.heightAnchor constraintEqualToConstant:44].active = YES;
    __weak HeatNameSheet *weakSelf = self;
    [field addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf typed]; }] forControlEvents:UIControlEventEditingChanged];
    [field addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf go]; }] forControlEvents:UIControlEventPrimaryActionTriggered];
    return field;
}

// The field in glass that answers to touches, as the system's search fields have.
- (UIView *)boxFor:(UITextField *)field {
    UIVisualEffectView *box = HeatGlassBox(22);
    if (@available(iOS 26.0, *)) {
        UIGlassEffect *glass = [UIGlassEffect effectWithStyle:UIGlassEffectStyleRegular];
        glass.interactive = YES;
        box.effect = glass;
    }
    field.translatesAutoresizingMaskIntoConstraints = NO;
    [box.contentView addSubview:field];
    [NSLayoutConstraint activateConstraints:@[
        [field.topAnchor constraintEqualToAnchor:box.topAnchor],
        [field.bottomAnchor constraintEqualToAnchor:box.bottomAnchor],
        [field.leadingAnchor constraintEqualToAnchor:box.leadingAnchor],
        [field.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-6], // the clear button, off the round end
    ]];
    return box;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HeatGlassBackdrop(self);
    UILabel *help = HeatHelp(_help);
    help.font = [UIFont systemFontOfSize:15];
    help.textColor = HeatCaptionGrey();
    _field = [self makeField];
    _problem = HeatHelp(@"");
    _problem.textColor = UIColor.systemRedColor;
    _problem.hidden = YES;

    _line = [[UIStackView alloc] initWithArrangedSubviews:@[[self boxFor:_field]]];
    _line.spacing = 10;
    UIStackView *form = HeatColumn(@[help, _line, _problem], 8);
    [form setCustomSpacing:24 afterView:help];
    _scroll = [UIScrollView new];
    [_scroll addSubview:form];

    __weak HeatNameSheet *weakSelf = self;
    _go = HeatSheetButton(@"Continue", nil, YES, ^{ [weakSelf go]; });
    [_go setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    [_go setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    _bottom = [[UIStackView alloc] initWithArrangedSubviews:@[[UIView new]]];
    _bottomHeight = [_bottom.heightAnchor constraintEqualToConstant:44];
    UIView *close = HeatSheetHeader(self, @[]);

    for (UIView *view in @[_scroll, _bottom, form]) view.translatesAutoresizingMaskIntoConstraints = NO;
    for (UIView *view in @[_scroll, _bottom]) [self.view addSubview:view];
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    // The button sits at the bottom, or right above the keyboard while it is up.
    NSLayoutConstraint *low = [_bottom.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12];
    low.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [_scroll.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:8],
        // 12 pt wider than the form on each side, so that it doesn't cut off the glass's edge.
        [_scroll.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:12],
        [_scroll.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-12],
        [_scroll.bottomAnchor constraintEqualToAnchor:_bottom.topAnchor constant:-8],
        [form.topAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.topAnchor constant:6],
        [form.bottomAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.bottomAnchor constant:-8],
        [form.leadingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.leadingAnchor constant:12],
        [form.trailingAnchor constraintEqualToAnchor:_scroll.contentLayoutGuide.trailingAnchor constant:-12],
        [form.widthAnchor constraintEqualToAnchor:_scroll.frameLayoutGuide.widthAnchor constant:-24],
        [_bottom.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:20],
        [_bottom.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-20],
        [_bottom.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20], // its round corners
        [_bottom.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.keyboardLayoutGuide.topAnchor constant:-8],
        low, _bottomHeight,
    ]];
    [self arrange];
    [self registerForTraitChanges:@[UITraitVerticalSizeClass.class] withAction:@selector(arrange)];
    [self typed];
}

// In landscape the keyboard leaves room for little more than the field, so "Continue" is next to it.
- (void)arrange {
    const BOOL sideways = self.traitCollection.verticalSizeClass == UIUserInterfaceSizeClassCompact;
    [sideways ? _line : _bottom addArrangedSubview:_go];
    _bottomHeight.constant = sideways ? 0 : 44;
}

- (void)viewIsAppearing:(BOOL)animated {
    [super viewIsAppearing:animated];
    [self arrange];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    if (_field.isFirstResponder) [_scroll scrollRectToVisible:[_field convertRect:_field.bounds toView:_scroll] animated:NO];
}

// Only what a name can have stays, and no more than fits.
- (void)typed {
    if (!_field.markedTextRange) {
        NSMutableString *kept = [NSMutableString string];
        for (NSUInteger i = 0; i < _field.text.length && kept.length < _max; i++) {
            const unichar c = [_field.text characterAtIndex:i];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') [kept appendFormat:@"%C", c];
        }
        if (![kept isEqualToString:_field.text]) _field.text = kept;
    }
    _problem.hidden = YES;
    _go.enabled = _field.text.length > 0;
}

- (void)go {
    if (!_field.text.length || self.isBeingDismissed) return;
    NSString *problem = _create(_field.text);
    if (!problem) {
        [self dismissViewControllerAnimated:YES completion:nil];
        return;
    }
    _problem.text = problem;
    _problem.hidden = NO;
    UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, problem);
}

@end
