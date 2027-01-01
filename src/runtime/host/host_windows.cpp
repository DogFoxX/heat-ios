// For the test host only.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <bcrypt.h>
#include <memoryapi.h>
#undef Yield

#include "host.h"
#include "stop.h"

#include "../core/log.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <intrin.h>
#include <map>
#include <mutex>

namespace host {

// --- Waiting on a word --------------------------------------------------------------------------

bool Wait(const void *word, uint32_t expected, uint64_t nanoseconds) {
    const DWORD milliseconds = nanoseconds == kForever ? INFINITE : DWORD(std::min<uint64_t>((nanoseconds + 999999) / 1000000, INFINITE - 1));
    BeginWait(word, expected);
    const bool in_time = WaitOnAddress(const_cast<void *>(word), &expected, 4, milliseconds) || GetLastError() != ERROR_TIMEOUT;
    EndWait();
    return in_time;
}

void WakeOne(const void *word) { WakeByAddressSingle(const_cast<void *>(word)); }
void WakeAll(const void *word) { WakeByAddressAll(const_cast<void *>(word)); }

bool Look(const void *from, void *to, size_t bytes) {
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), from, to, bytes, &copied) && copied == bytes;
}

// --- Time ---------------------------------------------------------------------------------------

uint64_t Now() {
    static const uint64_t frequency = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return uint64_t(f.QuadPart);
    }();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return uint64_t(now.QuadPart) / frequency * 1000000000 + uint64_t(now.QuadPart) % frequency * 1000000000 / frequency;
}

uint64_t WallTime() {
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    return ((uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime) - 116444736000000000ull) * 100;
}

uint64_t ThreadTime() {
    FILETIME made, gone, kernel, user;
    GetThreadTimes(GetCurrentThread(), &made, &gone, &kernel, &user);
    const auto units = [](const FILETIME &t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    return (units(kernel) + units(user)) * 100;
}

uint64_t Ticks() { return __rdtsc(); }
uint64_t TicksPerSecond() {
    static const uint64_t speed = [] { // measured: Windows does not say
        const uint64_t start = Now(), ticks = Ticks();
        ::Sleep(50);
        const uint64_t end = Now(), more = Ticks();
        return uint64_t(double(more - ticks) * 1e9 / double(end - start));
    }();
    return speed;
}

Zone ZoneAt(int64_t utc) {
    tm local{};
    if (_localtime64_s(&local, &utc)) return {};
    long west = 0, summer = 0;
    _get_timezone(&west);
    _get_dstbias(&summer);
    return {int32_t(-west), local.tm_isdst > 0 ? int32_t(-summer) : 0};
}

void Sleep(uint64_t nanoseconds) {
    thread_local const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -int64_t(std::max<uint64_t>(nanoseconds / 100, 1));
    StopHere();
    if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
    StopHere();
}

// --- Threads ------------------------------------------------------------------------------------

namespace {

struct Start {
    std::string name;
    int priority;
    void (*function)(void *);
    void *argument;
};

DWORD WINAPI Run(void *argument) {
    const Start start = *static_cast<Start *>(argument);
    delete static_cast<Start *>(argument);
    NameThread(start.name.c_str());
    SetThreadPriority(start.priority);
    start.function(start.argument);
    return 0;
}

} // namespace

bool StartThread(const char *name, size_t stack_bytes, int priority, void (*function)(void *), void *argument) {
    auto *start = new Start{name, priority, function, argument};
    const HANDLE thread = CreateThread(nullptr, stack_bytes, Run, start, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread) CloseHandle(thread);
    else delete start;
    return thread;
}

void NameThread(const char *name) {
    wchar_t wide[64] = {};
    MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 63);
    SetThreadDescription(GetCurrentThread(), wide);
}

void SetThreadPriority(int) {}
void Yield() { SwitchToThread(); }
void ExitThread() {
    ForgetThread();
    ::ExitThread(0);
}

void *ThisThread() { return OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_QUERY_LIMITED_INFORMATION, FALSE, GetCurrentThreadId()); }
void ThreadState(void *thread, Seen *seen) {
    FILETIME made, gone, kernel, user;
    if (!GetThreadTimes(thread, &made, &gone, &kernel, &user)) return;
    const auto units = [](const FILETIME &t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    seen->worked = (units(kernel) + units(user)) * 100;
}
void Interrupt(void *thread) {
    if (SuspendThread(thread) == DWORD(-1)) return;
    CONTEXT context = {};
    context.ContextFlags = CONTEXT_CONTROL;
    if (GetThreadContext(thread, &context) && InGameCode(context.Rip)) {
        context.Rip = DWORD64(LeaveGameCode());
        SetThreadContext(thread, &context);
    }
    ResumeThread(thread);
}

// --- Pages --------------------------------------------------------------------------------------
// All of the game's addresses are placeholders, or replaced by views of at most 64 KiB of the
// physical memory or by memory of their own. Small views, so that taking away a part of a mapping
// rarely touches the rest.

namespace {

constexpr uint64_t kPiece = 0x10000;
std::mutex pages;
HANDLE physical;
uint64_t physical_bytes;
struct View {
    uint64_t bytes, offset;
    bool own;
};
std::map<uint64_t, View> views;

void Fail(const char *what, uint64_t at, uint64_t bytes) {
    HeatLog("memory", "Windows: %s fails at 0x%llx, %llu bytes: %lu", what, (unsigned long long)at, (unsigned long long)bytes, GetLastError());
}

// Cuts the placeholder so that one covers exactly the range.
bool Cut(uint64_t at, uint64_t bytes) {
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(reinterpret_cast<void *>(at), &info, sizeof info)) return false;
    const auto start = uint64_t(info.AllocationBase);
    // A placeholder's region runs to its end.
    if (start == at && uint64_t(info.BaseAddress) + info.RegionSize == at + bytes) return true;
    return VirtualFree(reinterpret_cast<void *>(at), bytes, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
}

// The placeholders in the range become one, together with what they have outside of it: only whole
// ones can be joined.
void Join(uint64_t at, uint64_t bytes) {
    MEMORY_BASIC_INFORMATION first, last;
    if (!VirtualQuery(reinterpret_cast<void *>(at), &first, sizeof first) || !VirtualQuery(reinterpret_cast<void *>(at + bytes - 1), &last, sizeof last)) return;
    if (first.AllocationBase == last.AllocationBase) return;
    const auto start = uint64_t(first.AllocationBase), end = uint64_t(last.BaseAddress) + last.RegionSize;
    if (!VirtualFree(reinterpret_cast<void *>(start), end - start, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) Fail("joining", start, end - start);
}

bool Show(uint64_t at, uint64_t offset, uint64_t bytes) {
    if (!Cut(at, bytes)) return Fail("cutting", at, bytes), false;
    if (!MapViewOfFile3(physical, GetCurrentProcess(), reinterpret_cast<void *>(at), offset, bytes, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0))
        return Fail("mapping", at, bytes), false;
    views[at] = {bytes, offset, false};
    return true;
}

void Hide(uint64_t at, uint64_t bytes) {
    const uint64_t end = at + bytes;
    auto view = views.upper_bound(at);
    if (view != views.begin() && std::prev(view)->first + std::prev(view)->second.bytes > at) --view;
    while (view != views.end() && view->first < end) {
        const uint64_t start = view->first;
        const View old = view->second;
        const uint64_t last = start + old.bytes, from = std::max(start, at), to = std::min(last, end);
        view = views.erase(view);
        if (old.own) {
            if (!VirtualFree(reinterpret_cast<void *>(from), to - from, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) Fail("freeing", from, to - from);
            if (from > start) views[start] = {from - start, 0, true};
            if (last > to) view = views.insert({to, {last - to, 0, true}}).first;
            continue;
        }
        if (!UnmapViewOfFile2(GetCurrentProcess(), reinterpret_cast<void *>(start), MEM_PRESERVE_PLACEHOLDER)) Fail("unmapping", start, old.bytes);
        if (from > start) Show(start, old.offset, from - start);
        if (last > to) Show(to, old.offset + to - start, last - to);
        view = views.lower_bound(to);
    }
}

} // namespace

uint8_t *ReserveSpace(uint64_t) { return nullptr; } // the test host reserves its ranges itself: ReserveRange

bool ReserveRange(uint64_t at, uint64_t bytes) {
    return VirtualAlloc2(nullptr, reinterpret_cast<void *>(at), bytes, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0);
}

bool MakePhysical(uint64_t bytes) {
    physical = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
    physical_bytes = bytes;
    return physical;
}

bool MapOwn(uint8_t *place, uint64_t bytes) {
    std::lock_guard hold(pages);
    const auto at = uint64_t(place);
    Hide(at, bytes);
    Join(at, bytes);
    if (!Cut(at, bytes)) return Fail("cutting", at, bytes), false;
    if (!VirtualAlloc2(nullptr, place, bytes, MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER, PAGE_EXECUTE_READWRITE, nullptr, 0))
        return Fail("allocating", at, bytes), false;
    views[at] = {bytes, 0, true};
    return true;
}

bool MapPhysical(uint8_t *place, uint64_t offset, uint64_t bytes) {
    std::lock_guard hold(pages);
    const auto start = uint64_t(place);
    Hide(start, bytes);
    Join(start, bytes);
    for (uint64_t at = start; at < start + bytes;) {
        const uint64_t next = std::min((at + kPiece) & ~(kPiece - 1), start + bytes);
        if (!Show(at, offset + at - start, next - at)) return false;
        at = next;
    }
    return true;
}

void Unmap(uint8_t *place, uint64_t bytes) {
    std::lock_guard hold(pages);
    Hide(uint64_t(place), bytes);
    Join(uint64_t(place), bytes);
}

void DropPhysical(uint64_t offset, uint64_t bytes) {
    std::lock_guard hold(pages);
    if (offset || bytes != physical_bytes) return;
    CloseHandle(physical); // all of it: a new one, with zeros
    physical = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, DWORD(bytes >> 32), DWORD(bytes), nullptr);
}

bool MapFile(const char *path, uint8_t *place, uint64_t *bytes) {
    FILE *file = fopen(path, "rb");
    if (!file) return false;
    _fseeki64(file, 0, SEEK_END);
    *bytes = uint64_t(_ftelli64(file));
    _fseeki64(file, 0, SEEK_SET);
    const bool ok = MapOwn(place, (*bytes + kPage - 1) & ~(kPage - 1)) && fread(place, 1, *bytes, file) == *bytes;
    fclose(file);
    return ok;
}

// --- Files --------------------------------------------------------------------------------------

std::unique_ptr<File> File::Open(const std::string &path, Mode mode) {
    wchar_t wide[1024];
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide, 1024);
    const HANDLE file = CreateFileW(wide, mode == kReadOnly ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, mode == kCreate ? OPEN_ALWAYS : OPEN_EXISTING, 0, nullptr);
    if (file != INVALID_HANDLE_VALUE) return std::unique_ptr<File>(new File(intptr_t(file)));
    const DWORD error = GetLastError();
    errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
    return nullptr;
}
File::~File() { CloseHandle(HANDLE(handle_)); }
int64_t File::Size() const {
    LARGE_INTEGER size;
    return GetFileSizeEx(HANDLE(handle_), &size) ? size.QuadPart : -1;
}
static OVERLAPPED At(int64_t offset) {
    OVERLAPPED at{};
    at.Offset = DWORD(offset), at.OffsetHigh = DWORD(uint64_t(offset) >> 32);
    return at;
}
int64_t File::ReadAt(int64_t offset, void *to, size_t bytes) const {
    size_t done = 0;
    while (done < bytes) {
        OVERLAPPED at = At(offset + int64_t(done));
        DWORD now = 0;
        if (!ReadFile(HANDLE(handle_), static_cast<uint8_t *>(to) + done, DWORD(std::min<size_t>(bytes - done, 1 << 30)), &now, &at) &&
            GetLastError() != ERROR_HANDLE_EOF)
            return -1;
        if (!now) break;
        done += now;
    }
    return int64_t(done);
}
int64_t File::WriteAt(int64_t offset, const void *from, size_t bytes) const {
    size_t done = 0;
    while (done < bytes) {
        OVERLAPPED at = At(offset + int64_t(done));
        DWORD now = 0;
        if (!WriteFile(HANDLE(handle_), static_cast<const uint8_t *>(from) + done, DWORD(std::min<size_t>(bytes - done, 1 << 30)), &now, &at) || !now)
            return -1;
        done += now;
    }
    return int64_t(done);
}
bool File::SetSize(int64_t bytes) const {
    FILE_END_OF_FILE_INFO end;
    end.EndOfFile.QuadPart = bytes;
    return SetFileInformationByHandle(HANDLE(handle_), FileEndOfFileInfo, &end, sizeof end);
}
void File::Sync() const { FlushFileBuffers(HANDLE(handle_)); }

void RandomBytes(void *to, size_t bytes) { BCryptGenRandom(nullptr, static_cast<PUCHAR>(to), ULONG(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG); }

} // namespace host
