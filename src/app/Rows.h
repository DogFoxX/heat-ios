#import "PadNav.h"

// What the pages of Settings are made of (docs/DESIGN.md, "Settings"), as in ProStreet.

UIStackView *HeatPage(UIScrollView *scroll);                       // a page's sections, under each other
UIStackView *HeatSection(UIStackView *page, NSString *title);      // a section: its rows, in a box
UIView *HeatDivider(void);                                         // between two rows

// A setting with a list to choose from. Its name, the choice in the accent colour and what it means.
// `values` are what `picked` gets, `names` what they are called. The row shows the new choice by itself.
HeatMenuButton *HeatDropdown(NSString *title, NSArray<NSString *> *values, NSArray<NSString *> *names, NSString *chosen,
                             NSString *help, void (^picked)(NSString *value));
// The same, with values that can't be chosen now because of the memory they take: greyed out in the list.
HeatMenuButton *HeatDropdownWithout(NSArray<NSString *> *too_much, NSString *title, NSArray<NSString *> *values,
                                    NSArray<NSString *> *names, NSString *chosen, NSString *help, void (^picked)(NSString *value));
// A row that opens something, in the system's blue. `tapped` gets the button.
UIButton *HeatLink(NSString *title, void (^tapped)(UIButton *button));
// A setting that is on or off.
UIView *HeatToggle(NSString *title, NSString *help, BOOL on, void (^flipped)(BOOL on));
NSString *HeatFlippedNow(void); // the title of the one whose `flipped` runs now
// A number in steps, with its name and value over it ("Render Scale 100%"; `format` gets the number). `moved` is
// called while it moves, `done` once when it is let go. `help` may be nil; it is under the slider.
UIView *HeatSlider(NSString *title, NSString *format, int from, int to, int step, int value, UILabel *help,
                   void (^moved)(int value), void (^done)(int value));
// The same with any text over it.
UIView *HeatSliderWithText(NSString *title, NSString *(^text)(int value), int from, int to, int step, int value, UILabel *help,
                           void (^moved)(int value), void (^done)(int value));
// "Rumble strength 1.5". It saves itself; `moved` may be nil.
UIView *HeatRumbleSlider(void (^moved)(void));
// A row that opens a screen of its own.
UIButton *HeatOpenRow(NSString *title, NSString *help, void (^tapped)(void));
// It can't be changed now: greyed out, still showing what it is.
void HeatGreyOut(UIView *row);
