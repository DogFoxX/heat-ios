// The game's threads. Each has a thread of the system below, a context with its registers and, in the
// game's memory, a stack and a thread block (what fs points at) with the modules' thread variables
// below it.
#pragma once
#include "../guest.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace kernel {

inline constexpr uint32_t kKeys = 256;

// Offsets in the thread block. The first is the ABI's, 0x28 the stack protector's; the translated
// code finds the context at 0x70. 0x80 is for the test host (src/pc/entry.s).
enum ThreadBlock : uint64_t { kSelf = 0, kPthread = 0x10, kCanary = 0x28, kContextSlot = 0x70, kThreadSlot = 0x78, kStackBelow = 0x80, kErrno = 0x100, kNetErrno = 0x104 };

struct ThreadAttributes {
    uint64_t stack = 0, stack_bytes = 1 << 20, guard_bytes = kDefaultGuard;
    int32_t priority = 700, policy = 1; // FIFO
    bool detached = false, inherit = false;
    uint64_t affinity = 0x7F;
    static constexpr uint64_t kDefaultGuard = 0x4000;
};

// Says for a report what an object is that a thread waits for, and which Thread holds it. The object may be gone
// by then, so it is only looked at with host::Look().
using Teller = void (*)(const void *object, char *text, size_t room, const void **owner);

// A thread as it was at one moment.
struct ThreadReport {
    const void *thread, *host; // only to compare, and for host::See()
    uint32_t id, waited;       // how often so far
    std::string name;
    bool over;
    const char *waits; // null: it does not
    const void *object;
    Teller tell;
    uint64_t detail, since;
    uint64_t rbp, rsp; // at the last call of ours
};

class Thread {
  public:
    static Thread *Current();
    // The one the game knows by this handle, or null.
    static Thread *Of(uint64_t handle);

    // Starts function(argument) of the game. An error number.
    static int32_t Start(uint64_t *handle, const ThreadAttributes &attributes, uint64_t function, uint64_t argument, const char *name);
    // Makes the calling host thread one of the game's, with a stack of its own.
    static Thread *Adopt(const char *name, uint64_t stack_bytes);

    [[noreturn]] void Exit(uint64_t result); // the calling one
    static int32_t Join(uint64_t handle, uint64_t *result);
    static int32_t Detach(uint64_t handle);

    static std::vector<ThreadReport> Reports(); // of all

    uint64_t handle() const { return ctx.fs_base; }

    GuestContext ctx{}; // first: the context's address is the thread's
    std::string name;
    uint32_t id = 0;
    ThreadAttributes attributes;
    uint32_t read_locks = 0; // rwlocks held for reading
    uint64_t values[kKeys] = {};
    uint32_t value_generations[kKeys] = {};
    // For reports: what it waits in, for which object, with which wish, and since when; how often it waited.
    std::atomic<const char *> waits{nullptr};
    std::atomic<const void *> waits_for{nullptr};
    std::atomic<Teller> tell{nullptr};
    std::atomic<uint64_t> detail{0}, since{0};
    std::atomic<uint32_t> waited{0};

  private:
    bool Build(uint64_t stack, uint64_t stack_bytes);
    void Remove();
    static void Run(void *self);

    uint64_t function_ = 0, argument_ = 0, result_ = 0;
    uint64_t block_ = 0, block_bytes_ = 0;
    bool own_stack_ = false;
    std::atomic<uint32_t> state_{0}; // 0 runs, 1 over
    std::atomic<const void *> host_{nullptr}; // host::ThisOne()
};

// Says in reports what the thread waits in, while it lives.
class Waiting {
  public:
    explicit Waiting(const char *what, const void *object = nullptr, Teller tell = nullptr, uint64_t detail = 0);
    ~Waiting() {
        if (thread_) thread_->waits = nullptr;
    }

  private:
    Thread *thread_;
};

// The thread variables of the modules that are there from the start. offset: how far below the thread block.
struct ThreadVariables {
    uint64_t start, start_bytes, bytes, offset;
};
void SetThreadVariables(std::vector<ThreadVariables> modules);

} // namespace kernel
