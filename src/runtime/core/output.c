#include "output.h"

#include "log.h"
#include "session.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int reading, original[2];
static atomic_bool all_read;

static void *Read(void *unused) {
    // Those who print wait for this thread once the pipe is full.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_setname_np("log");
    static char text[65536];
    for (;;) {
        const ssize_t length = read(reading, text, sizeof text);
        if (length < 0 && errno == EINTR) continue;
        if (length <= 0) break;
        HeatLogPrinted(text, (size_t)length);
    }
    atomic_store(&all_read, true);
    return NULL;
}

// The runtime ends the app with exit() after telling why.
static void AtExit(void) {
    for (int i = 0; i < 2; i++) dup2(original[i], STDOUT_FILENO + i); // closes the pipe
    for (int ms = 0; ms < 1000 && !atomic_load(&all_read); ms++) nanosleep(&(struct timespec){0, 1000000}, NULL);
    HeatLog("app", "the app ended itself");
    HeatSessionNow()->state = kSessionEnded;
    HeatLogFlush();
}

void HeatCaptureOutput(void) {
    int ends[2];
    pthread_t thread;
    if (reading || pipe(ends)) return;
    reading = ends[0];
    if (pthread_create(&thread, NULL, Read, NULL)) {
        HeatLog("log", "no thread for the runtime's output: %s", strerror(errno));
        return;
    }
    pthread_detach(thread);
    for (int i = 0; i < 2; i++) {
        original[i] = dup(STDOUT_FILENO + i);
        dup2(ends[1], STDOUT_FILENO + i);
    }
    close(ends[1]);
    atexit(AtExit);
}
