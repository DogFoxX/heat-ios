#import "AppLog.h"
#import "Launcher.h"

// iOS 27 does not launch an app built with its SDK that has no scenes. The scene is also declared
// in Info.plist (tools/build_ipa.py).
@interface HeatScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation HeatScene
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session options:(UISceneConnectionOptions *)options {
    if (![scene isKindOfClass:UIWindowScene.class]) return;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = [HeatLauncher new];
    [self.window makeKeyAndVisible];
}
@end

@interface HeatApp : UIResponder <UIApplicationDelegate>
@end
@implementation HeatApp
- (BOOL)application:(UIApplication *)application didFinishLaunchingWithOptions:(NSDictionary *)options {
    HeatStartLog(NO);
    return YES;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(HeatApp.class));
    }
}
