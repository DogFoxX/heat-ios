// Locks and signals of the game's threads. All of them are words that a thread sleeps on
// (host::Wait), so they behave the same on iOS and in the test host.
#include "../core/call.h"
#include "../core/log.h"
#include "../host/host.h"
#include "errors.h"
#include "thread.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <condition_variable>
#include <mutex>

using namespace kernel;

namespace {

using Word = std::atomic<uint32_t>;

uint64_t Until(uint32_t microseconds) { return host::Now() + uint64_t(microseconds) * 1000; }
uint64_t Left(uint64_t until) {
    if (until == host::kForever) return until;
    const uint64_t now = host::Now();
    return until > now ? until - now : 0;
}

// The game holds a pointer to each object. A null one was never made: static initialisation.
constexpr uint64_t kAdaptiveStatic = 1, kDestroyed = 2;

template <class T> int32_t Find(std::atomic<uint64_t> *place, T **object, const typename T::Kind &usual) {
    if (!place) return kInvalid;
    uint64_t value = place->load(std::memory_order_acquire);
    if (value <= kAdaptiveStatic) {
        auto *made = new T(usual);
        if (place->compare_exchange_strong(value, uint64_t(made))) value = uint64_t(made);
        else delete made;
    }
    if (value == kDestroyed) return kInvalid;
    *object = reinterpret_cast<T *>(value);
    return kOk;
}

template <class T> int32_t Destroy(std::atomic<uint64_t> *place) {
    if (!place) return kInvalid;
    const uint64_t value = place->exchange(kDestroyed);
    if (value == kDestroyed) return kInvalid;
    if (value > kDestroyed) delete reinterpret_cast<T *>(value);
    return kOk;
}

// --- Mutex --------------------------------------------------------------------------------------

struct Mutex {
    enum Kind : int32_t { kErrorCheck = 1, kRecursive, kNormal, kAdaptive };

    explicit Mutex(Kind kind) : kind(kind) {}

    int32_t Lock(uint64_t until = host::kForever) {
        Thread *me = Thread::Current();
        if (owner.load(std::memory_order_relaxed) == me) {
            if (kind == kRecursive) return again++, kOk;
            if (kind != kNormal) return kDeadlock;
        }
        for (int spin = 0; spin < 64; spin++) {
            uint32_t free = 0;
            if (state.load(std::memory_order_relaxed) == 0 && state.compare_exchange_weak(free, 1, std::memory_order_acquire)) return Take(me);
            if (state.load(std::memory_order_relaxed) == 2) break; // others sleep already
#if defined(__aarch64__)
            __asm__ volatile("isb");
#else
            __builtin_ia32_pause();
#endif
        }
        Waiting waiting("mutex", this, Tell);
        while (state.exchange(2, std::memory_order_acquire)) {
            const uint64_t left = Left(until);
            if (!left) return kTimedOut;
            host::Wait(&state, 2, left);
        }
        return Take(me);
    }
    int32_t Try() {
        Thread *me = Thread::Current();
        if (owner.load(std::memory_order_relaxed) == me) return kind == kRecursive ? (again++, kOk) : kBusy;
        uint32_t free = 0;
        return state.compare_exchange_strong(free, 1, std::memory_order_acquire) ? Take(me) : kBusy;
    }
    int32_t Unlock() {
        if (owner.load(std::memory_order_relaxed) != Thread::Current()) return kPerm;
        if (again) return again--, kOk;
        Release();
        return kOk;
    }
    // For a condition: gives it up however often it is held.
    uint32_t Leave() {
        const uint32_t times = std::exchange(again, 0);
        Release();
        return times;
    }
    void Return(uint32_t times) {
        Lock();
        again = times;
    }

    static void Tell(const void *object, char *, size_t, const void **owner) {
        host::Look(&static_cast<const Mutex *>(object)->owner, owner, sizeof *owner);
    }

    const Kind kind;
    std::atomic<Thread *> owner{nullptr};

  private:
    int32_t Take(Thread *me) { return owner.store(me, std::memory_order_relaxed), kOk; }
    void Release() {
        owner.store(nullptr, std::memory_order_relaxed);
        if (state.exchange(0, std::memory_order_release) == 2) host::WakeOne(&state);
    }

    Word state{0}; // 0 free, 1 held, 2 held and others may sleep
    uint32_t again = 0;
};

using MutexPlace = std::atomic<uint64_t> *;

int32_t Get(MutexPlace place, Mutex **mutex) {
    return Find(place, mutex, place && place->load() == kAdaptiveStatic ? Mutex::kAdaptive : Mutex::kErrorCheck);
}
int32_t Lock(MutexPlace place, uint64_t until = host::kForever) {
    Mutex *mutex;
    const int32_t error = Get(place, &mutex);
    return error ? error : mutex->Lock(until);
}
int32_t Unlock(MutexPlace place) {
    if (!place || place->load() <= kDestroyed) return kPerm;
    return reinterpret_cast<Mutex *>(place->load())->Unlock();
}

// --- Condition ----------------------------------------------------------------------------------

struct Condition {
    struct Kind {};
    explicit Condition(Kind) {}

    int32_t Wait(Mutex *mutex, uint64_t until) {
        if (mutex->owner != Thread::Current()) return kPerm;
        Waiting waiting("condition", this, Tell);
        waiters++;
        const uint32_t before = signals;
        const uint32_t times = mutex->Leave();
        bool in_time = true;
        while (signals == before && in_time) in_time = host::Wait(&signals, before, Left(until));
        in_time = signals != before;
        waiters--;
        mutex->Return(times);
        return in_time ? kOk : kTimedOut;
    }
    int32_t Signal(bool all) {
        if (!waiters) return kOk;
        signals++;
        all ? host::WakeAll(&signals) : host::WakeOne(&signals);
        return kOk;
    }

  private:
    static void Tell(const void *object, char *text, size_t room, const void **) {
        uint32_t now[2] = {};
        const auto *condition = static_cast<const Condition *>(object);
        host::Look(&condition->signals, &now[0], 4), host::Look(&condition->waiters, &now[1], 4);
        snprintf(text, room, "%p (%u signals, %u wait)", object, now[0], now[1]);
    }

    Word signals{0}, waiters{0};
};

using ConditionPlace = std::atomic<uint64_t> *;

int32_t Wait(ConditionPlace place, MutexPlace mutex_place, uint64_t until) {
    Condition *condition;
    Mutex *mutex;
    if (const int32_t error = Find(place, &condition, {})) return error;
    if (const int32_t error = Get(mutex_place, &mutex)) return error;
    return condition->Wait(mutex, until);
}
int32_t Signal(ConditionPlace place, bool all) {
    Condition *condition;
    const int32_t error = Find(place, &condition, {});
    return error ? error : condition->Signal(all);
}

// --- Lock for many readers or one writer --------------------------------------------------------

struct ReadWrite {
    struct Kind {};
    explicit ReadWrite(Kind) {}
    static constexpr uint32_t kWriter = 1u << 31;

    int32_t Read() {
        Thread *me = Thread::Current();
        if (writer.load(std::memory_order_relaxed) == me) return kDeadlock;
        for (uint32_t now = state;;) {
            // Writers that wait go first, but not before one who reads already.
            if (!(now & kWriter) && (!writers || me->read_locks)) {
                if (state.compare_exchange_weak(now, now + 1, std::memory_order_acquire)) break;
                continue;
            }
            Waiting waiting("rwlock, to read", this, Tell);
            if (now & kWriter) host::Wait(&state, now);
            else host::Wait(&state, now, 1000000); // writers changes without state
            now = state;
        }
        me->read_locks++;
        return kOk;
    }
    int32_t Write() {
        Thread *me = Thread::Current();
        if (writer.load(std::memory_order_relaxed) == me) return kDeadlock;
        uint32_t free = 0;
        if (!state.compare_exchange_strong(free, kWriter, std::memory_order_acquire)) {
            Waiting waiting("rwlock, to write", this, Tell);
            writers++;
            for (;;) {
                uint32_t now = 0;
                if (state.compare_exchange_strong(now, kWriter, std::memory_order_acquire)) break;
                host::Wait(&state, now);
            }
            writers--;
        }
        writer.store(me, std::memory_order_relaxed);
        return kOk;
    }
    int32_t Unlock() {
        Thread *me = Thread::Current();
        if (writer.load(std::memory_order_relaxed) == me) {
            writer.store(nullptr, std::memory_order_relaxed);
            state.store(0, std::memory_order_release);
            host::WakeAll(&state);
            return kOk;
        }
        const uint32_t now = state;
        if (!now || now & kWriter) return kPerm;
        if (me->read_locks) me->read_locks--;
        if (state.fetch_sub(1, std::memory_order_release) == 1) host::WakeAll(&state);
        return kOk;
    }

  private:
    static void Tell(const void *object, char *text, size_t room, const void **owner) {
        uint32_t now[2] = {};
        const auto *lock = static_cast<const ReadWrite *>(object);
        host::Look(&lock->state, &now[0], 4), host::Look(&lock->writers, &now[1], 4);
        host::Look(&lock->writer, owner, sizeof *owner);
        snprintf(text, room, "%p (state %#x, %u wait to write)", object, now[0], now[1]);
    }

    Word state{0}; // readers, or kWriter
    Word writers{0};
    std::atomic<Thread *> writer{nullptr};
};

using ReadWritePlace = std::atomic<uint64_t> *;

int32_t With(ReadWritePlace place, int32_t (ReadWrite::*action)()) {
    ReadWrite *lock;
    const int32_t error = Find(place, &lock, {});
    return error ? error : (lock->*action)();
}

// --- Semaphore ----------------------------------------------------------------------------------

struct Semaphore {
    static void Tell(const void *object, char *text, size_t room, const void **) {
        const auto *semaphore = static_cast<const Semaphore *>(object);
        char name[sizeof Semaphore::name] = {};
        int32_t count = 0;
        uint32_t waiting = 0;
        host::Look(semaphore->name, name, sizeof name - 1);
        host::Look(&semaphore->count, &count, 4), host::Look(&semaphore->waiting, &waiting, 4);
        snprintf(text, room, "%p \"%s\" (%d there, %u wait)", object, name, count, waiting);
    }

    char name[32] = {};
    std::mutex lock;
    int32_t count, most;
    uint32_t waiting = 0;
    Word changes{0};
    bool gone = false;
};

int32_t WaitSemaphore(Semaphore *semaphore, int32_t need, uint32_t *microseconds) {
    if (!semaphore) return kNoProcess;
    if (need < 1 || need > semaphore->most) return kInvalid;
    const uint64_t until = microseconds ? Until(*microseconds) : host::kForever;
    int32_t error = kOk;
    std::unique_lock hold(semaphore->lock);
    if (semaphore->count < need) {
        Waiting waiting("semaphore", semaphore, Semaphore::Tell, uint64_t(need));
        semaphore->waiting++;
        while (semaphore->count < need && !semaphore->gone) {
            const uint64_t left = Left(until);
            if (!left) {
                error = kTimedOut;
                break;
            }
            const uint32_t before = semaphore->changes;
            hold.unlock();
            host::Wait(&semaphore->changes, before, left);
            hold.lock();
        }
        semaphore->waiting--;
        if (semaphore->gone) error = kAccess;
    }
    if (!error) semaphore->count -= need;
    if (microseconds) *microseconds = uint32_t(Left(until) / 1000);
    return error;
}

// --- Event flag ---------------------------------------------------------------------------------

struct EventFlag {
    static void Tell(const void *object, char *text, size_t room, const void **) {
        const auto *flag = static_cast<const EventFlag *>(object);
        char name[sizeof EventFlag::name] = {};
        uint64_t bits = 0;
        uint32_t waiting = 0;
        host::Look(flag->name, name, sizeof name - 1);
        host::Look(&flag->bits, &bits, 8), host::Look(&flag->waiting, &waiting, 4);
        snprintf(text, room, "%p \"%s\" (%#llx set, %u wait)", object, name, (unsigned long long)bits, waiting);
    }

    char name[32] = {};
    std::mutex lock;
    uint64_t bits;
    uint32_t waiting = 0;
    Word changes{0};
    bool gone = false;
};
enum FlagMode : uint32_t { kAll = 1, kAny = 2, kClearAll = 0x10, kClearThese = 0x20 };

int32_t WaitFlag(EventFlag *flag, uint64_t pattern, uint32_t mode, uint64_t *seen, uint32_t *microseconds) {
    if (!flag) return kNoProcess;
    if (!pattern || !(mode & 3) || (mode & 3) == 3) return kInvalid;
    const auto met = [&] { return mode & kAll ? (flag->bits & pattern) == pattern : (flag->bits & pattern) != 0; };
    const uint64_t until = microseconds ? Until(*microseconds) : host::kForever;
    int32_t error = kOk;
    std::unique_lock hold(flag->lock);
    if (!met()) {
        Waiting waiting("event flag", flag, EventFlag::Tell, pattern);
        flag->waiting++;
        while (!met() && !flag->gone) {
            const uint64_t left = Left(until);
            if (!left) {
                error = kTimedOut;
                break;
            }
            const uint32_t before = flag->changes;
            hold.unlock();
            host::Wait(&flag->changes, before, left);
            hold.lock();
        }
        flag->waiting--;
        if (flag->gone) error = kAccess;
    }
    if (seen) *seen = flag->bits;
    if (!error) {
        if (mode & kClearAll) flag->bits = 0;
        else if (mode & kClearThese) flag->bits &= ~pattern;
    }
    if (microseconds) *microseconds = uint32_t(Left(until) / 1000);
    return error;
}

} // namespace

// --- What the game calls ------------------------------------------------------------------------

PS4(int32_t, scePthreadMutexattrInit, int64_t *kind) { return kind ? (*kind = Mutex::kErrorCheck, 0) : Sce(kInvalid); }
PS4(int32_t, scePthreadMutexattrDestroy, int64_t *kind) { return kind ? 0 : Sce(kInvalid); }
PS4(int32_t, scePthreadMutexattrSettype, int64_t *kind, int32_t value) {
    if (!kind || value < Mutex::kErrorCheck || value > Mutex::kAdaptive) return Sce(kInvalid);
    *kind = value;
    return 0;
}
PS4(int32_t, scePthreadMutexattrSetprotocol, int64_t *, int32_t) { return 0; }

PS4(int32_t, pthread_mutex_init, MutexPlace place, const int64_t *kind) {
    if (!place) return kInvalid;
    *place = uint64_t(new Mutex(kind ? Mutex::Kind(*kind) : Mutex::kErrorCheck));
    return 0;
}

PS4(int32_t, scePthreadMutexInit, MutexPlace place, const int64_t *kind, const char *) {
    if (!place) return Sce(kInvalid);
    *place = uint64_t(new Mutex(kind ? Mutex::Kind(*kind) : Mutex::kErrorCheck));
    return 0;
}
PS4(int32_t, pthread_mutex_destroy, MutexPlace place) { return Destroy<Mutex>(place); }
PS4(int32_t, scePthreadMutexDestroy, MutexPlace place) { return Sce(Destroy<Mutex>(place)); }
PS4(int32_t, pthread_mutex_lock, MutexPlace place) { return Lock(place); }
PS4(int32_t, scePthreadMutexLock, MutexPlace place) { return Sce(Lock(place)); }
PS4(int32_t, scePthreadMutexTimedlock, MutexPlace place, uint32_t microseconds) { return Sce(Lock(place, Until(microseconds))); }
PS4(int32_t, scePthreadMutexTrylock, MutexPlace place) {
    Mutex *mutex;
    const int32_t error = Get(place, &mutex);
    return Sce(error ? error : mutex->Try());
}
PS4(int32_t, pthread_mutex_unlock, MutexPlace place) { return Unlock(place); }
PS4(int32_t, scePthreadMutexUnlock, MutexPlace place) { return Sce(Unlock(place)); }

PS4(int32_t, scePthreadCondattrInit, int64_t *) { return 0; }
PS4(int32_t, scePthreadCondattrDestroy, int64_t *) { return 0; }
PS4(int32_t, scePthreadCondInit, ConditionPlace place, const int64_t *, const char *) {
    if (!place) return Sce(kInvalid);
    *place = uint64_t(new Condition({}));
    return 0;
}
PS4(int32_t, pthread_cond_init, ConditionPlace place, const int64_t *) {
    if (!place) return kInvalid;
    *place = uint64_t(new Condition({}));
    return 0;
}
PS4(int32_t, pthread_cond_destroy, ConditionPlace place) { return Destroy<Condition>(place); }
PS4(int32_t, scePthreadCondDestroy, ConditionPlace place) { return Sce(Destroy<Condition>(place)); }
PS4(int32_t, pthread_cond_signal, ConditionPlace place) { return Signal(place, false); }
PS4(int32_t, scePthreadCondSignal, ConditionPlace place) { return Sce(Signal(place, false)); }
PS4(int32_t, pthread_cond_broadcast, ConditionPlace place) { return Signal(place, true); }
PS4(int32_t, scePthreadCondBroadcast, ConditionPlace place) { return Sce(Signal(place, true)); }
PS4(int32_t, pthread_cond_wait, ConditionPlace place, MutexPlace mutex) { return Wait(place, mutex, host::kForever); }
PS4(int32_t, scePthreadCondWait, ConditionPlace place, MutexPlace mutex) { return Sce(Wait(place, mutex, host::kForever)); }
PS4(int32_t, scePthreadCondTimedwait, ConditionPlace place, MutexPlace mutex, uint32_t microseconds) {
    return Sce(Wait(place, mutex, Until(microseconds)));
}

PS4(int32_t, scePthreadRwlockInit, ReadWritePlace place, const int64_t *, const char *) {
    if (!place) return Sce(kInvalid);
    *place = uint64_t(new ReadWrite({}));
    return 0;
}
PS4(int32_t, scePthreadRwlockDestroy, ReadWritePlace place) { return Sce(Destroy<ReadWrite>(place)); }
PS4(int32_t, pthread_rwlock_rdlock, ReadWritePlace place) { return With(place, &ReadWrite::Read); }
PS4(int32_t, scePthreadRwlockRdlock, ReadWritePlace place) { return Sce(With(place, &ReadWrite::Read)); }
PS4(int32_t, pthread_rwlock_wrlock, ReadWritePlace place) { return With(place, &ReadWrite::Write); }
PS4(int32_t, scePthreadRwlockWrlock, ReadWritePlace place) { return Sce(With(place, &ReadWrite::Write)); }
PS4(int32_t, pthread_rwlock_unlock, ReadWritePlace place) { return With(place, &ReadWrite::Unlock); }
PS4(int32_t, scePthreadRwlockUnlock, ReadWritePlace place) { return Sce(With(place, &ReadWrite::Unlock)); }

// Runs once: 0 not yet, 1 done, 2 somebody is at it.
PS4(int32_t, pthread_once, Word *state, uint64_t function) {
    if (!state || !function) return kInvalid;
    for (;;) {
        uint32_t now = 0;
        if (state->compare_exchange_strong(now, 2)) {
            guest::Call(function);
            *state = 1;
            host::WakeAll(state);
            return 0;
        }
        if (now == 1) return 0;
        host::Wait(state, now);
    }
}
PS4(int32_t, scePthreadOnce, Word *state, uint64_t function) { return Sce(pthread_once_(state, function)); }

// The guard of a static variable: its first byte is 1 when the variable is made, the second while
// somebody makes it.
PS4(int32_t, cxa_guard_acquire, Word *guard) {
    for (uint32_t now = *guard;;) {
        if (now & 0xFF) return 0;
        if (now & 0xFF00) {
            host::Wait(guard, now);
            now = *guard;
        } else if (guard->compare_exchange_weak(now, now | 0x100)) {
            return 1;
        }
    }
}
PS4(void, cxa_guard_release, Word *guard) {
    *guard = 1;
    host::WakeAll(guard);
}
PS4(void, cxa_guard_abort, Word *guard) {
    *guard = 0;
    host::WakeAll(guard);
}

PS4(int32_t, sceKernelCreateSema, Semaphore **place, const char *name, uint32_t, int32_t first, int32_t most, const void *option) {
    if (!place || !name || first < 0 || most < 1 || first > most || option) return Sce(kInvalid);
    auto *semaphore = new Semaphore;
    semaphore->count = first, semaphore->most = most;
    snprintf(semaphore->name, sizeof semaphore->name, "%s", name);
    *place = semaphore;
    return 0;
}
PS4(int32_t, sceKernelDeleteSema, uint64_t handle) {
    auto *semaphore = reinterpret_cast<Semaphore *>(handle);
    if (!semaphore) return Sce(kNoProcess);
    std::lock_guard hold(semaphore->lock);
    semaphore->gone = true;
    semaphore->changes++;
    host::WakeAll(&semaphore->changes);
    return 0; // it stays: somebody may still look at it
}
PS4(int32_t, sceKernelWaitSema, uint64_t handle, int32_t need, uint32_t *microseconds) {
    return Sce(WaitSemaphore(reinterpret_cast<Semaphore *>(handle), need, microseconds));
}
PS4(int32_t, sceKernelPollSema, uint64_t handle, int32_t need) {
    auto *semaphore = reinterpret_cast<Semaphore *>(handle);
    if (!semaphore) return Sce(kNoProcess);
    std::lock_guard hold(semaphore->lock);
    if (need < 1 || need > semaphore->most) return Sce(kInvalid);
    if (semaphore->count < need) return Sce(kBusy);
    semaphore->count -= need;
    return 0;
}
PS4(int32_t, sceKernelSignalSema, uint64_t handle, int32_t count) {
    auto *semaphore = reinterpret_cast<Semaphore *>(handle);
    if (!semaphore) return Sce(kNoProcess);
    std::lock_guard hold(semaphore->lock);
    if (count < 1 || semaphore->count > semaphore->most - count) return Sce(kInvalid);
    semaphore->count += count;
    if (!semaphore->waiting) return 0;
    semaphore->changes++;
    if (count == 1 && semaphore->waiting == 1) host::WakeOne(&semaphore->changes);
    else host::WakeAll(&semaphore->changes);
    return 0;
}

PS4(int32_t, sceKernelCreateEventFlag, EventFlag **place, const char *name, uint32_t, uint64_t bits, const void *option) {
    if (!place || !name || option) return Sce(kInvalid);
    auto *flag = new EventFlag;
    flag->bits = bits;
    snprintf(flag->name, sizeof flag->name, "%s", name);
    *place = flag;
    return 0;
}
PS4(int32_t, sceKernelDeleteEventFlag, uint64_t handle) {
    auto *flag = reinterpret_cast<EventFlag *>(handle);
    if (!flag) return Sce(kNoProcess);
    std::lock_guard hold(flag->lock);
    flag->gone = true;
    flag->changes++;
    host::WakeAll(&flag->changes);
    return 0;
}
PS4(int32_t, sceKernelSetEventFlag, uint64_t handle, uint64_t bits) {
    auto *flag = reinterpret_cast<EventFlag *>(handle);
    if (!flag) return Sce(kNoProcess);
    std::lock_guard hold(flag->lock);
    flag->bits |= bits;
    if (!flag->waiting) return 0;
    flag->changes++;
    host::WakeAll(&flag->changes);
    return 0;
}
PS4(int32_t, sceKernelClearEventFlag, uint64_t handle, uint64_t keep) {
    auto *flag = reinterpret_cast<EventFlag *>(handle);
    if (!flag) return Sce(kNoProcess);
    std::lock_guard hold(flag->lock);
    flag->bits &= keep;
    return 0;
}
PS4(int32_t, sceKernelPollEventFlag, uint64_t handle, uint64_t pattern, uint32_t mode, uint64_t *seen) {
    uint32_t none = 0;
    const int32_t error = WaitFlag(reinterpret_cast<EventFlag *>(handle), pattern, mode, seen, &none);
    return Sce(error == kTimedOut ? kBusy : error);
}
PS4(int32_t, sceKernelWaitEventFlag, uint64_t handle, uint64_t pattern, uint32_t mode, uint64_t *seen, uint32_t *microseconds) {
    return Sce(WaitFlag(reinterpret_cast<EventFlag *>(handle), pattern, mode, seen, microseconds));
}
