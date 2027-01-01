#import <Foundation/Foundation.h>

// Documents/cache: what the game needed of Metal, to have it ready the next time.
FOUNDATION_EXPORT NSString *HeatCacheFolder(void);
// What keeps the game from starting, or nil.
FOUNDATION_EXPORT NSString *HeatBootProblem(void);

// Memory.m: count what Metal allocates from now on, and log who holds how much.
FOUNDATION_EXPORT void HeatCountGPUMemory(void);
FOUNDATION_EXPORT void HeatLogGPUMemory(void);
// An address in code as text: as in out/Heat.map, or the library's name and the place in it. Good
// until this thread's next call.
FOUNDATION_EXPORT const char *HeatCodePlace(uintptr_t code);

// A question or message of the game (runtime/system/system.h).
@interface HeatQuestion : NSObject
@property(nonatomic, copy) NSString *text;
@property(nonatomic, copy) NSArray<NSString *> *buttons; // none: it stays until the game takes it away
@property(nonatomic) NSInteger progress;                 // percent; -1: no bar
@property(nonatomic, copy) void (^answer)(NSInteger button);
@end

// What the game's screen does for the running game. All are called on the main thread.
@interface HeatBootScreen : NSObject
@property(nonatomic, copy) void (^building)(uint32_t done, uint32_t all); // while the pipelines it needed before are built
@property(nonatomic, copy) void (^built)(void (^start)(void)); // they are; the game waits until `start` is called
@property(nonatomic, copy) void (^say)(NSString *text, BOOL stays); // for the player; it stays if it is the end
@property(nonatomic, copy) void (^ask)(HeatQuestion *question); // instead of the one before; nil: nothing more to ask
@property(nonatomic, copy) void (^ended)(void); // the game ended itself: HeatEndGame() is to be called
@end

// Starts the game. The log must be open. On the main thread.
FOUNDATION_EXPORT void HeatBoot(HeatBootScreen *screen);
// Writes into the log what the game is at: for loading that never ends. Any time, any thread.
FOUNDATION_EXPORT void HeatReportGame(NSString *why);
// Ends the game, also one that is still starting, and gives its memory back; then `done` is called, and it can be
// started again. The screen hears nothing more. NO: a thread of the game did not end, and the app must be closed. Main thread.
FOUNDATION_EXPORT void HeatEndGame(void (^done)(BOOL ended));
