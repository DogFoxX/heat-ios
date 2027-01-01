#import "Rows.h"
#import "Store.h"
#import "Theme.h"

static UIStackView *Column(CGFloat spacing) {
    UIStackView *stack = [UIStackView new];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = spacing;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    return stack;
}

UIStackView *HeatPage(UIScrollView *scroll) {
    UIStackView *page = Column(8);
    [scroll addSubview:page];
    UILayoutGuide *content = scroll.contentLayoutGuide, *frame = scroll.frameLayoutGuide;
    [NSLayoutConstraint activateConstraints:@[
        [page.topAnchor constraintEqualToAnchor:content.topAnchor],
        [page.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-16],
        [page.leadingAnchor constraintEqualToAnchor:frame.leadingAnchor constant:16],
        [page.trailingAnchor constraintEqualToAnchor:frame.trailingAnchor constant:-16],
    ]];
    return page;
}

UIStackView *HeatSection(UIStackView *page, NSString *title) {
    if (page.arrangedSubviews.count) [page setCustomSpacing:20 afterView:page.arrangedSubviews.lastObject];
    UILabel *header = HeatBody(title);
    header.font = [UIFont systemFontOfSize:17 weight:UIFontWeightSemibold];
    header.accessibilityTraits = UIAccessibilityTraitHeader;
    UIStackView *inset = [[UIStackView alloc] initWithArrangedSubviews:@[header]];
    inset.layoutMargins = UIEdgeInsetsMake(0, 4, 0, 4);
    inset.layoutMarginsRelativeArrangement = YES;
    UIView *box = [UIView new];
    box.backgroundColor = [HeatBackground() colorWithAlphaComponent:0.5]; // the sheet's glass shows through
    box.layer.cornerRadius = 16;
    box.layer.cornerCurve = kCACornerCurveContinuous;
    UIStackView *rows = Column(14);
    [box addSubview:rows];
    [NSLayoutConstraint activateConstraints:@[
        [rows.topAnchor constraintEqualToAnchor:box.topAnchor constant:16],
        [rows.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-16],
        [rows.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:18],
        [rows.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-18],
    ]];
    [page addArrangedSubview:inset];
    [page addArrangedSubview:box];
    return rows;
}

UIView *HeatDivider(void) {
    UIView *line = [UIView new];
    line.backgroundColor = [UIColor colorWithWhite:1 alpha:0.08];
    [line.heightAnchor constraintEqualToConstant:1].active = YES;
    return line;
}

// The choice in the row and its tick in the list. Picking another one shows it at once, whatever `picked` does.
static void ShowChoice(HeatMenuButton *button, UILabel *choice, NSArray<NSString *> *values, NSArray<NSString *> *names,
                       NSArray<NSString *> *too_much, NSUInteger now, void (^picked)(NSString *)) {
    choice.text = button.accessibilityValue = now == NSNotFound ? @"—" : names[now];
    __weak HeatMenuButton *weakButton = button;
    __weak UILabel *weakChoice = choice;
    NSMutableArray<UIMenuElement *> *items = [NSMutableArray array];
    [values enumerateObjectsUsingBlock:^(NSString *value, NSUInteger i, BOOL *stop) {
        UIAction *item = [UIAction actionWithTitle:names[i] image:nil identifier:nil handler:^(UIAction *action) {
            HeatMenuButton *row = weakButton;
            if (row) ShowChoice(row, weakChoice, values, names, too_much, i, picked);
            picked(value);
        }];
        item.state = i == now ? UIMenuElementStateOn : UIMenuElementStateOff;
        if ([too_much containsObject:value]) {
            item.attributes = UIMenuElementAttributesDisabled;
            item.subtitle = @"Needs more memory";
        }
        [items addObject:item];
    }];
    button.menu = [UIMenu menuWithTitle:@"" children:items];
}

HeatMenuButton *HeatDropdown(NSString *title, NSArray<NSString *> *values, NSArray<NSString *> *names, NSString *chosen,
                             NSString *help, void (^picked)(NSString *)) {
    return HeatDropdownWithout(@[], title, values, names, chosen, help, picked);
}

HeatMenuButton *HeatDropdownWithout(NSArray<NSString *> *too_much, NSString *title, NSArray<NSString *> *values,
                                    NSArray<NSString *> *names, NSString *chosen, NSString *help, void (^picked)(NSString *)) {
    UILabel *name = HeatBody(title);
    name.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    UILabel *choice = HeatBody(@"");
    choice.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
    choice.textColor = HeatAccent();
    choice.numberOfLines = 1;
    UIImage *arrows = [UIImage systemImageNamed:@"chevron.up.chevron.down" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:12 weight:UIImageSymbolWeightSemibold]];
    UIImageView *chevron = [[UIImageView alloc] initWithImage:[arrows imageWithTintColor:UIColor.whiteColor
                                                                           renderingMode:UIImageRenderingModeAlwaysOriginal]];
    for (UIView *view in @[choice, chevron]) {
        [view setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
        [view setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    }
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[name, choice, chevron]];
    row.alignment = UIStackViewAlignmentCenter;
    row.spacing = 12;
    [row setCustomSpacing:6 afterView:choice];
    [row.heightAnchor constraintGreaterThanOrEqualToConstant:32].active = YES;

    HeatMenuButton *button = [[HeatMenuButton alloc] initWithRow:row];
    button.isAccessibilityElement = YES;
    button.accessibilityLabel = title;
    ShowChoice(button, choice, values, names, too_much, [values indexOfObject:chosen], picked);
    button.showsMenuAsPrimaryAction = YES;
    if (help) [button addHelp:HeatHelp(help)];
    return button;
}

UIButton *HeatLink(NSString *title, void (^tapped)(UIButton *)) {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
    [button setTitle:title forState:UIControlStateNormal];
    // Its own colours: the launcher's tint is dimmed under a sheet.
    [button setTitleColor:UIColor.systemBlueColor forState:UIControlStateNormal];
    [button setTitleColor:[UIColor colorWithWhite:1 alpha:0.4] forState:UIControlStateDisabled];
    button.titleLabel.font = [UIFont systemFontOfSize:16];
    button.contentHorizontalAlignment = UIControlContentHorizontalAlignmentLeading;
    [button addAction:[UIAction actionWithHandler:^(UIAction *action) { tapped(action.sender); }]
        forControlEvents:UIControlEventTouchUpInside];
    return button;
}

static NSString *g_flipped;
NSString *HeatFlippedNow(void) { return g_flipped; }

UIView *HeatToggle(NSString *title, NSString *help, BOOL on, void (^flipped)(BOOL)) {
    UILabel *name = HeatBody(title);
    name.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    UIStackView *text = Column(2);
    [text addArrangedSubview:name];
    if (help) [text addArrangedSubview:HeatHelp(help)];
    UISwitch *control = [UISwitch new];
    control.accessibilityLabel = title;
    control.on = on;
    control.onTintColor = HeatAccent();
    control.thumbTintColor = UIColor.whiteColor;
    [control addAction:[UIAction actionWithHandler:^(UIAction *action) {
        g_flipped = title;
        flipped([action.sender isOn]);
        g_flipped = nil;
    }]
        forControlEvents:UIControlEventValueChanged];
    [control setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[text, control]];
    row.alignment = UIStackViewAlignmentCenter;
    row.spacing = 12;
    return row;
}

UIView *HeatSlider(NSString *title, NSString *format, int from, int to, int step, int value, UILabel *help,
                   void (^moved)(int), void (^done)(int)) {
    return HeatSliderWithText(title, ^(int v) {
        return [NSString stringWithFormat:@"%@ %@", title, [format stringByReplacingOccurrencesOfString:@"#" withString:@(v).stringValue]];
    }, from, to, step, value, help, moved, done);
}

UIView *HeatSliderWithText(NSString *title, NSString *(^text)(int), int from, int to, int step, int value, UILabel *help,
                           void (^moved)(int), void (^done)(int)) {
    UILabel *name = HeatBody(text(value));
    [name setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisVertical];
    UISlider *slider = [UISlider new];
    slider.accessibilityLabel = title;
    slider.minimumValue = from;
    slider.maximumValue = to;
    slider.value = value;
    slider.padStep = step;
    slider.minimumTrackTintColor = HeatAccent();
    slider.thumbTintColor = UIColor.whiteColor;
    [slider.heightAnchor constraintGreaterThanOrEqualToConstant:44].active = YES;
    __block int now = value;
    [slider addAction:[UIAction actionWithHandler:^(UIAction *action) {
        UISlider *sender = action.sender;
        const int v = MIN(MAX((int)lroundf(sender.value / step) * step, from), to);
        if (!sender.tracking) sender.value = v; // a controller or VoiceOver: there is no letting go
        if (v == now) return;
        now = v;
        name.text = text(v);
        if (moved) moved(v);
        if (!sender.tracking && done) done(v);
    }] forControlEvents:UIControlEventValueChanged];
    [slider addAction:[UIAction actionWithHandler:^(UIAction *action) {
        ((UISlider *)action.sender).value = now;
        if (done) done(now);
    }] forControlEvents:UIControlEventTouchUpInside | UIControlEventTouchUpOutside | UIControlEventTouchCancel];
    UIStackView *row = Column(10);
    [row addArrangedSubview:name];
    [row addArrangedSubview:slider];
    if (help) {
        [row setCustomSpacing:4 afterView:slider];
        [row addArrangedSubview:help];
    }
    return row;
}

UIView *HeatRumbleSlider(void (^moved)(void)) {
    const int now = (int)lround(HeatSetting(HeatRumbleStrengthSetting).doubleValue * 2); // in halves
    return HeatSliderWithText(@"Rumble strength", ^(int halves) {
        return [@"Rumble strength " stringByAppendingString:HeatRumbleStrengthText(halves)];
    }, 0, 32, 1, now, nil, ^(int halves) {
        HeatMoveSetting(HeatRumbleStrengthSetting, HeatRumbleStrengthText(halves));
        if (moved) moved();
    }, ^(int halves) { HeatSaveSettings(); });
}

UIButton *HeatOpenRow(NSString *title, NSString *help, void (^tapped)(void)) {
    UILabel *name = HeatBody(title);
    name.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    UIStackView *text = Column(2);
    [text addArrangedSubview:name];
    if (help) [text addArrangedSubview:HeatHelp(help)];
    UIImageView *chevron = [[UIImageView alloc] initWithImage:[UIImage systemImageNamed:@"chevron.right" withConfiguration:
        [UIImageSymbolConfiguration configurationWithPointSize:14 weight:UIImageSymbolWeightSemibold]]];
    chevron.tintColor = [UIColor colorWithWhite:1 alpha:0.55];
    [chevron setContentHuggingPriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    UIStackView *row = [[UIStackView alloc] initWithArrangedSubviews:@[text, chevron]];
    row.alignment = UIStackViewAlignmentCenter;
    row.spacing = 12;
    HeatMenuButton *button = [[HeatMenuButton alloc] initWithRow:row];
    button.isAccessibilityElement = YES;
    button.accessibilityLabel = title;
    button.accessibilityHint = help;
    [button addAction:[UIAction actionWithHandler:^(UIAction *action) { tapped(); }] forControlEvents:UIControlEventTouchUpInside];
    return button;
}

void HeatGreyOut(UIView *row) {
    if ([row isKindOfClass:UIControl.class]) {
        ((UIControl *)row).enabled = NO;
        row.alpha = 0.4;
        return;
    }
    for (UIView *view in row.subviews) {
        if ([view isKindOfClass:UISwitch.class]) ((UISwitch *)view).enabled = NO; // it dims itself
        else view.alpha = 0.4;
    }
}
