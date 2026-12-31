#import <UIKit/UIKit.h>

// The Settings sheet (docs/DESIGN.md, "Settings"): its tabs, and a page for each.
@interface HeatSettings : UIViewController
@property(nonatomic, copy) void (^closed)(void); // the sheet is gone
@end
