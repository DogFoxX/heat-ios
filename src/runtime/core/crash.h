// Writes a report into the log when the app crashes: what happened, where in the app and in the
// game, both register sets and both call stacks. Then iOS makes its own report as usual.
//
// "Heat 0x1..." is an address as in out/Heat.map, "game 0x..." one of the original program.
#pragma once
#ifdef __cplusplus
extern "C"
#endif
void HeatReportCrashes(void);
