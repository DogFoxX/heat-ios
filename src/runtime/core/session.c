#include "session.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

enum { kMagic = 0x48535331 };

static HeatSession unsaved, *now = &unsaved;

HeatSession *HeatSessionNow(void) { return now; }

HeatSession HeatSessionOpen(const char *path) {
    HeatSession last = {0};
    const int file = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (file < 0) return last;
    if (ftruncate(file, sizeof last) == 0) {
        // Written to memory only; the system saves it, also for an app it has closed.
        void *map = mmap(NULL, sizeof last, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
        if (map != MAP_FAILED) {
            now = map;
            if (now->magic == kMagic) last = *now;
            *now = (HeatSession){.magic = kMagic};
        }
    }
    close(file);
    return last;
}
