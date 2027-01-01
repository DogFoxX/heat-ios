#include "report.h"

#include "../core/call.h"
#include "../core/log.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "../host/stop.h"
#include "files.h"
#include "memory.h"
#include "modules.h"
#include "thread.h"

#include <iterator>
#include <map>
#include <mutex>
#include <vector>

namespace kernel {
namespace {

constexpr int kMostCallers = 24, kMostOther = 16;
constexpr size_t kPart = 64; // words of a stack read at once: it may end soon
constexpr uint64_t kSecond = 1000000000, kQuiet = 20 * kSecond, kLater = 300 * kSecond;

struct Before {
    uint32_t waited;
    uint64_t worked;
};
std::mutex lock; // one report at a time
std::map<uint32_t, Before> before; // of each thread at the last report
uint64_t next_quiet = kQuiet; // as long without a file until the next report
const core::Reset reset([] { before.clear(), next_quiet = kQuiet; });

template <class T> bool Look(uint64_t address, T *to, size_t count = 1) {
    const uint64_t end = Memory::Get().layout().game_end;
    return address >= 0x10000 && address < end && host::Look(guest::At(address), to, sizeof(T) * count);
}

// Along the frames, then whatever else on the stack points into the game's code: functions without a frame.
void Callers(const ThreadReport &thread) {
    std::string text;
    uint64_t at = thread.rbp, frame[2];
    for (int i = 0; i < kMostCallers && !(at & 7) && Look(at, frame, 2) && frame[1]; i++) {
        text += (text.empty() ? "" : " < ") + Place(frame[1]);
        if (frame[0] <= at) break;
        at = frame[0];
    }
    HeatLog("report", "  by %s", text.empty() ? "?" : text.c_str());
    text.clear();
    uint64_t words[kPart];
    int found = 0;
    for (size_t part = 0; part < 6 && found < kMostOther && Look(thread.rsp + part * sizeof words, words, kPart); part++)
        for (const uint64_t word : words)
            if (word && found < kMostOther && Modules::Get().Holding(word) >= 0) text += " " + Place(word), found++;
    if (found) HeatLog("report", "  stack:%s", text.c_str());
}

} // namespace

std::string Place(uint64_t address) {
    char text[96];
    const int32_t number = address ? Modules::Get().Holding(address) : -1;
    if (number >= 0) {
        const GameModule &module = game.modules[size_t(number)];
        snprintf(text, sizeof text, "%s+%#llx", module.name, (unsigned long long)(address - Modules::Get().At(module.segments[0].place)));
    } else {
        snprintf(text, sizeof text, "%#llx", (unsigned long long)address);
    }
    return text;
}

void Report(const char *why) {
    const std::lock_guard hold(lock);
    const uint64_t now = host::Now();
    const std::vector<ThreadReport> threads = Thread::Reports();
    HeatLog("report", "%s: %zu threads of the game", why, threads.size());
    for (const ThreadReport &thread : threads) {
        host::Seen seen;
        const bool there = host::See(thread.host, &seen);
        std::string text;
        char part[160];
        if (thread.over) {
            text = "has ended";
        } else if (!thread.waits) {
            text = seen.asleep ? "stands still outside of a wait, last call" : "runs, last call";
        } else {
            text = thread.waits;
            const void *owner = nullptr;
            part[0] = 0;
            if (thread.object && thread.tell) thread.tell(thread.object, part, sizeof part, &owner);
            if (part[0]) text += std::string(" ") + part;
            if (thread.detail) snprintf(part, sizeof part, ", for %#llx", (unsigned long long)thread.detail), text += part;
            for (const ThreadReport &other : threads)
                if (owner && other.thread == owner) text += " of " + std::to_string(other.id) + " \"" + other.name + "\"";
            snprintf(part, sizeof part, ", %.3f s so far", double(now - std::min(now, thread.since)) / 1e9);
            text += part;
            // Seen by the thread, it would not sleep any more: its wake-up is on the way, went to another thread,
            // or got lost.
            uint32_t value = 0;
            if (there && seen.word && host::Look(seen.word, &value, 4) && value != seen.expected) {
                snprintf(part, sizeof part, ", SLEEPS ON %#x WHICH IS %#x NOW", seen.expected, value);
                text += part;
            }
        }
        const auto last = before.find(thread.id);
        const bool known = last != before.end();
        snprintf(part, sizeof part, "; %u waits and %.3f s of work%s", thread.waited - (known ? last->second.waited : 0),
                 double(seen.worked - (known ? std::min(seen.worked, last->second.worked) : 0)) / 1e9, known ? " since the last report" : "");
        HeatLog("report", "%u \"%s\" %s%s", thread.id, thread.name.c_str(), text.c_str(), part);
        before[thread.id] = {thread.waited, seen.worked};
        if (!thread.over) Callers(thread);
    }
    TellReads([](const std::string &line) { HeatLog("report", "%s", line.c_str()); });
    HeatLog("report", "memory: %llu MiB direct and %llu MiB flexible free, %u requests refused", (unsigned long long)Memory::Get().AvailableDirect() >> 20,
            (unsigned long long)Memory::Get().AvailableFlexible() >> 20, Memory::Get().refused());
}

void ReportIfQuiet() {
    const uint64_t last = LastRead();
    if (!last) return;
    const uint64_t now = host::Now(), quiet = now > last ? now - last : 0;
    if (quiet < kQuiet) {
        next_quiet = kQuiet;
        return;
    }
    if (quiet < next_quiet) return;
    next_quiet = quiet + (next_quiet == kQuiet ? kQuiet : kLater);
    char why[64];
    snprintf(why, sizeof why, "no file read for %.0f s", double(quiet) / 1e9);
    Report(why);
}

} // namespace kernel
