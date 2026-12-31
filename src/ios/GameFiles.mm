#import "GameFiles.h"

#include "../runtime/content/package.h"
#include "../runtime/content/zip.h"
#include "../runtime/core/log.h"
#include "../runtime/kernel/game.h"

#include <mutex>
#include <string>

NSString *HeatDocuments(void) { return NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject; }

static NSString *Text(const std::string &text) { return [NSString stringWithUTF8String:text.c_str()] ?: @""; }

NSString *HeatDlcFolder(void) {
    NSString *folder = [HeatDocuments() stringByAppendingPathComponent:@"DLC"];
    [NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:nil];
    return folder;
}

@implementation HeatDlc
- (instancetype)initWithLabel:(NSString *)label name:(NSString *)name {
    if ((self = [super init])) {
        _contentId = [@"UP0006-CUSA15081_00-" stringByAppendingString:label];
        _name = name;
    }
    return self;
}
@end

NSArray<HeatDlc *> *HeatAllDlc(void) {
    static NSArray<HeatDlc *> *all;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        all = @[[[HeatDlc alloc] initWithLabel:@"NFS20DEL00000000" name:@"Deluxe Edition Upgrade"],
                [[HeatDlc alloc] initWithLabel:@"NFSMAPREVEAL0000" name:@"Keys to the Map"],
                [[HeatDlc alloc] initWithLabel:@"MCLARENF1CAREXP0" name:@"McLaren F1 Black Market Delivery"],
                [[HeatDlc alloc] initWithLabel:@"NFS20PRE00000000" name:@"Pre-order Bonus"]];
    });
    return all;
}

NSString *HeatDlcName(NSString *contentId) {
    for (HeatDlc *dlc in HeatAllDlc())
        if ([dlc.contentId isEqualToString:contentId]) return dlc.name;
    return nil;
}

@implementation HeatPkg

- (instancetype)initWithPath:(NSString *)path bytes:(uint64_t)bytes {
    if (!(self = [super init])) return nil;
    _path = path;
    _name = path.lastPathComponent;
    _bytes = bytes;
    std::string why;
    const auto package = content::Package::Open(path.fileSystemRepresentation, &why);
    if (!package) {
        _problem = why == "The file is not complete." ? @"it is not complete" : @"it is not a PS4 package that can be read";
        return self;
    }
    _version = Text(package->version());
    _contentId = Text(package->content_id());
    const std::string category = package->category();
    _kind = category.starts_with("gd") ? HeatPkgGame : category.starts_with("gp") ? HeatPkgUpdate : category.starts_with("ac") ? HeatPkgDlc : HeatPkgUnknown;
    NSString *title = Text(package->title_id());
    if (_kind == HeatPkgUnknown) {
        _problem = @"it is neither the game, nor an update or DLC";
    } else if (![title isEqualToString:@"CUSA15081"]) {
        _problem = [NSString stringWithFormat:@"it belongs to %@. Need for Speed Heat for the USA is CUSA15081", title.length ? title : @"another game"];
    } else if (_kind == HeatPkgDlc) { // only what it is called can be read of a DLC (docs/PKG.md)
        if (!HeatDlcName(_contentId)) _problem = @"this DLC is not known";
    } else if (_kind == HeatPkgUpdate && package->version() != kernel::game.title_version) {
        _problem = [NSString stringWithFormat:@"it is update %.2f, and Heat needs %.2f", _version.doubleValue, Text(kernel::game.title_version).doubleValue];
    } else if (!package->OpenImage(&why)) {
        _problem = @"its files are locked with keys that only a PS4 has";
        HeatLog("files", "%s: %s", _name.UTF8String, why.c_str());
    }
    return self;
}
@end

HeatPkg *HeatReadPkg(NSString *path) {
    static std::mutex lock;
    static NSMutableDictionary<NSString *, HeatPkg *> *known;
    NSDictionary *file = [NSFileManager.defaultManager attributesOfItemAtPath:path error:nil];
    NSString *key = [NSString stringWithFormat:@"%@ %llu %f", path, file.fileSize, file.fileModificationDate.timeIntervalSince1970];
    std::lock_guard hold(lock);
    if (!known) known = [NSMutableDictionary dictionary];
    HeatPkg *pkg = known[key];
    if (!pkg) {
        pkg = known[key] = [[HeatPkg alloc] initWithPath:path bytes:file.fileSize];
        HeatLog("files", "%s: %s %s, %.2f GB%s%s", pkg.name.UTF8String, pkg.contentId.UTF8String ?: "unknown", pkg.version.UTF8String ?: "",
                double(pkg.bytes) / 1e9, pkg.problem ? ", not used: " : "", pkg.problem.UTF8String ?: "");
    }
    return pkg;
}

BOOL HeatIsZip(NSString *path) { return [path.pathExtension.lowercaseString isEqualToString:@"zip"]; }

void HeatUnpackDlc(NSString *path, NSMutableArray<NSString *> *added, NSMutableArray<NSString *> *problems) {
    NSString *zip_name = path.lastPathComponent;
    std::string why;
    const auto zip = content::Zip::Open(path.fileSystemRepresentation, &why);
    if (!zip) {
        HeatLog("files", "%s: %s", zip_name.UTF8String, why.c_str());
        [problems addObject:[NSString stringWithFormat:@"%@ could not be read: %@.", zip_name, Text(why)]];
        return;
    }
    NSFileManager *files = NSFileManager.defaultManager;
    NSUInteger packages = 0;
    for (const auto &entry : zip->entries()) {
        NSString *name = Text(entry.name());
        // Macs add files of the same names with a dot in front.
        if (![name.pathExtension.lowercaseString isEqualToString:@"pkg"] || [name hasPrefix:@"."]) continue;
        packages++;
        // Under another name until it is whole and known to be a DLC.
        NSString *to = [HeatDlcFolder() stringByAppendingPathComponent:name], *part = [to stringByAppendingString:@".part"];
        NSString *problem = nil;
        HeatPkg *pkg = nil;
        NSError *error = nil;
        if (!zip->Extract(entry, part.fileSystemRepresentation, &why)) problem = Text(why);
        else if ((pkg = [[HeatPkg alloc] initWithPath:part bytes:entry.bytes]).problem) problem = pkg.problem;
        else if (pkg.kind != HeatPkgDlc) problem = @"it is not a DLC";
        else if ([files removeItemAtPath:to error:nil], ![files moveItemAtPath:part toPath:to error:&error]) problem = error.localizedDescription;
        HeatLog("files", "%s in %s: %s %s", name.UTF8String, zip_name.UTF8String, pkg.contentId.UTF8String ?: "", problem ? problem.UTF8String : "added");
        if (problem) {
            [files removeItemAtPath:part error:nil];
            [problems addObject:[NSString stringWithFormat:@"%@ was not added: %@.", name, problem]];
        } else {
            [added addObject:HeatDlcName(pkg.contentId)];
        }
    }
    if (!packages) [problems addObject:[NSString stringWithFormat:@"There is no PKG in %@.", zip_name]];
}

// What was put into the app's folder by hand: a .zip in its folder DLC is unpacked, once for as long as the app runs.
static void UnpackFound(NSString *path) {
    static NSMutableSet<NSString *> *seen;
    static std::mutex lock;
    std::lock_guard hold(lock);
    if (!seen) seen = [NSMutableSet set];
    if ([seen containsObject:path]) return;
    std::string why;
    const auto zip = content::Zip::Open(path.fileSystemRepresentation, &why);
    if (!zip) return; // perhaps still being copied
    [seen addObject:path];
    NSFileManager *files = NSFileManager.defaultManager;
    for (const auto &entry : zip->entries()) {
        NSString *name = Text(entry.name());
        if (![name.pathExtension.lowercaseString isEqualToString:@"pkg"] || [name hasPrefix:@"."]) continue;
        if ([files fileExistsAtPath:[HeatDlcFolder() stringByAppendingPathComponent:name]]) continue;
        return HeatUnpackDlc(path, [NSMutableArray array], [NSMutableArray array]);
    }
}

@implementation HeatGameFiles

+ (HeatGameFiles *)found {
    HeatGameFiles *files = [HeatGameFiles new];
    NSMutableArray<HeatPkg *> *dlc = [NSMutableArray array], *ignored = [NSMutableArray array];
    // The folder itself and the ones in it, as when the DLC's folder was copied whole.
    NSMutableArray<NSString *> *paths = [NSMutableArray array];
    NSFileManager *manager = NSFileManager.defaultManager;
    NSString *top = HeatDocuments(), *dlc_folder = HeatDlcFolder();
    for (NSString *name in [manager contentsOfDirectoryAtPath:dlc_folder error:nil])
        if (HeatIsZip(name) && ![name hasPrefix:@"."]) UnpackFound([dlc_folder stringByAppendingPathComponent:name]);
    for (NSString *name in [[manager contentsOfDirectoryAtPath:top error:nil] sortedArrayUsingSelector:@selector(localizedStandardCompare:)]) {
        NSString *path = [top stringByAppendingPathComponent:name];
        BOOL folder = NO;
        if (![manager fileExistsAtPath:path isDirectory:&folder]) continue;
        if (!folder) {
            [paths addObject:path];
            continue;
        }
        for (NSString *inner in [manager contentsOfDirectoryAtPath:path error:nil]) [paths addObject:[path stringByAppendingPathComponent:inner]];
    }
    for (NSString *path in paths) {
        if (![path.pathExtension.lowercaseString isEqualToString:@"pkg"] || [path.lastPathComponent hasPrefix:@"."]) continue;
        HeatPkg *pkg = HeatReadPkg(path);
        if (!pkg.problem && pkg.kind == HeatPkgDlc && [path.stringByDeletingLastPathComponent isEqualToString:top]) {
            NSString *to = [dlc_folder stringByAppendingPathComponent:pkg.name];
            if ([manager moveItemAtPath:path toPath:to error:nil]) {
                HeatLog("files", "%s moved into DLC", pkg.name.UTF8String);
                pkg = HeatReadPkg(to);
            }
        }
        if (pkg.problem) [ignored addObject:pkg];
        else if (pkg.kind == HeatPkgGame && !files->_game) files->_game = pkg;
        else if (pkg.kind == HeatPkgUpdate && !files->_update) files->_update = pkg;
        else if (pkg.kind == HeatPkgDlc) [dlc addObject:pkg];
        // A second game or update with nothing wrong: the first one by name counts.
    }
    files->_dlc = dlc;
    files->_ignored = ignored;
    return files;
}

- (BOOL)hasDlc:(HeatDlc *)dlc {
    for (HeatPkg *pkg in _dlc)
        if ([pkg.contentId isEqualToString:dlc.contentId]) return YES;
    return NO;
}

- (NSString *)missing {
    if (!_game && !_update) return @"Choose the game's PKG and update 1.07 in Settings, under System";
    if (!_game) return @"Choose the game's PKG in Settings, under System";
    if (!_update) return @"Choose update 1.07 in Settings, under System";
    return nil;
}
@end
