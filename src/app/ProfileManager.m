#import "ProfileManager.h"
#import "Alert.h"
#import "CardList.h"
#import "CheckList.h"
#import "NameSheet.h"
#import "PlayHistory.h"
#import "Sheet.h"
#import "Theme.h"
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <objc/runtime.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations" // the insets of buttons without a configuration (Theme.h)

#pragma mark - Cards

UIView *HeatCard(NSArray<UIView *> *views, UIColor *background) {
    UIView *card = [UIView new];
    card.backgroundColor = background;
    card.layer.cornerRadius = 16;
    card.layer.cornerCurve = kCACornerCurveContinuous;
    UIStackView *column = HeatColumn(views, 14);
    column.translatesAutoresizingMaskIntoConstraints = NO;
    [card addSubview:column];
    [NSLayoutConstraint activateConstraints:@[
        [column.topAnchor constraintEqualToAnchor:card.topAnchor constant:16],
        [column.bottomAnchor constraintEqualToAnchor:card.bottomAnchor constant:-16],
        [column.leadingAnchor constraintEqualToAnchor:card.leadingAnchor constant:18],
        [column.trailingAnchor constraintEqualToAnchor:card.trailingAnchor constant:-18],
    ]];
    return card;
}

UIView *HeatCardButtons(UIButton *left, UIButton *right) {
    for (UIButton *button in @[left, right]) {
        button.contentEdgeInsets = UIEdgeInsetsMake(8, 10, 8, 10);
        button.titleLabel.font = [UIFont systemFontOfSize:15 weight:UIFontWeightSemibold];
        button.titleLabel.adjustsFontSizeToFitWidth = YES;
        [button.heightAnchor constraintEqualToConstant:44].active = YES;
    }
    UIStackView *both = [[UIStackView alloc] initWithArrangedSubviews:@[left, right]];
    both.distribution = UIStackViewDistributionFillEqually;
    both.spacing = 8;
    return both;
}

// "$1,000": commas whatever the language, as in the game.
static NSString *Cash(NSInteger cash) {
    if (cash < 0) return @"—";
    NSNumberFormatter *format = [NSNumberFormatter new];
    format.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    format.numberStyle = NSNumberFormatterDecimalStyle;
    format.usesGroupingSeparator = YES;
    format.groupingSeparator = @",";
    format.groupingSize = 3;
    return [@"$" stringByAppendingString:[format stringFromNumber:@(cash)] ?: @"0"];
}
static NSString *Level(NSInteger level) { return level < 0 ? @"—" : [NSString stringWithFormat:@"%ld", (long)level]; }

UIView *HeatProfileCard(HeatProfile *profile, BOOL lastSaved, BOOL wide, UIColor *background, UIView *bottom) {
    UILabel *name = HeatBody(profile.name);
    UIStackView *who = HeatFact(@"Profile", name, UIStackViewAlignmentFill);
    name.font = [UIFont systemFontOfSize:26 weight:UIFontWeightBold];
    name.adjustsFontSizeToFitWidth = YES;
    [name setContentCompressionResistancePriority:UILayoutPriorityDefaultLow forAxis:UILayoutConstraintAxisHorizontal];

    UIView *info;
    if (!profile.lastSaved) {
        UILabel *none = HeatCaption(@"No save yet");
        none.textAlignment = NSTextAlignmentCenter;
        info = none;
    } else if (lastSaved) {
        info = HeatFact(@"Last Saved", HeatBody(HeatShortDate(profile.lastSaved, YES)), UIStackViewAlignmentLeading);
    } else {
        info = HeatColumn(@[HeatFact(@"Cash", HeatBody(Cash(profile.cash)), UIStackViewAlignmentLeading),
                            HeatFact(@"Reputation Level", HeatBody(Level(profile.level)), UIStackViewAlignmentLeading)], 8);
    }
    [info.heightAnchor constraintGreaterThanOrEqualToConstant:lastSaved ? 38 : 82].active = YES; // as high without a save as with one
    if (wide) {
        UIStackView *line = [[UIStackView alloc] initWithArrangedSubviews:@[who, info]];
        line.distribution = UIStackViewDistributionFillEqually;
        line.alignment = profile.lastSaved ? UIStackViewAlignmentTop : UIStackViewAlignmentCenter;
        line.spacing = 24;
        return HeatCard(@[line, bottom], background);
    }
    return HeatCard(@[who, info, bottom], background);
}

#pragma mark - What both the home screen and the manager do

// It was closed meanwhile. One that is only covered has no window either: the file picker takes all of a screen in landscape.
static BOOL IsGone(UIViewController *vc) { return !vc.viewIfLoaded.window && !vc.presentedViewController && !vc.presentingViewController; }

// Shows something over `from`, once what is over it now (an alert, the file picker) has gone.
static void Show(UIViewController *from, UIViewController *what) {
    if (IsGone(from)) return;
    if (!from.presentedViewController && !from.isBeingPresented && !from.isBeingDismissed) {
        [from presentViewController:what animated:YES completion:nil];
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ Show(from, what); });
}

static void Tell(UIViewController *from, NSString *title, NSString *message) {
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:title message:message];
    [alert add:@"OK" style:UIAlertActionStyleDefault handler:nil];
    Show(from, alert.controller);
}

void HeatAskForNewProfile(UIViewController *from) {
    if (from.presentedViewController) return; // tapped twice
    NSString *help = [NSString stringWithFormat:@"Each profile has its own save, play time and Game, Controls and Cheats settings.\n"
                                                @"Max length: %ld\nAccepts only A-Z, 0-9, - and _.", (long)HeatProfileNameLength];
    if (HeatSaveWaits()) help = [help stringByAppendingString:@"\n\nThe save you have so far goes into this profile."];
    [from presentViewController:[[HeatNameSheet alloc] initWithHelp:help maxLength:(NSUInteger)HeatProfileNameLength
                                                             create:^NSString *(NSString *name) { return HeatCreateProfile(name); }]
                       animated:YES completion:nil];
}

#pragma mark - Import

// One after the other, as each that exists already is asked about.
@interface HeatProfileImport : NSObject <UIDocumentPickerDelegate>
@property(nonatomic, weak) UIViewController *from;
@end

@implementation HeatProfileImport {
    NSArray<HeatProfile *> *_unpacked;
    NSUInteger _next;
    NSMutableArray<NSString *> *_added, *_problems;
}

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    NSURL *url = urls.firstObject;
    if (!url) return;
    const BOOL scoped = [url startAccessingSecurityScopedResource];
    NSString *problem = nil;
    _unpacked = HeatUnpackProfiles(url.path, &problem);
    if (scoped) [url stopAccessingSecurityScopedResource];
    if (!_unpacked.count) {
        Tell(self.from, @"Profiles not imported", problem);
        return;
    }
    _next = 0;
    _added = [NSMutableArray array];
    _problems = [NSMutableArray array];
    [self takeNext];
}

- (void)take:(BOOL)replace {
    HeatProfile *profile = _unpacked[_next++];
    NSString *problem = nil;
    HeatProfile *taken = HeatTakeProfile(profile, replace, &problem);
    if (taken) [_added addObject:taken.name];
    else [_problems addObject:[NSString stringWithFormat:@"%@: %@", profile.name, problem]];
    [self takeNext];
}

static NSString *About(HeatProfile *profile) {
    if (!profile.lastSaved) return @"no save yet";
    return [NSString stringWithFormat:@"%@, level %@, saved %@", Cash(profile.cash), Level(profile.level), HeatShortDate(profile.lastSaved, NO)];
}

- (void)takeNext {
    UIViewController *from = self.from;
    if (_next == _unpacked.count || IsGone(from)) {
        HeatDropUnpackedProfiles();
        NSMutableArray<NSString *> *said = [NSMutableArray array];
        if (_added.count) [said addObject:[@"Added:\n" stringByAppendingString:[_added componentsJoinedByString:@"\n"]]];
        [said addObjectsFromArray:_problems];
        if (said.count) Tell(from, _added.count ? @"Profiles imported" : @"Profiles not imported", [said componentsJoinedByString:@"\n\n"]);
        return;
    }
    HeatProfile *profile = _unpacked[_next], *there = nil;
    for (HeatProfile *other in HeatProfiles())
        if ([other.name caseInsensitiveCompare:profile.name] == NSOrderedSame) there = other;
    if (!there) {
        [self take:NO];
        return;
    }
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:[NSString stringWithFormat:@"%@ exists already", there.name]
                                                message:[NSString stringWithFormat:@"On this device: %@\nIn the .zip: %@", About(there), About(profile)]];
    // They keep this object: the picker that did is gone by now.
    [alert add:@"Keep Both" style:UIAlertActionStyleDefault handler:^{ [self take:NO]; }];
    [alert add:@"Replace" style:UIAlertActionStyleDestructive handler:^{ [self take:YES]; }];
    [alert add:@"Skip" style:UIAlertActionStyleCancel handler:^{
        self->_next++;
        [self takeNext];
    }];
    Show(from, alert.controller);
}

@end

void HeatImportProfiles(UIViewController *from) {
    static char key;
    if (from.presentedViewController) return; // tapped twice
    HeatProfileImport *import = [HeatProfileImport new];
    import.from = from;
    UIDocumentPickerViewController *files = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:@[UTTypeZIP] asCopy:NO];
    files.delegate = import;
    objc_setAssociatedObject(files, &key, import, OBJC_ASSOCIATION_RETAIN_NONATOMIC); // the delegate is weak
    [from presentViewController:files animated:YES completion:nil];
}

#pragma mark - The manager

@implementation HeatProfileManager {
    HeatCardList *_list;
    NSArray<HeatProfile *> *_profiles; // as shown
    BOOL _wide;
}

- (instancetype)init {
    if ((self = [super initWithNibName:nil bundle:nil])) {
        self.title = @"Profile Manager";
        HeatGlassSheet(self);
    }
    return self;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HeatGlassBackdrop(self);
    __weak HeatProfileManager *weakSelf = self;
    UIView *close = HeatSheetHeader(self, @[HeatSheetHeaderButton(HeatSheetSymbol(@"plus"), @"Add", HeatPadX, @"Add",
                                                                  ^{ if (weakSelf) HeatAskForNewProfile(weakSelf); })]);
    _list = [[HeatCardList alloc] initWithDeleted:^(NSInteger index) {
        HeatProfileManager *me = weakSelf;
        if (me && index < (NSInteger)me->_profiles.count) [me askToDelete:me->_profiles[(NSUInteger)index]];
    }];
    UIStackView *bar = [[UIStackView alloc] initWithArrangedSubviews:@[
        HeatSheetButton(@"Export", HeatSheetSymbol(@"square.and.arrow.up"), NO, ^{ [weakSelf chooseExport]; }),
        HeatSheetButton(@"Import", HeatSheetSymbol(@"square.and.arrow.down"), YES, ^{ if (weakSelf) HeatImportProfiles(weakSelf); })]];
    bar.distribution = UIStackViewDistributionFillEqually;
    bar.spacing = 12;
    for (UIView *view in @[_list, bar]) {
        view.translatesAutoresizingMaskIntoConstraints = NO;
        [self.view addSubview:view];
    }
    UILayoutGuide *safe = self.view.safeAreaLayoutGuide;
    NSLayoutConstraint *low = [bar.bottomAnchor constraintEqualToAnchor:safe.bottomAnchor constant:-12];
    NSLayoutConstraint *broad = [bar.widthAnchor constraintEqualToAnchor:safe.widthAnchor constant:-48];
    low.priority = broad.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [_list.topAnchor constraintEqualToAnchor:close.bottomAnchor constant:14],
        [_list.bottomAnchor constraintEqualToAnchor:bar.topAnchor constant:-12],
        [_list.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor],
        [_list.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor],
        [bar.centerXAnchor constraintEqualToAnchor:safe.centerXAnchor],
        [bar.widthAnchor constraintLessThanOrEqualToConstant:420],
        [bar.bottomAnchor constraintLessThanOrEqualToAnchor:self.view.bottomAnchor constant:-20], // the sheet's round corners
        low, broad,
    ]];
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(showCards) name:HeatProfileChanged object:nil];
    [self showCards];
}

- (void)viewDidLayoutSubviews {
    [super viewDidLayoutSubviews];
    const BOOL wide = self.view.bounds.size.width >= 560;
    if (wide == _wide) return;
    _wide = wide;
    [self showCards];
}

// A card for each profile. Swiped to the left, it can be deleted.
- (void)showCards {
    _profiles = HeatProfiles();
    NSString *active = HeatActiveProfile().name;
    NSMutableArray<UIView *> *cards = [NSMutableArray array];
    __weak HeatProfileManager *weakSelf = self;
    for (HeatProfile *profile in _profiles) {
        UIButton *select = HeatButton(@"Select Profile", NO);
        select.enabled = ![profile.name isEqualToString:active];
        [select addAction:[UIAction actionWithHandler:^(UIAction *action) {
            NSString *problem = HeatSelectProfile(profile);
            HeatProfileManager *me = weakSelf;
            if (problem && me) Tell(me, @"Profile not switched", problem);
        }] forControlEvents:UIControlEventTouchUpInside];
        // With a controller the whole card is what has the outline: A selects it, Y deletes it.
        UIButton *remove = HeatButton(@"Delete", NO);
        __weak UIButton *weakRemove = remove;
        HeatPadKeepIcon(remove, ^{ [weakRemove setImage:HeatPadIcon(HeatPadY, 19) forState:UIControlStateNormal]; });
        UIColor *red = UIColor.systemRedColor; // as behind the bin a swipe shows
        remove.tintColor = red;
        [remove setTitleColor:red forState:UIControlStateNormal];
        [remove setTitleColor:[red colorWithAlphaComponent:0.5] forState:UIControlStateHighlighted];
        remove.hidden = YES;
        [remove addAction:[UIAction actionWithHandler:^(UIAction *action) { [weakSelf askToDelete:profile]; }]
            forControlEvents:UIControlEventTouchUpInside];
        select.padKey = HeatPadA;
        remove.padKey = HeatPadY;
        UIView *buttons = HeatCardButtons(select, remove);
        remove.imageEdgeInsets = UIEdgeInsetsMake(0, -4, 0, 4);
        remove.titleEdgeInsets = UIEdgeInsetsMake(0, 4, 0, -4);
        UIView *card = HeatProfileCard(profile, YES, _wide, [HeatBackground() colorWithAlphaComponent:0.5], buttons);
        card.padCard = YES;
        [cards addObject:card];
    }
    _list.cards = cards;
}

- (void)askToDelete:(HeatProfile *)profile {
    if (self.presentedViewController) return; // tapped twice
    HeatAlert *alert = [[HeatAlert alloc] initWithTitle:[NSString stringWithFormat:@"Delete %@?", profile.name]
                                                message:@"This also deletes its save, play time and settings. It can't be undone."];
    [alert add:@"Cancel" style:UIAlertActionStyleCancel handler:nil];
    __weak HeatProfileManager *weakSelf = self;
    [alert add:@"Delete" style:UIAlertActionStyleDestructive handler:^{
        NSString *problem = HeatDeleteProfile(profile);
        HeatProfileManager *me = weakSelf;
        if (!me) return;
        if (problem) Tell(me, @"Profile not deleted", problem);
        else if (!me->_profiles.count) [me closeWhenFree]; // back to the home screen, which offers to make or import one
    }];
    [self presentViewController:alert.controller animated:YES completion:nil];
}

- (void)closeWhenFree {
    if (!self.presentedViewController) {
        [self dismissViewControllerAnimated:YES completion:nil];
        return;
    }
    __weak HeatProfileManager *weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{ [weakSelf closeWhenFree]; });
}

- (void)chooseExport {
    if (self.presentedViewController) return; // tapped twice
    NSArray<HeatProfile *> *all = _profiles;
    __weak HeatProfileManager *weakSelf = self;
    HeatCheckList *list = [[HeatCheckList alloc] initWithTitle:@"Export Profiles" names:[all valueForKey:@"name"]
                                                       checked:[NSIndexSet indexSetWithIndexesInRange:NSMakeRange(0, all.count)]
                                                        action:@"Export"
                                                          done:^(NSIndexSet *checked) { [weakSelf export:[all objectsAtIndexes:checked]]; }];
    [self presentViewController:list animated:YES completion:nil];
}

- (void)export:(NSArray<HeatProfile *> *)profiles {
    NSDateFormatter *format = [NSDateFormatter new];
    format.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
    format.dateFormat = @"yyyyMMdd-HHmm";
    NSFileManager *manager = NSFileManager.defaultManager;
    for (NSString *old in [manager contentsOfDirectoryAtPath:NSTemporaryDirectory() error:nil])
        if ([old hasPrefix:@"Heat-profiles-"]) [manager removeItemAtPath:[NSTemporaryDirectory() stringByAppendingPathComponent:old] error:nil];
    NSString *zip = [NSTemporaryDirectory() stringByAppendingPathComponent:
        [NSString stringWithFormat:@"Heat-profiles-%@.zip", [format stringFromDate:NSDate.date]]];
    NSString *problem = HeatExportProfiles(profiles, zip);
    if (problem) Tell(self, @"Export failed", problem);
    else Show(self, [[UIDocumentPickerViewController alloc] initForExportingURLs:@[[NSURL fileURLWithPath:zip]] asCopy:YES]);
}

@end
