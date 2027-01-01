#import <UIKit/UIKit.h>

// The launcher's look (docs/DESIGN.md): ProStreet's, with Heat's pink.
UIColor *HeatAccent(void);      // #E6007E
UIColor *HeatCaptionGrey(void); // #ACB4BE
UIColor *HeatBackground(void);  // #1E1E1E
UIColor *HeatCardColor(void);   // #2F3541: a card on it

UILabel *HeatBody(NSString *text);
UILabel *HeatHelp(NSString *text);
UILabel *HeatCaption(NSString *text); // "LAST PLAYED": what the value under it is
UIStackView *HeatColumn(NSArray<UIView *> *views, CGFloat spacing);
// A caption with its value under it, on one line each.
UIStackView *HeatFact(NSString *caption, UILabel *value, UIStackViewAlignment alignment);

// White text; a primary one is on the accent colour, always. As ProStreet's, without a
// UIButtonConfiguration: with one that doesn't update itself, iOS 27 showed no title and a blue icon.
UIButton *HeatButton(NSString *title, BOOL primary);
void HeatStyleChoice(UIButton *button, BOOL selected); // primary when selected

NSString *HeatVersion(void);
