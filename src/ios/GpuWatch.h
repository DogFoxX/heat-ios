// Finds what hangs the graphics chip. Every command buffer of the app is watched, whoever makes it:
// one that takes too long is named in the log, and so is one that fails. iOS resets the chip after
// some seconds and discards the others in line, which are not to blame.
#import <Foundation/Foundation.h>

FOUNDATION_EXPORT void HeatWatchGPU(void);
// Call a few times a second: logs those that wait for long, once each. Gives the longest wait in seconds.
FOUNDATION_EXPORT double HeatCheckGPU(void);
