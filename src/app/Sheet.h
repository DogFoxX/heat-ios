#import "PadNav.h"

// The launcher's pop-ups: sheets of the system's glass over it (docs/DESIGN.md, "Sheets").

// Makes `vc` such a sheet, over most of the screen. Call it from the view controller's init, and don't
// give its view a background: that hides the glass.
void HeatGlassSheet(UIViewController *vc);
// Half of it, with a grabber to pull it up.
void HeatGlassHalfSheet(UIViewController *vc);
// Behind the sheet's content; call it first in viewDidLoad.
void HeatGlassBackdrop(UIViewController *vc);
// A glass box on its own.
UIVisualEffectView *HeatGlassBox(CGFloat radius);

// The top of every sheet: a close button on the left, the title (`vc.title`) in the middle and the
// `right` buttons. Gives the close button; what comes next goes under it.
UIView *HeatSheetHeader(UIViewController *vc, NSArray<UIView *> *right);

// A button for a sheet's top, of the system's glass. While a controller is connected it is `key`'s icon
// and `padTitle`, and that button of the controller presses it. Otherwise it is `title`, or with an
// `icon` only that. `tapped` nil: it can't be used.
UIView *HeatSheetHeaderButton(UIImage *icon, NSString *title, HeatPadKey key, NSString *padTitle, void (^tapped)(void));

// A button for a sheet's bottom, of the same glass; `primary`: in the accent colour. `icon` may be nil.
UIButton *HeatSheetButton(NSString *title, UIImage *icon, BOOL primary, void (^tapped)(void));
UIImage *HeatSheetSymbol(NSString *name); // a system icon in the size for these buttons
