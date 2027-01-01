#import <UIKit/UIKit.h>

// An alert: the system's, or while a controller is connected one of our own like it (nothing can press
// the buttons of the system's). The choice with the style "cancel", or else the last one, is where the
// outline starts and what B presses.
@interface HeatAlert : NSObject
- (instancetype)initWithTitle:(NSString *)title message:(NSString *)message;
- (void)add:(NSString *)title style:(UIAlertActionStyle)style handler:(void (^)(void))handler;
- (UIViewController *)controller; // what to show
@property(nonatomic, copy) NSString *preferred; // the choice with this title is in the accent colour (the system's alert: bold)
// The message with pictures in it (a controller's button): then it is always our own alert, as the system's shows only
// text. VoiceOver still reads the plain one.
@property(nonatomic, copy) NSAttributedString *attributedMessage;
@end
