// How the last run of the game ended. iOS closes an app that uses too much memory without a word;
// what is noted here stays readable then, and the next start of the app can say it.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t magic;
    enum { kSessionNone, kSessionRuns, kSessionInBackground, kSessionEnded, kSessionCrashed } state;
    uint32_t used, left, peak; // MiB
    uint32_t memory_warnings;
    uint64_t frames;
    double seconds;
} HeatSession;

// The file at `path` as the last run left it (zeros if there is none), and a new one in its place.
HeatSession HeatSessionOpen(const char *path);
// The running one, to be kept up to date; never NULL.
HeatSession *HeatSessionNow(void);

#ifdef __cplusplus
}
#endif
