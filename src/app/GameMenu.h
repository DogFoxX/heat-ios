#import <UIKit/UIKit.h>

// The round gear over the game and the menu it opens, with what can change while playing (docs/DESIGN.md,
// "In-game menu"): ProStreet's. A choice is saved, then `apply` gets what it was: "overlay", "opacity",
// "upscaling", "refresh", "pacing", "remap" (opens the sheet), "rumble", "deadzones", "quit", or a graphics setting's name.
@interface HeatGameMenu : NSObject
- (instancetype)initInView:(UIView *)host apply:(void (^)(NSString *what))apply;
- (void)open;
@property(nonatomic) BOOL available; // the game shows, so the gear does
@property(nonatomic) BOOL dimmed;    // the gear is half see-through while the menu is closed
@property(nonatomic, readonly) UIView *gear;
@end

// A message over the game: `content` in a rounded box.
UIView *HeatMessageBox(UIView *content, UIEdgeInsets margins, CGFloat opacity);
