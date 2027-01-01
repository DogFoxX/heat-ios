// Ending the game's threads from outside, for quitting the game without closing the app.
//
// A thread ends itself, at the next moment when it holds nothing of ours: when it waits (host::Wait) or
// sleeps (host::Sleep), or while it runs the game's own code. So nothing may call those two while it holds a
// lock. What such a thread has on its stack is not destroyed: whoever counts on that starts anew (core/reset.h).
#pragma once
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace host {

// Where the game's own code is. `leave`: where such a thread goes on (Windows only, which has no signals).
void SetGameCode(uint64_t from, uint64_t to, void (*leave)() = nullptr);

void ThreadComes();     // before a thread is started that will call BecomeStoppable()...
void ThreadStaysAway(); // ...and if it could not be started
void BecomeStoppable(); // the calling thread, from here on

// Ends the calling thread if it is one of these and they are to stop. It must hold no lock.
void StopHere();
// Ends all of them; false if some are still there after so many nanoseconds. Not from one of them.
bool StopThreads(uint64_t nanoseconds);
void AllowThreads(); // they may start again

// As changed.wait(hold, done), for these threads.
template <class Done> void WaitUntil(std::condition_variable &changed, std::unique_lock<std::mutex> &hold, Done done) {
    while (!changed.wait_for(hold, std::chrono::milliseconds(50), done)) {
        hold.unlock();
        StopHere();
        hold.lock();
    }
}

// --- For reports --------------------------------------------------------------------------------

const void *ThisOne(); // the calling thread, for See(); null: none of these
struct Seen {
    const void *word = nullptr; // it sleeps while this is `expected`
    uint32_t expected = 0;
    bool asleep = false;        // iOS only
    uint64_t worked = 0;        // nanoseconds on a processor
};
bool See(const void *one, Seen *seen); // false: it has ended

// --- Between stop.cpp and the system's own part -------------------------------------------------

void BeginWait(const void *word, uint32_t expected); // Wait(): what the thread sleeps on, and while it is what
void EndWait();
void ForgetThread();              // the calling one ends
bool Stops();                     // the calling thread is to end
void *ThisThread();               // for Interrupt(), until the thread has ended
void Interrupt(void *thread);     // if it runs the game's code, it ends
bool InGameCode(uint64_t code);
void ThreadState(void *thread, Seen *seen); // `asleep` and `worked`
void (*LeaveGameCode())();

} // namespace host
