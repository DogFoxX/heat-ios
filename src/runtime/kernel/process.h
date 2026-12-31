// The game as a process: from its image to its main function.
#pragma once
#include "memory.h"

namespace kernel {

struct ProcessSetup {
    Layout layout;
    uint64_t direct_bytes, flexible_bytes; // how much memory the game gets
};

// Sets up memory and modules. The image must be in place already.
void Prepare(const ProcessSetup &setup);

// Starts the game on a thread of its own. If it ends by itself, it calls the function given to OnEnd, on one
// of its threads, and then waits for Stop().
bool Start();
void OnEnd(void (*function)(int32_t status));

// Quitting it, in this order: Stop() ends its threads (host/stop.h), wherever they are. False if one does not
// end: then nothing of the game can be taken away. Next, whoever works for it must finish: the renderer, the
// sound, the reads in the background. Reset() then gives all memory back and makes everything as before Prepare().
bool Stop();
void Reset();

} // namespace kernel
