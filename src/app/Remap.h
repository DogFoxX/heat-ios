#import <UIKit/UIKit.h>

// "Remap Controls" (docs/DESIGN.md, "Controls"): which button does what while driving, as in ProStreet. The profile's,
// each in a setting of its own: "control.accelerate": "r2". Names and defaults are in runtime/game/controls.h.

FOUNDATION_EXPORT NSDictionary<NSString *, NSString *> *HeatControlDefaults(void);
FOUNDATION_EXPORT NSDictionary<NSString *, NSArray<NSString *> *> *HeatControlValues(void); // what each may be; "": nothing
FOUNDATION_EXPORT void HeatApplyControls(void); // tells the game; any time
// The sheet with all of them. A change counts at once. `closed` may be nil.
FOUNDATION_EXPORT UIViewController *HeatRemapSheet(void (^closed)(void));
