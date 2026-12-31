#import <UIKit/UIKit.h>

// The launcher's look (docs/DESIGN.md): ProStreet's, with Heat's pink.
UIColor *HeatAccent(void);      // #E6007E
UIColor *HeatCaptionGrey(void); // #ACB4BE
UIColor *HeatBackground(void);  // #1E1E1E

UILabel *HeatBody(NSString *text);
UILabel *HeatHelp(NSString *text);
UILabel *HeatCaption(NSString *text); // "LAST PLAYED": what the value under it is

// White text; a primary one is on the accent colour, always. As ProStreet's, without a
// UIButtonConfiguration: with one that doesn't update itself, iOS 27 showed no title and a blue icon.
UIButton *HeatButton(NSString *title, BOOL primary);
void HeatStyleChoice(UIButton *button, BOOL selected); // primary when selected

NSString *HeatVersion(void);
