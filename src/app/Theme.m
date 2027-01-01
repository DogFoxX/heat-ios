#import "Theme.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations" // the insets of buttons without a configuration (Theme.h)

static UIColor *RGB(uint32_t hex) {
    return [UIColor colorWithRed:(hex >> 16 & 0xFF) / 255.0 green:(hex >> 8 & 0xFF) / 255.0 blue:(hex & 0xFF) / 255.0 alpha:1];
}

UIColor *HeatAccent(void) { return RGB(0xE6007E); }
UIColor *HeatCaptionGrey(void) { return RGB(0xACB4BE); }
UIColor *HeatBackground(void) { return RGB(0x1E1E1E); }
UIColor *HeatCardColor(void) { return RGB(0x2F3541); }

static UILabel *Label(NSString *text, CGFloat size, UIFontWeight weight, UIColor *color) {
    UILabel *label = [UILabel new];
    label.text = text;
    label.font = [UIFont systemFontOfSize:size weight:weight];
    label.textColor = color;
    label.numberOfLines = 0;
    return label;
}

UILabel *HeatBody(NSString *text) { return Label(text, 15, UIFontWeightRegular, UIColor.whiteColor); }
UILabel *HeatHelp(NSString *text) { return Label(text, 13, UIFontWeightRegular, [UIColor colorWithWhite:1 alpha:0.55]); }

UILabel *HeatCaption(NSString *text) {
    UILabel *label = Label(text.uppercaseString, 13, UIFontWeightSemibold, HeatCaptionGrey());
    label.accessibilityLabel = text;
    return label;
}

UIStackView *HeatColumn(NSArray<UIView *> *views, CGFloat spacing) {
    UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:views];
    stack.axis = UILayoutConstraintAxisVertical;
    stack.spacing = spacing;
    return stack;
}

UIStackView *HeatFact(NSString *caption, UILabel *value, UIStackViewAlignment alignment) {
    value.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
    value.textColor = HeatAccent();
    UIStackView *fact = HeatColumn(@[HeatCaption(caption), value], 3);
    fact.alignment = alignment;
    for (UILabel *label in fact.arrangedSubviews) {
        label.numberOfLines = 1;
        [label setContentCompressionResistancePriority:UILayoutPriorityRequired forAxis:UILayoutConstraintAxisHorizontal];
    }
    return fact;
}

UIButton *HeatButton(NSString *title, BOOL primary) {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeCustom];
    [button setTitle:title forState:UIControlStateNormal];
    button.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightSemibold];
    button.contentEdgeInsets = UIEdgeInsetsMake(8, 14, 8, 14);
    button.tintColor = UIColor.whiteColor; // its icon, if it has one
    button.layer.cornerRadius = 16;
    button.layer.cornerCurve = kCACornerCurveContinuous;
    UIColor *white = UIColor.whiteColor;
    [button setTitleColor:white forState:UIControlStateNormal];
    [button setTitleColor:[white colorWithAlphaComponent:0.5] forState:UIControlStateHighlighted];
    [button setTitleColor:[white colorWithAlphaComponent:0.35] forState:UIControlStateDisabled];
    HeatStyleChoice(button, primary);
    return button;
}

void HeatStyleChoice(UIButton *button, BOOL selected) {
    button.backgroundColor = selected ? HeatAccent() : UIColor.clearColor;
}

NSString *HeatVersion(void) {
    return [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"] ?: @"";
}
