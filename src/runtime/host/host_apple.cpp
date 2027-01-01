#include "host.h"
#include "stop.h"

#include "../core/log.h"
#include "../core/profiler.h"

#include <algorithm>
#include <cerrno>
#include <compression.h>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <os/clock.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <unistd.h>

// iOS has it, the SDK's header says that it does not.
extern "C" kern_return_t mach_vm_remap(vm_map_t, mach_vm_address_t *, mach_vm_size_t, mach_vm_offset_t, int, vm_map_t, mach_vm_address_t,
                                       boolean_t, vm_prot_t *, vm_prot_t *, vm_inherit_t);

namespace host {

// --- Waiting on a word --------------------------------------------------------------------------

bool Wait(const void *word, uint32_t expected, uint64_t nanoseconds) {
    void *at = const_cast<void *>(word);
    if (!nanoseconds) return false;
    bool in_time = true;
    BeginWait(word, expected);
    if (nanoseconds == kForever) os_sync_wait_on_address(at, expected, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
    else
        in_time = os_sync_wait_on_address_with_timeout(at, expected, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE, OS_CLOCK_MACH_ABSOLUTE_TIME, nanoseconds) >= 0 ||
                  errno != ETIMEDOUT;
    EndWait();
    return in_time;
}

void WakeOne(const void *word) { os_sync_wake_by_address_any(const_cast<void *>(word), 4, OS_SYNC_WAKE_BY_ADDRESS_NONE); }
void WakeAll(const void *word) { os_sync_wake_by_address_all(const_cast<void *>(word), 4, OS_SYNC_WAKE_BY_ADDRESS_NONE); }

bool Look(const void *from, void *to, size_t bytes) {
    vm_size_t copied = 0;
    return vm_read_overwrite(mach_task_self(), vm_address_t(from), bytes, vm_address_t(to), &copied) == KERN_SUCCESS && copied == bytes;
}

// --- Time ---------------------------------------------------------------------------------------

uint64_t Now() { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }

uint64_t WallTime() {
    timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return uint64_t(now.tv_sec) * 1000000000 + uint64_t(now.tv_nsec);
}

uint64_t ThreadTime() { return clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); }

// As the translated code computes RDTSC (guestTscFreq in PS4Recomp's lifter).
uint64_t TicksPerSecond() { return 2130000000; }
uint64_t Ticks() {
    uint64_t count, speed;
    asm volatile("mrs %0, cntvct_el0" : "=r"(count));
    asm volatile("mrs %0, cntfrq_el0" : "=r"(speed));
    return uint64_t((unsigned __int128)count * TicksPerSecond() / speed);
}

Zone ZoneAt(int64_t utc) {
    const time_t time = utc;
    tm local{};
    localtime_r(&time, &local);
    const int32_t summer = local.tm_isdst > 0 ? 3600 : 0;
    return {int32_t(local.tm_gmtoff) - summer, summer};
}

void Sleep(uint64_t nanoseconds) {
    timespec left{time_t(nanoseconds / 1000000000), long(nanoseconds % 1000000000)};
    StopHere();
    while (nanosleep(&left, &left) && errno == EINTR) StopHere(); // Interrupt() wakes it
    StopHere();
}

// --- Threads ------------------------------------------------------------------------------------

namespace {

struct Start {
    char name[32];
    int priority;
    void (*function)(void *);
    void *argument;
};

void *Run(void *argument) {
    const Start start = *static_cast<Start *>(argument);
    delete static_cast<Start *>(argument);
    pthread_setname_np(start.name);
    SetThreadPriority(start.priority);
    if (!strcmp(start.name, "Job1")) HeatProfileThisThread("Job1", 0); // one of the game's seven for all kinds of work
    start.function(start.argument);
    return nullptr;
}

} // namespace

bool StartThread(const char *name, size_t stack_bytes, int priority, void (*function)(void *), void *argument) {
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, stack_bytes);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    pthread_attr_set_qos_class_np(&attributes, QOS_CLASS_USER_INTERACTIVE, 0);
    auto *start = new Start{{}, priority, function, argument};
    snprintf(start->name, sizeof start->name, "%s", name);
    pthread_t thread;
    const int error = pthread_create(&thread, &attributes, Run, start);
    pthread_attr_destroy(&attributes);
    if (error) delete start;
    return !error;
}

void NameThread(const char *name) { pthread_setname_np(name); }

// A thread that holds a lock must not wait behind others for a core, and our locks do not lend
// priority. So all stay in the highest class and only differ within it.
void SetThreadPriority(int priority) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, -std::clamp((priority - 256) * 15 / 511, 0, 15));
}

void Yield() { sched_yield(); }
void ExitThread() {
    ForgetThread();
    pthread_exit(nullptr);
}

void ThreadState(void *thread, Seen *seen) {
    thread_basic_info info = {};
    mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(pthread_mach_thread_np(static_cast<pthread_t>(thread)), THREAD_BASIC_INFO, thread_info_t(&info), &count) != KERN_SUCCESS) return;
    const auto nanoseconds = [](time_value_t time) { return uint64_t(time.seconds) * 1000000000 + uint64_t(time.microseconds) * 1000; };
    seen->worked = nanoseconds(info.user_time) + nanoseconds(info.system_time);
    seen->asleep = info.run_state != TH_STATE_RUNNING;
}

void *ThisThread() {
    // Lets Interrupt() work for it. The signal comes while the thread runs the game's code, which holds nothing,
    // or anywhere else, and then it does nothing but wake it up.
    static const bool ready = [] {
        struct sigaction action = {};
        action.sa_sigaction = [](int, siginfo_t *, void *context) {
            if (Stops() && InGameCode(static_cast<ucontext_t *>(context)->uc_mcontext->__ss.__pc)) ExitThread();
        };
        action.sa_flags = SA_SIGINFO | SA_RESTART;
        return !sigaction(SIGUSR2, &action, nullptr);
    }();
    return ready ? pthread_self() : nullptr;
}
void Interrupt(void *thread) {
    if (thread) pthread_kill(static_cast<pthread_t>(thread), SIGUSR2);
}

// --- Pages --------------------------------------------------------------------------------------

namespace {
uint8_t *physical;
uint64_t physical_bytes;
}

uint8_t *ReserveSpace(uint64_t bytes) {
    void *space = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    return space == MAP_FAILED ? nullptr : static_cast<uint8_t *>(space);
}

bool MakePhysical(uint64_t bytes) {
    physical = ReserveSpace(bytes);
    physical_bytes = bytes;
    return physical;
}

// New pages instead of the old ones: only that takes them off the app's bill at once.
bool MapOwn(uint8_t *place, uint64_t bytes) {
    return mmap(place, bytes, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0) != MAP_FAILED;
}

bool MapPhysical(uint8_t *place, uint64_t offset, uint64_t bytes) {
    if (offset + bytes > physical_bytes) return false;
    mach_vm_address_t target = mach_vm_address_t(place);
    vm_prot_t now = 0, most = 0;
    const kern_return_t error = mach_vm_remap(mach_task_self(), &target, bytes, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                                              mach_vm_address_t(physical + offset), FALSE, &now, &most, VM_INHERIT_SHARE);
    if (error) HeatLog("memory", "iOS does not map %llu KiB of direct memory: %s", bytes >> 10, mach_error_string(error));
    return !error;
}

void Unmap(uint8_t *place, uint64_t bytes) { MapOwn(place, bytes); }

void DropPhysical(uint64_t offset, uint64_t bytes) { MapOwn(physical + offset, bytes); }

bool MapFile(const char *path, uint8_t *place, uint64_t *bytes) {
    const int file = open(path, O_RDONLY);
    struct stat status;
    if (file < 0) return false;
    const bool ok = !fstat(file, &status) && mmap(place, size_t(status.st_size), PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE, file, 0) != MAP_FAILED;
    if (ok) *bytes = uint64_t(status.st_size);
    close(file);
    return ok;
}

// --- Files --------------------------------------------------------------------------------------

std::unique_ptr<File> File::Open(const std::string &path, Mode mode) {
    const int file = open(path.c_str(), (mode == kReadOnly ? O_RDONLY : mode == kCreate ? O_RDWR | O_CREAT : O_RDWR) | O_CLOEXEC, 0644);
    return file < 0 ? nullptr : std::unique_ptr<File>(new File(file));
}
File::~File() { close(int(handle_)); }
int64_t File::Size() const {
    struct stat status;
    return fstat(int(handle_), &status) ? -1 : status.st_size;
}
int64_t File::ReadAt(int64_t offset, void *to, size_t bytes) const {
    size_t done = 0;
    while (done < bytes) {
        const ssize_t now = pread(int(handle_), static_cast<uint8_t *>(to) + done, std::min<size_t>(bytes - done, 1 << 30), offset + int64_t(done));
        if (now < 0 && errno == EINTR) continue;
        if (now < 0) return -1;
        if (!now) break;
        done += size_t(now);
    }
    return int64_t(done);
}
int64_t File::WriteAt(int64_t offset, const void *from, size_t bytes) const {
    size_t done = 0;
    while (done < bytes) {
        const ssize_t now = pwrite(int(handle_), static_cast<const uint8_t *>(from) + done, std::min<size_t>(bytes - done, 1 << 30), offset + int64_t(done));
        if (now < 0 && errno == EINTR) continue;
        if (now <= 0) return -1;
        done += size_t(now);
    }
    return int64_t(done);
}
bool File::SetSize(int64_t bytes) const { return !ftruncate(int(handle_), bytes); }
void File::Sync() const { fsync(int(handle_)); }

bool Inflate(const void *from, size_t bytes, void *to, size_t to_bytes) {
    return compression_decode_buffer(static_cast<uint8_t *>(to), to_bytes, static_cast<const uint8_t *>(from), bytes, nullptr, COMPRESSION_ZLIB) == to_bytes;
}

void RandomBytes(void *to, size_t bytes) { arc4random_buf(to, bytes); }

} // namespace host
