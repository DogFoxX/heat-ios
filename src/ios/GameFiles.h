#import <Foundation/Foundation.h>

// The game's packages: the game, update 1.07 and the DLC, as .pkg files in the app's folder in Files
// (or in a folder in it). They are read where they are, never unpacked. DLC belong into its folder DLC.

typedef NS_ENUM(NSInteger, HeatPkgKind) { HeatPkgUnknown, HeatPkgGame, HeatPkgUpdate, HeatPkgDlc };

@interface HeatPkg : NSObject
@property(nonatomic, readonly) NSString *path, *name;
@property(nonatomic, readonly) uint64_t bytes;
@property(nonatomic, readonly) HeatPkgKind kind;
@property(nonatomic, readonly) NSString *version; // "01.07"
@property(nonatomic, readonly) NSString *contentId;
@property(nonatomic, readonly) NSString *problem; // why it can't be used, or nil. A part of a sentence.
@end

// What is in the file. Takes up to a second the first time; the same file is not read again.
FOUNDATION_EXPORT HeatPkg *HeatReadPkg(NSString *path);

// The DLC there are for the game, in the order they are shown.
@interface HeatDlc : NSObject
@property(nonatomic, readonly) NSString *contentId, *name;
@end
FOUNDATION_EXPORT NSArray<HeatDlc *> *HeatAllDlc(void);

@interface HeatGameFiles : NSObject
+ (HeatGameFiles *)found;
@property(nonatomic, readonly) HeatPkg *game, *update; // nil: none that can be used
@property(nonatomic, readonly) NSArray<HeatPkg *> *dlc, *ignored; // the ignored ones have a problem
- (BOOL)hasDlc:(HeatDlc *)dlc;
- (NSString *)missing; // what the player has to do before the game can start, or nil
@end

FOUNDATION_EXPORT NSString *HeatDocuments(void);
FOUNDATION_EXPORT NSString *HeatDlcFolder(void); // made if it is not there
FOUNDATION_EXPORT BOOL HeatIsZip(NSString *path);
// Takes the DLC out of a .zip into that folder. Adds their names, or sentences that say what went wrong.
FOUNDATION_EXPORT void HeatUnpackDlc(NSString *zip, NSMutableArray<NSString *> *added, NSMutableArray<NSString *> *problems);
FOUNDATION_EXPORT NSString *HeatDlcName(NSString *contentId); // or nil
