#import <Foundation/Foundation.h>

// When Heat was last played and for how long in all, for the launcher's home screen.
NSString *HeatLastPlayed(void); // "01 Jan 2026" or "Jan 01, 2026", as the system has it; "—" if never
NSString *HeatPlayTime(void);   // "1min", "1hrs" or "1hrs 1min"; "—" if never

// While the game runs. iOS may close the app at any time, so the time is written down as it passes.
void HeatStartPlayHistory(void);
void HeatStopPlayHistory(void);
