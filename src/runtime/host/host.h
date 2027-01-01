// What the runtime needs of the system below it: iOS, or Windows for the test host.
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace host {

// --- Waiting on a word --------------------------------------------------------------------------

inline constexpr uint64_t kForever = ~0ull;

// Sleeps while *word is expected; also wakes for no reason. False when the time (nanoseconds) is over.
bool Wait(const void *word, uint32_t expected, uint64_t nanoseconds = kForever);
void WakeOne(const void *word);
void WakeAll(const void *word);

// Copies memory that may be gone by now; false if it is.
bool Look(const void *from, void *to, size_t bytes);

// --- Time ---------------------------------------------------------------------------------------

uint64_t Now();      // nanoseconds, never goes back
uint64_t WallTime(); // nanoseconds since 1970
uint64_t ThreadTime(); // nanoseconds the calling thread ran
void Sleep(uint64_t nanoseconds);

// What the game's RDTSC instruction reads, and how fast that counts.
uint64_t Ticks();
uint64_t TicksPerSecond();

// How far the local time is ahead of UTC, in seconds: without and through summer time.
struct Zone {
    int32_t offset, summer;
};
Zone ZoneAt(int64_t utc);

// --- Threads ------------------------------------------------------------------------------------

// Runs function(argument) on a thread of its own, which is gone when the function returns. priority
// is the PS4's: 256 (first) to 767 (last), 700 normal.
bool StartThread(const char *name, size_t stack_bytes, int priority, void (*function)(void *), void *argument);
void NameThread(const char *name);     // the calling one
void SetThreadPriority(int priority);  // of the calling one
void Yield();
[[noreturn]] void ExitThread();         // the calling one, from any depth

// --- Pages of 16 KiB ----------------------------------------------------------------------------

inline constexpr uint64_t kPage = 0x4000;

// The space for the game's addresses, all of it without memory. Gives where guest address 0 is.
uint8_t *ReserveSpace(uint64_t bytes);

// The console's physical memory, which several addresses can show at once.
bool MakePhysical(uint64_t bytes);

// Puts memory behind addresses: zeroed pages of its own, or a part of the physical memory. What was
// there goes.
bool MapOwn(uint8_t *place, uint64_t bytes);
bool MapPhysical(uint8_t *place, uint64_t offset, uint64_t bytes);
// Takes it away again: the pages read as zeros or fault.
void Unmap(uint8_t *place, uint64_t bytes);
// The part is not used by the game any more; its pages go back to the system.
void DropPhysical(uint64_t offset, uint64_t bytes);

// Windows only, where guest addresses are the real ones: reserves them for the calls above. False if something is there already.
bool ReserveRange(uint64_t at, uint64_t bytes);

// A read-only file at an address, with pages that are copied when written (the game's image).
bool MapFile(const char *path, uint8_t *place, uint64_t *bytes);

// --- Files --------------------------------------------------------------------------------------

class File {
  public:
    enum Mode { kReadOnly, kReadWrite, kCreate }; // kCreate: read and write, made if it is not there
    static std::unique_ptr<File> Open(const std::string &path, Mode mode); // UTF-8; null: errno says why
    ~File();

    int64_t Size() const;
    // How many bytes, or -1. Any thread.
    int64_t ReadAt(int64_t offset, void *to, size_t bytes) const;
    int64_t WriteAt(int64_t offset, const void *from, size_t bytes) const;
    bool SetSize(int64_t bytes) const;
    void Sync() const;

  private:
    explicit File(intptr_t handle) : handle_(handle) {}
    intptr_t handle_;
};

// Raw deflate. True if exactly to_bytes came out.
bool Inflate(const void *from, size_t bytes, void *to, size_t to_bytes);

// --- The rest -----------------------------------------------------------------------------------

void RandomBytes(void *to, size_t bytes);

} // namespace host
