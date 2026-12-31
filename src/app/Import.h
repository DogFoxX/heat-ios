#import "GameFiles.h"
#import <UIKit/UIKit.h>

// Lets the player choose the PKG of the game or the update in Files and copies it into the app's folder,
// unless it is there already; or any number of DLC, as PKGs or in .zip files, which go into its folder DLC.
// `done` is called when that is over, also when it failed (which it has said by then).
void HeatImportPkg(UIViewController *from, HeatPkgKind kind, void (^done)(void));
