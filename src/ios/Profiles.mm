#import "Profiles.h"
#import "GameFiles.h"
#include "../runtime/core/log.h"
#include "../runtime/system/career.h"
#include "../runtime/system/profiles.h"
#include <optional>
#include <unistd.h>

NSNotificationName const HeatProfileChanged = @"HeatProfileChanged";
const NSInteger HeatProfileNameLength = console::kProfileName;

// Where last played and play time were before there were profiles.
static NSString *const kLast = @"lastPlayed", *const kSeconds = @"playSeconds";

static NSString *Text(const std::string &text) { return [NSString stringWithUTF8String:text.c_str()] ?: @""; }
static NSDate *Date(int64_t seconds) { return seconds > 0 ? [NSDate dateWithTimeIntervalSince1970:double(seconds)] : nil; }

@implementation HeatProfile {
  @public
    console::Profile _profile;
    std::optional<console::Career> _career;
}
- (instancetype)initWith:(const console::Profile &)profile {
    if ((self = [super init])) _profile = profile;
    return self;
}
- (const console::Career &)career { // read when it is asked for
    if (!_career) _career = console::ReadCareer(_profile.saves());
    return *_career;
}
- (NSDate *)lastSaved { return self.career.saved ? [NSDate dateWithTimeIntervalSince1970:double(self.career.changed)] : nil; }
- (NSInteger)cash { return self.career.known ? NSInteger(self.career.cash) : -1; }
- (NSInteger)level { return self.career.known ? self.career.level : -1; }
- (NSString *)stored { return Text(self.career.stored); }
- (NSString *)name { return Text(_profile.name); }
- (NSString *)folder { return Text(_profile.folder); }
- (int32_t)user { return _profile.user; }
- (NSDate *)lastPlayed { return Date(_profile.last_played); }
- (NSInteger)playSeconds { return NSInteger(_profile.play_seconds); }
@end

// The save from before there were profiles.
static NSString *EarlierSave(void) { return [HeatDocuments() stringByAppendingPathComponent:@"saves/10000000"]; }

// Up to 0.2 PS4Recomp's runtime kept it elsewhere: that is copied once, before there is any profile.
static void CopyOldestSave(void) {
    NSFileManager *files = NSFileManager.defaultManager;
    if ([files fileExistsAtPath:[HeatDocuments() stringByAppendingPathComponent:@"saves"]]) return;
    NSString *before = [HeatDocuments() stringByAppendingPathComponent:@"PS4Recomp/saves"];
    for (NSString *game in [files contentsOfDirectoryAtPath:before error:nil]) {
        if (![game containsString:@"CUSA15081"]) continue;
        NSString *users = [before stringByAppendingPathComponent:game];
        for (NSString *user in [files contentsOfDirectoryAtPath:users error:nil]) {
            NSString *old = [users stringByAppendingPathComponent:user];
            if (![user hasPrefix:@"user_"] || ![files contentsOfDirectoryAtPath:old error:nil].count) continue;
            [files createDirectoryAtPath:EarlierSave().stringByDeletingLastPathComponent withIntermediateDirectories:YES attributes:nil error:nil];
            NSError *error = nil;
            const BOOL copied = [files copyItemAtPath:old toPath:EarlierSave() error:&error];
            HeatLog("profiles", "the save of the versions before 0.3 %s%s", copied ? "is copied" : "can't be copied: ",
                    error.localizedDescription.UTF8String ?: "");
            if (copied) return;
        }
    }
}

// Documents/profiles. The first call puts it in order.
static const std::string &Root(void) {
    static std::string root;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *folder = [HeatDocuments() stringByAppendingPathComponent:@"profiles"];
        if (![NSFileManager.defaultManager fileExistsAtPath:folder]) CopyOldestSave();
        root = folder.fileSystemRepresentation;
        console::PrepareProfiles(root);
    });
    return root;
}

static HeatProfile *Shown(const console::Profile &profile) { return profile.name.empty() ? nil : [[HeatProfile alloc] initWith:profile]; }
static void Changed(void) { [NSNotificationCenter.defaultCenter postNotificationName:HeatProfileChanged object:nil]; }
// What the store says is a sentence, or part of one, without a full stop.
static NSString *Problem(const std::string &why) {
    HeatLog("profiles", "%s", why.c_str());
    return Text(why);
}

NSArray<HeatProfile *> *HeatProfiles(void) {
    NSMutableArray<HeatProfile *> *all = [NSMutableArray array];
    for (const console::Profile &profile : console::ListProfiles(Root())) [all addObject:Shown(profile)];
    return all;
}

HeatProfile *HeatActiveProfile(void) { return Shown(console::ActiveProfile(Root())); }

BOOL HeatSaveWaits(void) {
    Root();
    return [NSFileManager.defaultManager contentsOfDirectoryAtPath:EarlierSave() error:nil].count > 0;
}

NSString *HeatSelectProfile(HeatProfile *profile) {
    const bool good = console::SetActiveProfile(Root(), profile->_profile.name);
    if (good) HeatLog("profiles", "%s plays", profile.name.UTF8String);
    Changed();
    return good ? nil : Problem("The choice couldn't be saved");
}

NSString *HeatCreateProfile(NSString *name) {
    NSUserDefaults *before = NSUserDefaults.standardUserDefaults;
    NSDate *last = [before objectForKey:kLast];
    console::Profile wanted, made;
    wanted.name = name.UTF8String ?: "";
    if ([last isKindOfClass:NSDate.class]) {
        wanted.last_played = int64_t(last.timeIntervalSince1970);
        wanted.play_seconds = MAX(0, [before integerForKey:kSeconds]);
    }
    const BOOL takes = HeatSaveWaits();
    std::string why;
    if (!console::CreateProfile(Root(), wanted, takes ? EarlierSave().fileSystemRepresentation : "", &made, &why)) return Problem(why);
    for (NSString *key in @[kLast, kSeconds]) [before removeObjectForKey:key];
    if (takes) rmdir(EarlierSave().stringByDeletingLastPathComponent.fileSystemRepresentation); // only if nothing else is in it
    HeatLog("profiles", "%s is new%s", made.name.c_str(), takes ? ", with the save there was before" : "");
    return HeatSelectProfile(Shown(made));
}

NSString *HeatDeleteProfile(HeatProfile *profile) {
    std::string why;
    const bool good = console::DeleteProfile(Root(), profile->_profile.name, &why);
    if (good) HeatLog("profiles", "%s is deleted", profile.name.UTF8String);
    Changed();
    return good ? nil : Problem(why);
}

NSString *HeatExportProfiles(NSArray<HeatProfile *> *profiles, NSString *zip) {
    std::vector<console::Profile> which;
    for (HeatProfile *profile in profiles) which.push_back(profile->_profile);
    std::string why;
    return console::ExportProfiles(which, zip.fileSystemRepresentation, &why) ? nil : Problem(why);
}

NSArray<HeatProfile *> *HeatUnpackProfiles(NSString *zip, NSString **problem) {
    std::string why;
    NSMutableArray<HeatProfile *> *all = [NSMutableArray array];
    for (const console::Profile &profile : console::UnpackProfiles(Root(), zip.fileSystemRepresentation, &why)) [all addObject:Shown(profile)];
    if (!all.count) *problem = Problem(why);
    return all;
}

HeatProfile *HeatTakeProfile(HeatProfile *unpacked, BOOL replace, NSString **problem) {
    const bool first = console::ListProfiles(Root()).empty();
    std::string why;
    console::Profile taken;
    if (!console::TakeProfile(Root(), unpacked->_profile, replace, &taken, &why)) {
        *problem = Problem(why);
        return nil;
    }
    HeatLog("profiles", "%s is imported%s", taken.name.c_str(), replace ? " in place of the one there was" : "");
    if (first) console::SetActiveProfile(Root(), taken.name);
    Changed();
    return Shown(taken);
}

void HeatDropUnpackedProfiles(void) { console::DropUnpacked(Root()); }

void HeatAddPlayTime(HeatProfile *profile, NSInteger seconds) { console::AddPlayTime(profile->_profile.folder, seconds); }
