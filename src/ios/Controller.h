#import <Foundation/Foundation.h>

// The first controller is the PS4's: its buttons, sticks and motors.
FOUNDATION_EXPORT void HeatStartController(void); // main thread, before the game starts
FOUNDATION_EXPORT void HeatStopController(void);  // the game ends; its motors stop
// To the app: the game sees the controller, but nothing pressed on it. Back to the game: once
// everything has been let go, as the button that closed a dialog isn't the game's.
FOUNDATION_EXPORT void HeatGivePadsToApp(BOOL app);
