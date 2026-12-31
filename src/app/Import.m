#import "Import.h"
#import "Alert.h"
#import "GameFiles.h"
#import "Sheet.h"
#import "Theme.h"
#include "../runtime/core/log.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <copyfile.h>
#include <errno.h>
#include <objc/runtime.h>

// Over everything while a file is copied. A controller finds nothing to press on it.
@interface HeatCopying : UIViewController
@property(nonatomic) NSString *text;
- (void)show:(float)progress;
@end

@implementation HeatCopying {
    UILabel *_label;
    UIProgressView *_bar;
}
- (instancetype)init {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.modalPresentationStyle = UIModalPresentationOverFullScreen;
        self.modalTransitionStyle = UIModalTransitionStyleCrossDissolve;
    }
    return self;
}
- (void)viewDidLoad {
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithWhite:0 alpha:0.6];
    UIVisualEffectView *box = HeatGlassBox(20);
    _label = HeatBody(_text);
    _label.textAlignment = NSTextAlignmentCenter;
    _bar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    _bar.progressTintColor = HeatAccent();
    [self.view addSubview:box];
    for (UIView *view in @[_label, _bar]) [box.contentView addSubview:view];
    for (UIView *view in @[box, _label, _bar]) view.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
        [box.centerXAnchor constraintEqualToAnchor:self.view.centerXAnchor],
        [box.centerYAnchor constraintEqualToAnchor:self.view.centerYAnchor],
        [box.widthAnchor constraintEqualToConstant:280],
        [_label.topAnchor constraintEqualToAnchor:box.topAnchor constant:20],
        [_label.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:16],
        [_label.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-16],
        [_bar.topAnchor constraintEqualToAnchor:_label.bottomAnchor constant:14],
        [_bar.leadingAnchor constraintEqualToAnchor:box.leadingAnchor constant:16],
        [_bar.trailingAnchor constraintEqualToAnchor:box.trailingAnchor constant:-16],
        [_bar.bottomAnchor constraintEqualToAnchor:box.bottomAnchor constant:-20],
    ]];
}
- (void)setText:(NSString *)text {
    _text = text;
    _label.text = text;
}
- (void)show:(float)progress { [_bar setProgress:progress animated:YES]; }
@end

typedef struct {
    __unsafe_unretained HeatCopying *view;
    uint64_t bytes;
    int shown; // percent
} Progress;

static int Copied(int what, int stage, copyfile_state_t state, const char *from, const char *to, void *context) {
    Progress *progress = context;
    if (what != COPYFILE_COPY_DATA || stage != COPYFILE_PROGRESS || !progress->bytes) return COPYFILE_CONTINUE;
    off_t done = 0;
    copyfile_state_get(state, COPYFILE_STATE_COPIED, &done);
    const int percent = (int)MIN(100, (uint64_t)done * 100 / progress->bytes);
    if (percent == progress->shown) return COPYFILE_CONTINUE;
    progress->shown = percent;
    HeatCopying *view = progress->view;
    dispatch_async(dispatch_get_main_queue(), ^{
        view.text = [NSString stringWithFormat:@"Copying PKG… %d%%", percent];
        [view show:(float)percent / 100];
    });
    return COPYFILE_CONTINUE;
}

// Into a .part file first, so that a copy cut short is never taken for the game. Where the file system
// can, both share their data and nothing is written. Nil, or what went wrong.
static NSString *Copy(NSString *from, NSString *to, uint64_t bytes, HeatCopying *view) {
    NSFileManager *files = NSFileManager.defaultManager;
    NSString *part = [to stringByAppendingString:@".part"];
    [files removeItemAtPath:part error:nil];
    Progress progress = {view, bytes, -1};
    copyfile_state_t state = copyfile_state_alloc();
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CB, (const void *)Copied);
    copyfile_state_set(state, COPYFILE_STATE_STATUS_CTX, &progress);
    const int failed = copyfile(from.fileSystemRepresentation, part.fileSystemRepresentation, state, COPYFILE_DATA | COPYFILE_CLONE);
    const int reason = errno;
    copyfile_state_free(state);
    HeatLog("files", "%s copied: %s", to.lastPathComponent.UTF8String, failed ? strerror(reason) : "done");
    NSString *problem = nil;
    if (failed) {
        problem = reason == ENOSPC ? @"There isn't enough free space on the phone to copy the PKG."
                                   : [NSString stringWithFormat:@"The PKG could not be copied: %s.", strerror(reason)];
    } else {
        NSError *error = nil;
        [files removeItemAtPath:to error:nil];
        if (![files moveItemAtPath:part toPath:to error:&error])
            problem = [NSString stringWithFormat:@"The PKG could not be copied: %@", error.localizedDescription];
    }
    if (problem) [files removeItemAtPath:part error:nil];
    return problem;
}

@interface HeatPkgPicker : NSObject <UIDocumentPickerDelegate>
@property(nonatomic, weak) UIViewController *from;
@property(nonatomic) HeatPkgKind kind;
@property(nonatomic, copy) void (^done)(void);
@end

@implementation HeatPkgPicker

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    HeatCopying *view = [HeatCopying new];
    const HeatPkgKind kind = self.kind;
    view.text = kind == HeatPkgDlc ? @"Adding DLC…" : @"Checking PKG…";
    UIViewController *from = self.from;
    void (^done)(void) = self.done;
    if (!from) return;
    void (^start)(void) = ^{ [from presentViewController:view animated:YES completion:^{ [HeatPkgPicker import:urls of:kind into:view from:from done:done]; }]; };
    if (picker.presentingViewController) [picker dismissViewControllerAnimated:YES completion:start];
    else start();
}

// Nil, or what went wrong.
+ (NSString *)take:(NSString *)source of:(HeatPkgKind)kind into:(HeatCopying *)view added:(NSMutableArray<NSString *> *)added {
    HeatPkg *pkg = HeatReadPkg(source);
    if (pkg.problem) return [NSString stringWithFormat:@"%@ was not loaded: %@.", pkg.name, pkg.problem];
    if (pkg.kind != kind) {
        NSString *is = pkg.kind == HeatPkgGame ? @"the game" : pkg.kind == HeatPkgUpdate ? @"the update" : @"a DLC";
        return [NSString stringWithFormat:@"%@ is %@. Choose it in that section instead.", pkg.name, is];
    }
    NSString *documents = HeatDocuments().stringByStandardizingPath;
    const BOOL inside = [source hasPrefix:[documents stringByAppendingString:@"/"]];
    NSString *problem = nil;
    if (kind != HeatPkgDlc) {
        if (!inside) problem = Copy(source, [documents stringByAppendingPathComponent:pkg.name], pkg.bytes, view);
    } else {
        NSString *to = [HeatDlcFolder().stringByStandardizingPath stringByAppendingPathComponent:pkg.name];
        if (![source isEqualToString:to]) problem = Copy(source, to, pkg.bytes, view);
    }
    if (!problem) [added addObject:kind == HeatPkgDlc ? HeatDlcName(pkg.contentId) : pkg.name];
    return problem;
}

+ (void)import:(NSArray<NSURL *> *)urls of:(HeatPkgKind)kind into:(HeatCopying *)view from:(UIViewController *)from done:(void (^)(void))done {
    UIApplication.sharedApplication.idleTimerDisabled = YES;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSMutableArray<NSString *> *problems = [NSMutableArray array], *added = [NSMutableArray array];
        for (NSURL *url in urls) {
            const BOOL scoped = [url startAccessingSecurityScopedResource];
            NSString *source = url.path.stringByStandardizingPath;
            if (kind == HeatPkgDlc && HeatIsZip(source)) {
                HeatUnpackDlc(source, added, problems);
            } else {
                NSString *problem = [self take:source of:kind into:view added:added];
                if (problem) [problems addObject:problem];
            }
            if (scoped) [url stopAccessingSecurityScopedResource];
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            UIApplication.sharedApplication.idleTimerDisabled = NO;
            [view dismissViewControllerAnimated:YES completion:^{
                NSMutableArray<NSString *> *said = [NSMutableArray array];
                if (kind == HeatPkgDlc && added.count) [said addObject:[@"Added:\n" stringByAppendingString:[added componentsJoinedByString:@"\n"]]];
                [said addObjectsFromArray:problems];
                if (said.count) {
                    NSString *title = kind != HeatPkgDlc ? @"PKG not loaded" : added.count ? @"DLC added" : @"No DLC added";
                    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:title message:[said componentsJoinedByString:@"\n\n"]];
                    [alert add:@"OK" style:UIAlertActionStyleDefault handler:nil];
                    [from presentViewController:alert.controller animated:YES completion:nil];
                }
                done();
            }];
        });
    });
}
@end

void HeatImportPkg(UIViewController *from, HeatPkgKind kind, void (^done)(void)) {
    static char key;
    HeatPkgPicker *picker = [HeatPkgPicker new];
    picker.from = from;
    picker.kind = kind;
    picker.done = done;
    // Any file can be chosen: iOS takes .pkg for a Mac installer, and what it is we look at ourselves.
    UIDocumentPickerViewController *files = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeItem] asCopy:NO];
    files.allowsMultipleSelection = kind == HeatPkgDlc;
    files.delegate = picker;
    objc_setAssociatedObject(files, &key, picker, OBJC_ASSOCIATION_RETAIN_NONATOMIC); // the delegate is weak
    [from presentViewController:files animated:YES completion:nil];
}
