#import <UIKit/UIKit.h>

// A half sheet with a list to choose any number from, with a checkmark on the left of what is chosen, and
// the button for `action`, off while there is none. `done` runs once the sheet is gone. Closing it changes nothing.
@interface HeatCheckList : UIViewController
- (instancetype)initWithTitle:(NSString *)title
                        names:(NSArray<NSString *> *)names
                      checked:(NSIndexSet *)checked
                       action:(NSString *)action
                         done:(void (^)(NSIndexSet *checked))done;
@end
