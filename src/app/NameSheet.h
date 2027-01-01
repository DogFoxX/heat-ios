#import <UIKit/UIKit.h>

// "New Profile": asks for a name. `create` makes the profile and says what was wrong with the name, or
// nil: then the sheet closes.
@interface HeatNameSheet : UIViewController
- (instancetype)initWithHelp:(NSString *)help maxLength:(NSUInteger)max create:(NSString *(^)(NSString *name))create;
@end
