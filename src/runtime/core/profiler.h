// What the processor's time goes into, for the log at Debug: some hundred times a second it looks at
// what a thread is doing. Every 30 seconds the log gets the functions that were seen most, those of
// Heat by their address in out/maps/Heat-<version>.map (tools/profile_names.py names them), and the busiest threads.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// The calling thread is one to look at; `all`: and to list the busiest of all with. Does nothing unless the log is at Debug; `HEAT_NO_PROFILE`
// turns it off.
void HeatProfileThisThread(const char *name, int all);
// Logs on which cores the calling thread and the whole app ran since the last call, and how fast those were:
// the phone lowers their clock when it gets warm. Always from the same thread.
void HeatLogCores(void);

#ifdef __cplusplus
}
#endif
