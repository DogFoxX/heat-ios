#import <Foundation/Foundation.h>

// The profiles for the launcher and the game's start: runtime/system/profiles.h, in Documents/profiles.
// Up to 0.1.0-2 there were none. The save, last played and play time of then go to the first one that is made.

@interface HeatProfile : NSObject
@property(nonatomic, readonly) NSString *name, *folder;
@property(nonatomic, readonly) int32_t user; // the number the game knows it by
@property(nonatomic, readonly) NSDate *lastPlayed; // nil: never
@property(nonatomic, readonly) NSInteger playSeconds;
@property(nonatomic, readonly) NSDate *lastSaved;  // nil: the game has no save of it yet
@property(nonatomic, readonly) NSInteger cash, level; // of the save; -1: it can't be read
@property(nonatomic, readonly) NSString *stored;   // the numbers in the save they come from, for the log
@end

// Another one plays, or it has other settings: created, switched, deleted or imported. Main thread.
FOUNDATION_EXPORT NSNotificationName const HeatProfileChanged;

FOUNDATION_EXPORT const NSInteger HeatProfileNameLength;
FOUNDATION_EXPORT NSArray<HeatProfile *> *HeatProfiles(void);   // by name
FOUNDATION_EXPORT HeatProfile *HeatActiveProfile(void);         // nil: there is none
FOUNDATION_EXPORT BOOL HeatSaveWaits(void);                     // one from before there were profiles

// These say what went wrong, or nil.
FOUNDATION_EXPORT NSString *HeatSelectProfile(HeatProfile *profile);
FOUNDATION_EXPORT NSString *HeatCreateProfile(NSString *name); // and selects it
FOUNDATION_EXPORT NSString *HeatDeleteProfile(HeatProfile *profile);
FOUNDATION_EXPORT NSString *HeatExportProfiles(NSArray<HeatProfile *> *profiles, NSString *zip);

// Import: unpack the .zip, take each one, drop what is left.
FOUNDATION_EXPORT NSArray<HeatProfile *> *HeatUnpackProfiles(NSString *zip, NSString **problem);
FOUNDATION_EXPORT HeatProfile *HeatTakeProfile(HeatProfile *unpacked, BOOL replace, NSString **problem);
FOUNDATION_EXPORT void HeatDropUnpackedProfiles(void);

FOUNDATION_EXPORT void HeatAddPlayTime(HeatProfile *profile, NSInteger seconds); // it was played just now. Any thread.
