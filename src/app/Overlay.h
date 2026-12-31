#import <UIKit/UIKit.h>

// The FPS counter or the performance overlay over the game, as the settings say (docs/DESIGN.md,
// "Overlay"): ProStreet's, with Heat's pink.
@interface HeatOverlay : NSObject
- (instancetype)initInView:(UIView *)host below:(UIView *)below; // `below`: nil, or a view of the host to stay under
- (void)frameShown;             // the game's picture changed
- (void)applyBackgroundOpacity; // that setting changed
- (void)readSizes;              // render scale or upscaling changed
- (void)stop;
@property(nonatomic, weak) UIView *clearOf; // the menu's gear, which it keeps beside
@end

// What everything over the game is drawn on: flat, as glass would filter the moving picture each frame.
UIColor *HeatOverGame(CGFloat opacity);
