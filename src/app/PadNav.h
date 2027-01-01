#import <UIKit/UIKit.h>

// The launcher with a controller (docs/DESIGN.md, "Controller"): a white outline on the control it
// is at, moved with the D-pad or the left stick. Touch works as it does without one.

BOOL HeatPadConnected(void);
extern NSNotificationName const HeatPadChanged; // the first one was connected, or the last one has gone

// Calls `set` now and whenever the icons change between Xbox's and PlayStation's (the controller used
// last counts), as long as `owner` lives (one for each owner; `set` must hold it weakly).
void HeatPadKeepIcon(NSObject *owner, void (^set)(void));

// The controller's buttons.
typedef NS_ENUM(NSInteger, HeatPadKey) { HeatPadA = 1, HeatPadB, HeatPadX, HeatPadY, HeatPadLB, HeatPadRB,
                                          HeatPadKeyView, HeatPadKeyMenu };
UIImage *HeatPadIcon(HeatPadKey key, CGFloat size); // the connected controller's glyph, white; `size` as a font's; nil: it has none
NSString *HeatPadTitle(HeatPadKey key);             // of View and Menu: what the connected controller calls them
NSString *HeatPadName(void);                        // the connected controller's; nil: there is none
BOOL HeatPadIsPlayStation(void);
// By the names that the settings have for the controls (runtime/game/controls.h): "cross", "stick-up".
UIImage *HeatControlIcon(NSString *control, CGFloat size);
NSString *HeatControlTitle(NSString *control); // as the connected controller calls it: "A", "Cross"

@interface UIView (HeatPad)
@property(nonatomic) HeatPadKey padKey; // a button: pressed with this one, wherever the outline is
@property(nonatomic) BOOL padSkip;      // the outline doesn't go to it, or to anything in it
@property(nonatomic) BOOL padFirst;     // where the outline starts
@property(nonatomic) float padStep;     // a slider: how far left and right move it
// The outline goes around all of it, not to what is in it. A and Y press the buttons in it with those
// as their padKey. The one for Y only shows while the outline is there.
@property(nonatomic) BOOL padCard;
@property(nonatomic) BOOL padTop; // a scroll view: what the outline goes to is always scrolled to its top
@end

// A view controller over the app that reads the controller itself ("Press a button", Remap.mm): while it is in front
// the outline stays away and no button does anything.
@protocol HeatPadOwnInput <NSObject>
@end

// A button whose menu a controller can use too. With one, it gets a list of our own: nothing can
// move through the system's menu. (B also closes the system's, when a tap opened it.)
// It is a whole setting: `row` is what it shows, with the help texts under it.
@interface HeatMenuButton : UIButton
- (instancetype)initWithRow:(UIView *)row;
- (void)addHelp:(UILabel *)help;
@property(nonatomic, readonly) UIStackView *rows;
@end

// Looks after `root` and whatever is shown over it, between start and stop, while there is a controller.
@interface HeatPadNav : NSObject
- (instancetype)initWithRoot:(UIViewController *)root;
- (void)start;
- (void)stop;
// B kept down on `root` itself, with nothing over it: called each frame with the seconds it has been
// held, and once with a negative number when it was let go or something else came up.
@property(nonatomic, copy) void (^holdB)(double seconds);
@property(nonatomic) BOOL blocked; // (something is being imported)
@end
