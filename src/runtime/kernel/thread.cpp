#include "thread.h"

#include "../core/call.h"
#include "../core/enter.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../host/stop.h"
#include "errors.h"
#include "memory.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>

static_assert(offsetof(GuestContext, rax) == 0);

namespace guest {

uint8_t *memory = nullptr;

GuestContext *Context() {
    kernel::Thread *thread = kernel::Thread::Current();
    return thread ? &thread->ctx : nullptr;
}

uint64_t Call(uint64_t function, std::initializer_list<uint64_t> arguments) {
    GuestContext *ctx = Context();
    uint64_t kept[17]; // rax to r15 and rip
    memcpy(kept, &ctx->rax, sizeof kept);
    uint64_t *to[] = {&ctx->rdi, &ctx->rsi, &ctx->rdx, &ctx->rcx, &ctx->r8, &ctx->r9};
    size_t i = 0;
    for (const uint64_t argument : arguments) *to[i++] = argument;
    ctx->rsp = (ctx->rsp - 256) & ~15ull; // past what the caller keeps below its stack pointer
    EnterGuest(ctx, function);
    const uint64_t result = ctx->rax;
    memcpy(&ctx->rax, kept, sizeof kept);
    return result;
}

} // namespace guest

namespace kernel {
namespace {

constexpr size_t kHostStack = 1 << 20;  // the translated code keeps 16 bytes there for each call
constexpr uint64_t kSpareStack = 0x10000; // system functions on the PS4 use the game's stack too

thread_local Thread *current;
std::mutex lock; // for all of this
std::map<uint64_t, Thread *> threads;
std::vector<ThreadVariables> variables;
uint64_t variable_bytes;
std::atomic<uint32_t> next_id{1000};
std::atomic<uint64_t> finish; // the C library's, runs when a thread ends

struct Key {
    bool used = false;
    uint32_t generation = 0;
    uint64_t destructor = 0;
};
Key keys[kKeys];

uint64_t Up(uint64_t value, uint64_t to) { return (value + to - 1) & ~(to - 1); }

const core::Reset reset([] {
    for (const auto &[handle, thread] : threads) delete thread; // their stacks go with the game's memory
    threads.clear();
    variables.clear();
    variable_bytes = 0;
    next_id = 1000;
    finish = 0;
    for (Key &key : keys) key = {};
});

} // namespace

void SetErrno(int32_t error) { *ErrnoPlace() = error; }
int32_t *ErrnoPlace() { return guest::At<int32_t>(guest::Context()->fs_base + kErrno); }

void SetThreadVariables(std::vector<ThreadVariables> modules) {
    variables = std::move(modules);
    for (const ThreadVariables &v : variables) variable_bytes = std::max(variable_bytes, Up(v.offset, 64));
}

Thread *Thread::Current() { return current; }

Thread *Thread::Of(uint64_t handle) {
    if (current && current->handle() == handle) return current;
    std::lock_guard hold(lock);
    const auto found = threads.find(handle);
    return found == threads.end() ? nullptr : found->second;
}

std::vector<ThreadReport> Thread::Reports() {
    std::lock_guard hold(lock);
    std::vector<ThreadReport> all;
    for (const auto &[handle, t] : threads)
        all.push_back({t, t->host_, t->id, t->waited, t->name, t->state_ != 0, t->waits, t->waits_for, t->tell, t->detail, t->since, t->ctx.rbp, t->ctx.rsp});
    return all;
}

Waiting::Waiting(const char *what, const void *object, Teller tell, uint64_t detail) : thread_(Thread::Current()) {
    if (!thread_) return;
    thread_->tell = nullptr; // never one with the object of another
    thread_->waits_for = object, thread_->tell = tell, thread_->detail = detail;
    thread_->since = host::Now();
    thread_->waited.fetch_add(1, std::memory_order_relaxed);
    thread_->waits = what;
}

bool Thread::Build(uint64_t stack, uint64_t stack_bytes) {
    Memory &memory = Memory::Get();
    own_stack_ = !stack;
    const uint64_t block = Up(variable_bytes, 64) + 0x400;
    block_bytes_ = Up(block + (own_stack_ ? stack_bytes + kSpareStack : 0), host::kPage);
    block_ = memory.Take(block_bytes_, own_stack_ ? "stack" : "thread");
    if (!block_) return false;
    // The stack first, the thread block above it.
    if (own_stack_) stack = block_, stack_bytes = block_bytes_ - block;
    attributes.stack = stack, attributes.stack_bytes = stack_bytes;
    const uint64_t tcb = block_ + block_bytes_ - 0x400;
    uint8_t *at = guest::At(tcb);
    for (const ThreadVariables &v : variables) memcpy(at - v.offset, guest::At(v.start), v.start_bytes);
    const auto put = [&](uint64_t offset, uint64_t value) { memcpy(at + offset, &value, 8); };
    put(kSelf, tcb);
    put(kPthread, tcb);
    put(kCanary, 0x595e9fbd94fda766);
    put(kContextSlot, uint64_t(&ctx));
    put(kThreadSlot, uint64_t(this));
    ctx.fs_base = tcb;
    ctx.memory = guest::memory;
    ctx.memory_bytes = Memory::Get().layout().game_end;
    ctx.mxcsr = 0x1F80, ctx.x87_control = 0x37F;
    ctx.rsp = ctx.rbp = 0;
    ctx.rsp = (stack + stack_bytes - 64) & ~15ull; // zeros above it end a walk along the frames
    return true;
}

Thread *Thread::Adopt(const char *name, uint64_t stack_bytes) {
    auto *thread = new Thread;
    thread->name = name;
    thread->id = next_id++;
    if (!thread->Build(0, stack_bytes)) return delete thread, nullptr;
    {
        std::lock_guard hold(lock);
        threads[thread->handle()] = current = thread;
    }
    host::BecomeStoppable();
    thread->host_ = host::ThisOne();
    return thread;
}

int32_t Thread::Start(uint64_t *handle, const ThreadAttributes &attributes, uint64_t function, uint64_t argument, const char *name) {
    auto *thread = new Thread;
    thread->attributes = attributes;
    if (attributes.inherit && current) thread->attributes.priority = current->attributes.priority;
    thread->id = next_id++;
    thread->name = name && *name ? name : "Thread" + std::to_string(thread->id);
    thread->function_ = function, thread->argument_ = argument;
    if (!thread->Build(attributes.stack, attributes.stack_bytes)) {
        delete thread;
        HeatLog("threads", "no memory for a thread's stack of %llu KiB", (unsigned long long)attributes.stack_bytes >> 10);
        return kAgain;
    }
    {
        std::lock_guard hold(lock);
        threads[thread->handle()] = thread;
    }
    if (handle) *handle = thread->handle(); // before it runs: it may look at it
    HeatLogDebug("threads", "%u \"%s\" starts, priority %d, cores 0x%llx, stack %llu KiB", thread->id, thread->name.c_str(),
                 thread->attributes.priority, (unsigned long long)thread->attributes.affinity,
                 (unsigned long long)thread->attributes.stack_bytes >> 10);
    host::ThreadComes();
    if (host::StartThread(thread->name.c_str(), kHostStack, thread->attributes.priority, Run, thread)) return kOk;
    host::ThreadStaysAway();
    thread->Remove();
    return kAgain;
}

void Thread::Run(void *self) {
    auto *thread = current = static_cast<Thread *>(self);
    host::BecomeStoppable();
    thread->host_ = host::ThisOne();
    thread->ctx.rdi = thread->argument_;
    EnterGuest(&thread->ctx, thread->function_);
    thread->Exit(thread->ctx.rax);
}

void Thread::Exit(uint64_t result) {
    for (int round = 0; round < 4; round++) {
        bool any = false;
        for (uint32_t k = 0; k < kKeys; k++) {
            if (!values[k]) continue;
            const uint64_t value = std::exchange(values[k], 0);
            uint64_t destructor = 0;
            {
                std::lock_guard hold(lock);
                if (keys[k].used && keys[k].generation == value_generations[k]) destructor = keys[k].destructor;
            }
            if (destructor) guest::Call(destructor, {value}), any = true;
        }
        if (!any) break;
    }
    if (finish) guest::Call(finish);
    result_ = result;
    HeatLogDebug("threads", "%u \"%s\" ends", id, name.c_str());
    bool detached;
    {
        std::lock_guard hold(lock);
        detached = attributes.detached;
        state_ = 1;
        host::WakeAll(&state_);
    }
    current = nullptr;
    if (detached) Remove();
    host::ExitThread();
}

void Thread::Remove() {
    {
        std::lock_guard hold(lock);
        threads.erase(handle());
    }
    Memory::Get().Give(block_, block_bytes_);
    delete this;
}

int32_t Thread::Join(uint64_t handle, uint64_t *result) {
    Thread *thread = Of(handle);
    if (!thread) return kNoProcess;
    if (thread == current) return kDeadlock;
    if (thread->attributes.detached) return kInvalid;
    Waiting waiting("join", thread, [](const void *object, char *, size_t, const void **owner) { *owner = object; });
    while (!thread->state_) host::Wait(&thread->state_, 0);
    if (result) *result = thread->result_;
    thread->Remove();
    return kOk;
}

int32_t Thread::Detach(uint64_t handle) {
    Thread *thread = Of(handle);
    if (!thread) return kNoProcess;
    bool over;
    {
        std::lock_guard hold(lock);
        if (std::exchange(thread->attributes.detached, true)) return kInvalid;
        over = thread->state_;
    }
    if (over) thread->Remove();
    return kOk;
}

} // namespace kernel

// --- What the game calls ------------------------------------------------------------------------

using namespace kernel;

namespace {

using AttributesPlace = ThreadAttributes **; // the game holds a pointer that it never looks at

ThreadAttributes *Get(AttributesPlace place) { return place ? *place : nullptr; }

int32_t Create(uint64_t *handle, AttributesPlace place, uint64_t function, uint64_t argument, const char *name) {
    if (!handle || !function) return kInvalid;
    const ThreadAttributes *attributes = Get(place);
    return Thread::Start(handle, attributes ? *attributes : ThreadAttributes{}, function, argument, name);
}

int32_t SetPriority(uint64_t handle, int32_t priority) {
    Thread *thread = Thread::Of(handle);
    if (!thread) return kNoProcess;
    thread->attributes.priority = priority;
    if (thread == Thread::Current()) host::SetThreadPriority(priority);
    return kOk;
}

struct SchedulingParameter {
    int32_t priority;
};

} // namespace

PS4(int32_t, scePthreadCreate, uint64_t *handle, AttributesPlace attributes, uint64_t function, uint64_t argument, const char *name) {
    return Sce(Create(handle, attributes, function, argument, name));
}
PS4(int32_t, pthread_create, uint64_t *handle, AttributesPlace attributes, uint64_t function, uint64_t argument) {
    return Create(handle, attributes, function, argument, "");
}
// The game cancels a thread of its own that hangs, on its way out. None can be stopped from outside here.
PS4(int32_t, scePthreadCancel, uint64_t handle) { return Sce(Thread::Of(handle) ? kNotSupported : kNoProcess); }
PS4(void, scePthreadExit, uint64_t result) { Thread::Current()->Exit(result); }
PS4(int32_t, scePthreadJoin, uint64_t handle, uint64_t *result) { return Sce(Thread::Join(handle, result)); }
PS4(int32_t, pthread_join, uint64_t handle, uint64_t *result) { return Thread::Join(handle, result); }
PS4(int32_t, scePthreadDetach, uint64_t handle) { return Sce(Thread::Detach(handle)); }
PS4(uint64_t, scePthreadSelf) { return Thread::Current()->handle(); }
PS4_ALSO(pthread_self, scePthreadSelf)
PS4(int32_t, scePthreadEqual, uint64_t a, uint64_t b) { return a == b; }
PS4_ALSO(pthread_equal, scePthreadEqual)
PS4(void, scePthreadYield) { host::Yield(); }

PS4(int32_t, scePthreadRename, uint64_t handle, const char *name) {
    Thread *thread = Thread::Of(handle);
    if (!thread) return Sce(kNoProcess);
    {
        std::lock_guard hold(lock);
        thread->name = name ? name : "";
    }
    if (thread == Thread::Current()) host::NameThread(thread->name.c_str());
    return 0;
}
PS4(int32_t, scePthreadGetname, uint64_t handle, char *name) {
    const Thread *thread = Thread::Of(handle);
    if (!thread || !name) return Sce(thread ? kInvalid : kNoProcess);
    snprintf(name, 32, "%s", thread->name.c_str());
    return 0;
}
PS4(int32_t, scePthreadGetprio, uint64_t handle, int32_t *priority) {
    const Thread *thread = Thread::Of(handle);
    if (!thread || !priority) return Sce(thread ? kInvalid : kNoProcess);
    *priority = thread->attributes.priority;
    return 0;
}
PS4(int32_t, scePthreadSetprio, uint64_t handle, int32_t priority) { return Sce(SetPriority(handle, priority)); }
PS4(int32_t, pthread_getschedparam, uint64_t handle, int32_t *policy, SchedulingParameter *parameter) {
    const Thread *thread = Thread::Of(handle);
    if (!thread) return kNoProcess;
    if (policy) *policy = thread->attributes.policy;
    if (parameter) parameter->priority = thread->attributes.priority;
    return 0;
}
PS4(int32_t, scePthreadGetschedparam, uint64_t handle, int32_t *policy, SchedulingParameter *parameter) {
    return Sce(pthread_getschedparam_(handle, policy, parameter));
}
PS4(int32_t, scePthreadSetschedparam, uint64_t handle, int32_t policy, const SchedulingParameter *parameter) {
    Thread *thread = Thread::Of(handle);
    if (!thread || !parameter) return Sce(thread ? kInvalid : kNoProcess);
    thread->attributes.policy = policy;
    return Sce(SetPriority(handle, parameter->priority));
}
PS4(int32_t, scePthreadSetaffinity, uint64_t handle, uint64_t cores) { // iOS places threads itself
    Thread *thread = Thread::Of(handle);
    if (!thread) return Sce(kNoProcess);
    thread->attributes.affinity = cores;
    return 0;
}
PS4(int32_t, scePthreadGetaffinity, uint64_t handle, uint64_t *cores) {
    const Thread *thread = Thread::Of(handle);
    if (!thread || !cores) return Sce(thread ? kInvalid : kNoProcess);
    *cores = thread->attributes.affinity;
    return 0;
}
PS4(int32_t, sceKernelGetCurrentCpu) {
    const Thread *thread = Thread::Current();
    const uint64_t cores = thread->attributes.affinity & 0x7F;
    if (!cores || cores & (cores - 1)) return int32_t(thread->id % 6);
    return __builtin_ctzll(cores);
}

// --- Attributes

PS4(int32_t, scePthreadAttrInit, AttributesPlace place) {
    if (!place) return Sce(kInvalid);
    *place = new ThreadAttributes;
    return 0;
}
PS4(int32_t, scePthreadAttrDestroy, AttributesPlace place) {
    if (!Get(place)) return Sce(kInvalid);
    delete *place;
    *place = nullptr;
    return 0;
}
#define ATTRIBUTE(name, Type, action)                                                                                  \
    PS4(int32_t, name, AttributesPlace place, Type value) {                                                            \
        ThreadAttributes *a = Get(place);                                                                              \
        if (!a) return Sce(kInvalid);                                                                                  \
        action;                                                                                                        \
        return 0;                                                                                                      \
    }
ATTRIBUTE(scePthreadAttrGetaffinity, uint64_t *, *value = a->affinity)
ATTRIBUTE(scePthreadAttrSetaffinity, uint64_t, a->affinity = value)
ATTRIBUTE(scePthreadAttrGetdetachstate, int32_t *, *value = a->detached)
ATTRIBUTE(scePthreadAttrSetdetachstate, int32_t, a->detached = value & 1)
ATTRIBUTE(scePthreadAttrSetinheritsched, int32_t, a->inherit = value == 4)
ATTRIBUTE(scePthreadAttrSetschedparam, const SchedulingParameter *, a->priority = value->priority)
ATTRIBUTE(scePthreadAttrSetschedpolicy, int32_t, a->policy = value)
ATTRIBUTE(scePthreadAttrSetstacksize, uint64_t, if (value < 0x4000) return Sce(kInvalid); a->stack_bytes = value)
#undef ATTRIBUTE
PS4(int32_t, scePthreadAttrSetstack, AttributesPlace place, uint64_t stack, uint64_t bytes) {
    ThreadAttributes *a = Get(place);
    if (!a || !stack || bytes < 0x4000) return Sce(kInvalid);
    a->stack = stack, a->stack_bytes = bytes;
    return 0;
}
PS4(int32_t, scePthreadAttrGetstack, AttributesPlace place, uint64_t *stack, uint64_t *bytes) {
    const ThreadAttributes *a = Get(place);
    if (!a || !stack || !bytes) return Sce(kInvalid);
    *stack = a->stack, *bytes = a->stack_bytes;
    return 0;
}
PS4(int32_t, scePthreadAttrGet, uint64_t handle, AttributesPlace place) {
    const Thread *thread = Thread::Of(handle);
    if (!Get(place)) return Sce(kInvalid);
    if (!thread) return Sce(kNoProcess);
    **place = thread->attributes;
    return 0;
}

// --- Values of a thread

PS4(int32_t, scePthreadKeyCreate, uint32_t *key, uint64_t destructor) {
    std::lock_guard hold(lock);
    for (uint32_t k = 0; key && k < kKeys; k++) {
        if (keys[k].used) continue;
        keys[k] = {true, keys[k].generation + 1, destructor};
        *key = k;
        return 0;
    }
    return Sce(key ? kAgain : kInvalid);
}
PS4(int32_t, scePthreadKeyDelete, uint32_t key) {
    std::lock_guard hold(lock);
    if (key >= kKeys || !keys[key].used) return Sce(kInvalid);
    keys[key].used = false;
    return 0;
}
PS4(uint64_t, scePthreadGetspecific, uint32_t key) {
    const Thread *thread = Thread::Current();
    return key < kKeys && thread->value_generations[key] == keys[key].generation ? thread->values[key] : 0;
}
PS4(int32_t, scePthreadSetspecific, uint32_t key, uint64_t value) {
    if (key >= kKeys || !keys[key].used) return Sce(kInvalid);
    Thread *thread = Thread::Current();
    thread->values[key] = value, thread->value_generations[key] = keys[key].generation;
    return 0;
}

struct VariableIndex {
    uint64_t module, offset;
};
PS4(uint64_t, __tls_get_addr, const VariableIndex *index) {
    if (!index->module || index->module > variables.size()) return 0;
    return guest::Context()->fs_base - variables[index->module - 1].offset + index->offset;
}

// --- What the C library tells the system

PS4(int32_t, _sceKernelSetThreadDtors, uint64_t function) {
    finish = function;
    return 0;
}
PS4(int32_t, _sceKernelSetThreadAtexitCount, uint64_t) { return 0; }
PS4(int32_t, _sceKernelSetThreadAtexitReport, uint64_t) { return 0; }
PS4(int32_t, _sceKernelRtldThreadAtexitIncrement, uint64_t) { return 0; }
PS4(int32_t, _sceKernelRtldThreadAtexitDecrement, uint64_t) { return 0; }
PS4(int32_t *, error) { return ErrnoPlace(); }
