// The app's one log, Documents/log.txt. Any thread may write to it.
//
//  Off     nothing is opened, moved or written: the last log stays.
//  Normal  what a problem needs and what costs nothing: the app, the game's start and end, settings,
//          the device, errors, crashes.
//  Debug   everything, also a line for something each second. Costs battery.
//
// Normal lines are in the file when the call returns, with the Debug lines before them; Debug lines
// alone are gathered for up to a second.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { kHeatLogOff, kHeatLogNormal, kHeatLogDebug } HeatLogLevel;

// anew: the log there becomes <name>.prev.txt and an empty one starts; otherwise it goes on.
void HeatLogOpen(const char *path, bool anew);
void HeatLogSetLevel(HeatLogLevel level); // also with the log open
bool HeatLogIsDebug(void);                // ask before work that is only done for the log

void HeatLog(const char *tag, const char *format, ...) __attribute__((format(printf, 2, 3)));
void HeatLogDebug(const char *tag, const char *format, ...) __attribute__((format(printf, 2, 3)));
void HeatLogFlush(void);

// What PS4Recomp's runtime printed: whole lines are taken from `text`, the rest waits for the next
// call (one thread only). At Normal only those that report a problem count, a few of each kind.
void HeatLogPrinted(const char *text, size_t length);

// For the crash handler, after which nothing else is written. It must not wait or allocate.
void HeatLogCrashBegin(void);
void HeatLogCrash(const char *format, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
