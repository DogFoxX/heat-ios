#import "PlayHistory.h"
#import <UIKit/UIKit.h>

static NSString *const kLast = @"lastPlayed", *const kSeconds = @"playSeconds";

NSString *HeatLastPlayed(void) {
    NSDate *last = [NSUserDefaults.standardUserDefaults objectForKey:kLast];
    if (![last isKindOfClass:NSDate.class]) return @"—";
    NSDateFormatter *format = [NSDateFormatter new];
    format.locale = NSLocale.currentLocale;
    [format setLocalizedDateFormatFromTemplate:@"ddMMMyyyy"];
    return [format stringFromDate:last];
}

NSString *HeatPlayTime(void) {
    NSUserDefaults *saved = NSUserDefaults.standardUserDefaults;
    if (![saved objectForKey:kLast]) return @"—";
    const long minutes = (long)[saved integerForKey:kSeconds] / 60;
    if (minutes < 60) return [NSString stringWithFormat:@"%ldmin", minutes];
    if (minutes % 60 == 0) return [NSString stringWithFormat:@"%ldhrs", minutes / 60];
    return [NSString stringWithFormat:@"%ldhrs %ldmin", minutes / 60, minutes % 60];
}

static NSTimer *timer;

void HeatStopPlayHistory(void) {
    [timer invalidate];
    timer = nil;
}

void HeatStartPlayHistory(void) {
    if (timer) return;
    NSUserDefaults *saved = NSUserDefaults.standardUserDefaults;
    [saved setObject:NSDate.date forKey:kLast];
    const NSInteger step = 10;
    timer = [NSTimer scheduledTimerWithTimeInterval:step repeats:YES block:^(NSTimer *t) {
        if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;
        [saved setInteger:[saved integerForKey:kSeconds] + step forKey:kSeconds];
    }];
}
