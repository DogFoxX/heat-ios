// What PS4Recomp's runtime prints to stdout and stderr goes into the app's log (log.h).
#pragma once
#ifdef __cplusplus
extern "C"
#endif
// From here on; until the process ends.
void HeatCaptureOutput(void);
