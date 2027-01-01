#import "Profiles.h"
#import <UIKit/UIKit.h>

// A profile's card: its name, then cash and reputation, or only when it was saved (`lastSaved`), and
// `bottom` under it. `wide`: the name and the rest in one line.
UIView *HeatProfileCard(HeatProfile *profile, BOOL lastSaved, BOOL wide, UIColor *background, UIView *bottom);
// An empty one with `views` under each other.
UIView *HeatCard(NSArray<UIView *> *views, UIColor *background);
// Two buttons side by side, half of the card each.
UIView *HeatCardButtons(UIButton *left, UIButton *right);

// Over `from`; what changes is told by HeatProfileChanged.
void HeatAskForNewProfile(UIViewController *from);
void HeatImportProfiles(UIViewController *from); // lets a .zip be chosen

// "Profile Manager": a sheet with all the profiles' cards, to select, add, delete, export and import.
@interface HeatProfileManager : UIViewController
@end
