#import "PlayHistory.h"
#import <UIKit/UIKit.h>

NSString *HeatShortDate(NSDate *date, BOOL time) {
    NSDateFormatter *format = [NSDateFormatter new];
    format.locale = NSLocale.currentLocale;
    [format setLocalizedDateFormatFromTemplate:time ? @"ddMMMyyyyjjmm" : @"ddMMMyyyy"];
    return [format stringFromDate:date];
}

NSString *HeatLastPlayed(HeatProfile *profile) { return profile.lastPlayed ? HeatShortDate(profile.lastPlayed, NO) : @"—"; }

NSString *HeatPlayTime(HeatProfile *profile) {
    if (!profile.lastPlayed) return @"—";
    const long minutes = (long)profile.playSeconds / 60;
    if (minutes < 60) return [NSString stringWithFormat:@"%ldmin", minutes];
    if (minutes % 60 == 0) return [NSString stringWithFormat:@"%ldhrs", minutes / 60];
    return [NSString stringWithFormat:@"%ldhrs %ldmin", minutes / 60, minutes % 60];
}

static NSTimer *timer;

void HeatStopPlayHistory(void) {
    [timer invalidate];
    timer = nil;
}

void HeatStartPlayHistory(HeatProfile *profile) {
    if (timer) return;
    HeatAddPlayTime(profile, 0);
    const NSInteger step = 10;
    // Not on the main thread: the game may be keeping the storage busy.
    dispatch_queue_t queue = dispatch_queue_create("heat.play-time", DISPATCH_QUEUE_SERIAL);
    timer = [NSTimer scheduledTimerWithTimeInterval:step repeats:YES block:^(NSTimer *t) {
        if (UIApplication.sharedApplication.applicationState != UIApplicationStateActive) return;
        dispatch_async(queue, ^{ HeatAddPlayTime(profile, step); });
    }];
}
