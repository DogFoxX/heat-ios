#include "log.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

#ifdef _WIN32 // the tests
#include <io.h>
#define localtime_r(time, parts) localtime_s(parts, time)
constexpr int kOpen = O_WRONLY | O_CREAT | O_APPEND | O_BINARY;
#else
#include <unistd.h>
constexpr int kOpen = O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC;
#endif

namespace {

constexpr size_t kMostGathered = 64 << 10;
constexpr uint64_t kMostDebug = 256ull << 20; // from there on only Normal lines
constexpr size_t kMostLine = 4096;
constexpr uint32_t kMostOfAKind = 5; // printed lines at Normal
constexpr uint32_t kMostPrinted = 2000; // printed lines in a second at Debug

std::atomic<int> level{kHeatLogNormal};
std::timed_mutex lock; // of everything below
std::condition_variable_any wake;
std::string path, gathered;
uint64_t written;
int file = -1;
bool full, writer_runs;

void WriteAll(const char *text, size_t length) {
    while (length && file >= 0) {
        const auto done = write(file, text, unsigned(length));
        if (done <= 0) return; // no room on the phone: nothing can be said about it here
        text += done, length -= size_t(done);
    }
}

void WriteGathered() {
    WriteAll(gathered.data(), gathered.size());
    gathered.clear();
}

void Writer() {
    std::unique_lock guard(lock);
    for (;;) {
        wake.wait(guard, [] { return !gathered.empty(); });
        wake.wait_for(guard, std::chrono::seconds(1), [] { return false; });
        WriteGathered();
    }
}

size_t Stamp(char *out, size_t room) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm parts{};
    localtime_r(&seconds, &parts);
    return size_t(snprintf(out, room, "%02d:%02d:%02d.%03d ", parts.tm_hour, parts.tm_min, parts.tm_sec, int(ms)));
}

void Add(bool normal, std::string_view line) {
    char stamp[24];
    const size_t stamp_length = Stamp(stamp, sizeof stamp);
    const std::lock_guard guard(lock);
    if (file < 0) return;
    if (!normal && written > kMostDebug) {
        if (full) return;
        full = true;
        normal = true;
        line = "[log] 256 MiB: Debug lines are left out from here on";
    }
    const size_t before = gathered.size();
    gathered.append(stamp, stamp_length).append(line).push_back('\n');
    written += gathered.size() - before;
    if (normal || gathered.size() >= kMostGathered) {
        WriteGathered();
        return;
    }
    if (!writer_runs) {
        writer_runs = true;
        std::thread(Writer).detach();
    }
    if (!before) wake.notify_one();
}

void Format(bool normal, const char *tag, const char *format, va_list arguments) {
    char line[kMostLine];
    const size_t start = size_t(snprintf(line, sizeof line, "[%s] ", tag));
    const int length = vsnprintf(line + start, sizeof line - start, format, arguments);
    if (length >= 0) Add(normal, {line, std::min(start + size_t(length), sizeof line - 1)});
}

void Open(bool anew) {
    if (file >= 0) close(file);
    file = open(path.c_str(), kOpen | (anew ? O_TRUNC : 0), 0644);
    written = 0;
    full = false;
}

bool Says(std::string_view line, std::string_view word) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; };
    for (size_t i = 0; i + word.size() <= line.size(); i++) {
        size_t n = 0;
        while (n < word.size() && lower(line[i + n]) == word[n]) n++;
        if (n == word.size()) return true;
    }
    return false;
}

bool ReportsProblem(std::string_view line) {
    if (Says(line, "errors 0") || Says(line, "refused 0")) return false; // counters
    for (const char *word : {"error", "fail", "fatal", "warn", "watchdog", "cannot", "unimplemented", "unresolved", "lost"})
        if (Says(line, word)) return true;
    return false;
}

// Lines that differ only in their numbers are of one kind.
bool Enough(std::string_view line) {
    static std::unordered_map<uint64_t, uint32_t> kinds;
    uint64_t kind = 14695981039346656037u;
    bool number = false;
    for (char c : line.substr(0, 160)) {
        if (c >= '0' && c <= '9') number = true;
        if (number && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == 'x' || c == '.')) continue;
        number = false;
        kind = (kind ^ uint8_t(c)) * 1099511628211u;
    }
    return kinds.size() > 4096 || ++kinds[kind] > kMostOfAKind;
}

// The game prints its own report, of a million lines, when it finds the graphics chip slow.
bool TooFast() {
    static std::chrono::steady_clock::time_point second;
    static uint32_t lines, left_out;
    const auto now = std::chrono::steady_clock::now();
    if (now - second >= std::chrono::seconds(1)) {
        if (left_out) HeatLog("log", "%u printed lines left out: more than %u in a second", left_out, kMostPrinted);
        second = now, lines = left_out = 0;
    }
    if (++lines <= kMostPrinted) return false;
    left_out++;
    return true;
}

void Printed(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
    if (line.empty()) return;
    const int now = level.load(std::memory_order_relaxed);
    if (now == kHeatLogOff || (now == kHeatLogDebug && TooFast())) return;
    const bool problem = ReportsProblem(line);
    if (now == kHeatLogDebug || (problem && !Enough(line))) Add(problem, line);
}

} // namespace

void HeatLogOpen(const char *new_path, bool anew) {
    const std::lock_guard guard(lock);
    WriteGathered();
    if (file >= 0) close(file);
    file = -1;
    path = new_path;
    if (level == kHeatLogOff) return;
    if (anew) {
        std::string before = path;
        const size_t end = before.rfind(".txt");
        before.insert(end == std::string::npos ? before.size() : end, ".prev");
        remove(before.c_str());
        rename(path.c_str(), before.c_str()); // fails when there is none yet
    }
    Open(anew);
}

void HeatLogSetLevel(HeatLogLevel wanted) {
    const std::lock_guard guard(lock);
    level = wanted;
    if (wanted == kHeatLogOff) {
        WriteGathered();
        if (file >= 0) close(file);
        file = -1;
    } else if (file < 0 && !path.empty()) {
        Open(false);
    }
}

bool HeatLogIsDebug(void) { return level.load(std::memory_order_relaxed) == kHeatLogDebug; }

void HeatLog(const char *tag, const char *format, ...) {
    if (level.load(std::memory_order_relaxed) == kHeatLogOff) return;
    va_list arguments;
    va_start(arguments, format);
    Format(true, tag, format, arguments);
    va_end(arguments);
}

void HeatLogDebug(const char *tag, const char *format, ...) {
    if (!HeatLogIsDebug()) return;
    va_list arguments;
    va_start(arguments, format);
    Format(false, tag, format, arguments);
    va_end(arguments);
}

void HeatLogFlush(void) {
    const std::lock_guard guard(lock);
    WriteGathered();
}

void HeatLogPrinted(const char *text, size_t length) {
    static std::string rest;
    rest.append(text, length);
    size_t from = 0;
    for (size_t end; (end = rest.find('\n', from)) != std::string::npos; from = end + 1)
        Printed(std::string_view(rest).substr(from, end - from));
    rest.erase(0, from);
    if (rest.size() < kMostLine) return;
    Printed(rest);
    rest.clear();
}

void HeatLogCrashBegin(void) {
    // Kept for good. If the thread that crashed holds it itself, or the wait takes too long, the
    // gathered lines may be in any state: they are lost then, the report is not.
    if (lock.try_lock_for(std::chrono::milliseconds(200))) WriteGathered();
}

void HeatLogCrash(const char *format, ...) {
    if (level.load(std::memory_order_relaxed) == kHeatLogOff) return;
    char line[1024];
    const size_t stamp = Stamp(line, sizeof line);
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(line + stamp, sizeof line - stamp - 1, format, arguments);
    va_end(arguments);
    if (length < 0) return;
    const size_t end = std::min(stamp + size_t(length), sizeof line - 2);
    line[end] = '\n';
    WriteAll(line, end + 1);
}
