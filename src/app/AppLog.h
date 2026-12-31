#import <Foundation/Foundation.h>

// The log (src/runtime/core/log.h) as the app uses it: Documents/log.txt, and log.prev.txt before it.
NSURL *HeatLogFile(void);
// When the app starts: goes on with the log there, so that the one of a crash stays, and says how the
// last session ended. When the game starts: a new log. Both write down the device.
void HeatStartLog(BOOL game);
void HeatApplyLogLevel(void); // after the setting has changed
