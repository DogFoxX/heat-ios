#import "LiveContainer.h"
#include <stdlib.h>
#include <unistd.h>

// LiveContainer's own (its LCSharedUtils.m and utils.h), only there when it runs the app.
@protocol HeatLCSharedUtils
+ (BOOL)launchToGuestAppWithURL:(NSURL *)url;
@end
@interface NSUserDefaults (HeatLiveContainer)
+ (bool)isLiveProcess;
@end

static Class<HeatLCSharedUtils> Utils(void) { return (Class<HeatLCSharedUtils>)NSClassFromString(@"LCSharedUtils"); }

BOOL HeatInLiveContainer(void) { return getenv("LC_HOME_PATH") && Utils(); }

BOOL HeatReturnToLiveContainer(void) {
    if (!HeatInLiveContainer()) return NO;
    if ([NSUserDefaults respondsToSelector:@selector(isLiveProcess)] && [NSUserDefaults isLiveProcess]) _exit(0);
    if (![(id)Utils() respondsToSelector:@selector(launchToGuestAppWithURL:)]) return NO;
    // "ui" is LiveContainer itself. It is opened again, and this process is killed once iOS agreed.
    return [Utils() launchToGuestAppWithURL:[NSURL URLWithString:@"livecontainer://livecontainer-launch?bundle-name=ui"]];
}
