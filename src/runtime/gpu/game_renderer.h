// Our renderer in the running game. The game's threads only leave their work here; one thread reads the
// commands and encodes them, and Metal's threads write back what the game waits for.
#pragma once
#include <cstdint>
#include <vector>

namespace gpu {

struct Submitted {
    uint64_t address;
    uint32_t words;
};

struct Flip {
    uint64_t address = 0;
    uint32_t width = 0, height = 0, format = 0;
    void (*reached)(void *) = nullptr; // when everything before it has been read
    void (*done)(void *) = nullptr;    // when it is on its way to the display; flips are done in order
    void *argument = nullptr;
};

// These may be called on any thread and don't wait, except Forget().
class GameRenderer {
  public:
    static GameRenderer &Start(); // the first call starts it
    static GameRenderer *Running(); // null: not started, or it gave up
    // Ends it once all it was given is done, and gives its memory back. Only when no thread of the game is left.
    static void Stop();
    virtual ~GameRenderer() = default;

    virtual void Graphics(std::vector<Submitted> buffers) = 0;
    // `read_position` becomes `end` once the ring has been read up to there.
    virtual void Compute(uint32_t slot, uint32_t pipe, Submitted part, uint32_t *read_position, uint32_t end) = 0;
    virtual void Present(const Flip &flip) = 0;
    // The ring starts anew. Returns when nothing is left of what it had.
    virtual void Forget(uint32_t slot) = 0;
    // The processor wrote there without the game's doing / the memory there is another now.
    virtual void MemoryWritten(uint64_t address, uint64_t bytes) = 0;
    virtual void MemoryMapped(uint64_t address, uint64_t bytes) = 0;
    virtual void LookAgain() = 0; // something that a queue may wait for has changed
    // iOS gives an app in the background nothing of the graphics chip, and throws away what it still has
    // there. Waits up to two seconds until all is done.
    virtual void Pause(bool on) = 0;
};

// From the renderer to the game: an interrupt of the graphics chip. 0-6: compute pipe, 0x40: graphics.
void Interrupt(uint32_t number);

} // namespace gpu
