#include "events.h"

#include "../core/call.h"
#include "../core/reset.h"
#include "../host/host.h"
#include "errors.h"
#include "thread.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

namespace kernel {
namespace {

struct Event {
    uint64_t ident;
    int16_t filter;
    uint16_t flags;
    uint32_t filter_flags;
    int64_t data;
    uint64_t user_data;
};
static_assert(sizeof(Event) == 32);

struct Queue {
    struct Entry {
        Event event;
        uint32_t times = 0;
        uint64_t due = 0, every = 0; // of a timer; every: it repeats
    };
    std::map<std::pair<int16_t, uint64_t>, Entry> entries;
    std::atomic<uint32_t> changes{0};
    bool gone = false;
};

std::mutex lock;
std::map<int32_t, std::shared_ptr<Queue>> queues;
int32_t next = 1;
const core::Reset reset([] { queues.clear(), next = 1; });

std::shared_ptr<Queue> Of(int32_t queue) {
    const auto found = queues.find(queue);
    return found == queues.end() ? nullptr : found->second;
}

void Changed(Queue &queue) {
    queue.changes++;
    host::WakeAll(&queue.changes);
}

int32_t WaitFor(int32_t number, Event *out, int32_t most, int32_t *count, const uint32_t *microseconds) {
    if (!out || most < 1) return kInvalid;
    std::unique_lock hold(lock);
    const auto queue = Of(number);
    if (!queue) return kBadFile;
    const uint64_t until = microseconds ? host::Now() + uint64_t(*microseconds) * 1000 : host::kForever;
    Waiting waiting("event queue", nullptr, nullptr, uint64_t(number));
    for (;;) {
        int32_t found = 0;
        uint64_t wake = until;
        const uint64_t now = host::Now();
        for (auto e = queue->entries.begin(); e != queue->entries.end() && found < most;) {
            Queue::Entry &entry = e->second;
            if (entry.due && entry.due <= now) entry.times = 1;
            if (!entry.times) {
                if (entry.due) wake = std::min(wake, entry.due);
                ++e;
                continue;
            }
            out[found] = entry.event;
            out[found].filter_flags = entry.times;
            found++;
            entry.times = 0;
            if (entry.every) entry.due += entry.every * ((now - entry.due) / entry.every + 1);
            if (entry.due && !entry.every) e = queue->entries.erase(e);
            else ++e;
        }
        if (found || queue->gone || now >= until) {
            if (count) *count = found;
            return found ? kOk : queue->gone ? kBadFile : kTimedOut;
        }
        const uint32_t before = queue->changes;
        hold.unlock();
        host::Wait(&queue->changes, before, wake == host::kForever ? wake : wake - now);
        hold.lock();
    }
}

} // namespace

int32_t AddEvent(int32_t number, uint64_t ident, EventFilter filter, uint64_t user_data) {
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return kBadFile;
    Queue::Entry &entry = queue->entries[{filter, ident}];
    entry.event = {ident, filter, 0x20, 0, 0, user_data};
    return kOk;
}

int32_t DeleteEvent(int32_t number, uint64_t ident, EventFilter filter) {
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return kBadFile;
    return queue->entries.erase({filter, ident}) ? kOk : kNoEntry;
}

void TriggerEvent(uint64_t ident, EventFilter filter, int64_t data) {
    std::lock_guard hold(lock);
    for (const auto &[number, queue] : queues) {
        const auto entry = queue->entries.find({filter, ident});
        if (entry == queue->entries.end()) continue;
        entry->second.times++;
        entry->second.event.data = data;
        Changed(*queue);
    }
}

} // namespace kernel

using namespace kernel;

PS4(int32_t, sceKernelCreateEqueue, int32_t *queue, const char *name) {
    if (!queue || !name) return Sce(kInvalid);
    std::lock_guard hold(lock);
    queues[*queue = next++] = std::make_shared<Queue>();
    return 0;
}
PS4(int32_t, sceKernelDeleteEqueue, int32_t number) {
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return Sce(kBadFile);
    queue->gone = true;
    Changed(*queue);
    queues.erase(number);
    return 0;
}
PS4(int32_t, sceKernelWaitEqueue, int32_t queue, Event *out, int32_t most, int32_t *count, const uint32_t *microseconds) {
    return Sce(WaitFor(queue, out, most, count, microseconds));
}
PS4(int32_t, sceKernelAddTimerEvent, int32_t number, int32_t ident, uint32_t microseconds, uint64_t user_data) {
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return Sce(kBadFile);
    Queue::Entry &entry = queue->entries[{kPeriodicEvent, uint64_t(int64_t(ident))}];
    entry = {{uint64_t(int64_t(ident)), kPeriodicEvent, 0x20, 0, 0, user_data}};
    entry.every = std::max<uint64_t>(microseconds, 1) * 1000;
    entry.due = host::Now() + entry.every;
    Changed(*queue);
    return 0;
}
PS4(int32_t, sceKernelDeleteTimerEvent, int32_t queue, int32_t ident) { return Sce(DeleteEvent(queue, uint64_t(int64_t(ident)), kPeriodicEvent)); }
PS4(int32_t, sceKernelAddUserEvent, int32_t queue, int32_t ident) { return Sce(AddEvent(queue, uint64_t(int64_t(ident)), kUserEvent, 0)); }
PS4(int32_t, sceKernelDeleteUserEvent, int32_t queue, int32_t ident) { return Sce(DeleteEvent(queue, uint64_t(int64_t(ident)), kUserEvent)); }
PS4(int32_t, sceKernelTriggerUserEvent, int32_t number, int32_t ident, uint64_t user_data) {
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return Sce(kBadFile);
    const auto entry = queue->entries.find({kUserEvent, uint64_t(int64_t(ident))});
    if (entry == queue->entries.end()) return Sce(kNoEntry);
    entry->second.times++;
    entry->second.event.user_data = user_data;
    Changed(*queue);
    return 0;
}
PS4(int32_t, sceKernelGetEventFilter, const Event *event) { return event ? event->filter : 0; }
PS4(int32_t, sceKernelAddHRTimerEvent, int32_t number, int32_t ident, const int64_t *time, uint64_t user_data) {
    if (!time) return Sce(kInvalid);
    std::lock_guard hold(lock);
    const auto queue = Of(number);
    if (!queue) return Sce(kBadFile);
    Queue::Entry &entry = queue->entries[{kTimerEvent, uint64_t(int64_t(ident))}];
    entry = {{uint64_t(int64_t(ident)), kTimerEvent, 0x10, 0, 0, user_data}};
    entry.due = host::Now() + uint64_t(time[0]) * 1000000000 + uint64_t(time[1]);
    Changed(*queue);
    return 0;
}
