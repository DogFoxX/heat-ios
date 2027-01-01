#import "Profiles.h"

// When a profile was last played and for how long in all, for the launcher.
NSString *HeatLastPlayed(HeatProfile *profile); // "01 Jan 2026" or "Jan 01, 2026", as the system has it; "—" if never
NSString *HeatPlayTime(HeatProfile *profile);   // "1min", "1hrs" or "1hrs 1min"; "—" if never
NSString *HeatShortDate(NSDate *date, BOOL time); // as the first, and with the time "01 Jan 2026, 14:05"

// While the game runs with it. iOS may close the app at any time, so the time is written down as it passes.
void HeatStartPlayHistory(HeatProfile *profile);
void HeatStopPlayHistory(void);
