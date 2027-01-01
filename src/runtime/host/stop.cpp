#include "stop.h"

#include "host.h"

#include <algorithm>
#include <atomic>
#include <vector>

namespace host {
namespace {

struct Stoppable {
    void *thread;
    std::atomic<const void *> waits{nullptr};
    std::atomic<uint32_t> expected{0};
};

std::mutex lock;
std::vector<Stoppable *> all;
std::atomic<int> coming{0};
std::atomic<bool> stopping{false};
thread_local Stoppable *mine = nullptr;
uint64_t code_from = 0, code_to = 0;
void (*leave_code)() = nullptr;

} // namespace

void SetGameCode(uint64_t from, uint64_t to, void (*leave)()) { code_from = from, code_to = to, leave_code = leave; }
bool InGameCode(uint64_t code) { return code >= code_from && code < code_to; }
void (*LeaveGameCode())() { return leave_code; }

void ThreadComes() { coming++; }
void ThreadStaysAway() { coming--; }

void BecomeStoppable() {
    auto *me = new Stoppable{ThisThread()};
    {
        const std::lock_guard hold(lock);
        all.push_back(me);
        mine = me;
        coming--;
    }
    StopHere();
}

bool Stops() { return mine && stopping; }

void StopHere() {
    if (Stops()) ExitThread();
}

void BeginWait(const void *word, uint32_t expected) {
    if (!mine) return;
    mine->expected = expected;
    mine->waits = word; // before it looks: StopThreads() says it first and then wakes all that wait
    StopHere();
}

void EndWait() {
    if (!mine) return;
    mine->waits = nullptr;
    StopHere();
}

void ForgetThread() {
    if (!mine) return;
    const std::lock_guard hold(lock);
    std::erase(all, mine);
    delete std::exchange(mine, nullptr);
}

const void *ThisOne() { return mine; }

bool See(const void *one, Seen *seen) {
    const std::lock_guard hold(lock);
    const auto found = std::find(all.begin(), all.end(), one);
    if (found == all.end()) return false;
    seen->word = (*found)->waits, seen->expected = (*found)->expected;
    if ((*found)->thread) ThreadState((*found)->thread, seen);
    return true;
}

bool StopThreads(uint64_t nanoseconds) {
    const uint64_t until = Now() + nanoseconds;
    stopping = true;
    for (;;) {
        {
            const std::lock_guard hold(lock);
            if (all.empty() && !coming) break;
            for (Stoppable *each : all) {
                if (const void *word = each->waits) WakeAll(word);
                else Interrupt(each->thread);
            }
        }
        if (Now() > until) return false;
        Sleep(2000000);
    }
    Sleep(20000000); // the last of them are still on their way out
    return true;
}

void AllowThreads() { stopping = false; }

} // namespace host
