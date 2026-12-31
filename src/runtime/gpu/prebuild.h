// Before the game starts: what it needed of Metal before is built, so that it need not wait for it.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// `own`: the list of this phone, which goes on growing while the game runs (pipeline_list.h).
// `shipped`: that of the app, or null. Takes seconds to a minute: not for the main thread. `step` is
// called on several threads, first with 0 done; both count pipelines.
void HeatPrebuild(const char *own, const char *shipped, void (^step)(uint32_t done, uint32_t all));
// Lets a HeatPrebuild() that runs end soon; `false`: the next one may run.
void HeatCancelPrebuild(bool on);
// How many pipelines a list has.
uint32_t HeatCountPipelines(const char *list);

#ifdef __cplusplus
}
#endif
