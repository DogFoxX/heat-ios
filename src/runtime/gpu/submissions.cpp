#include "submissions.h"

#include <algorithm>
#include <cstring>

namespace gpu {

constexpr uint32_t kMostNoted = 256; // bytes; what is larger is no value to wait for

Submissions::Lane &Submissions::LaneOf(Queue &queue) {
    Lane &lane = lanes_[queue.graphics ? 0 : queue.slot + 1];
    lane.queue = &queue;
    return lane;
}

bool Submissions::Submit(Queue &queue, uint64_t address, uint32_t words) {
    if (!memory_.At(address, uint64_t(words) * 4)) return false;
    LaneOf(queue).next.push_back({address, words, nullptr});
    Pump();
    return true;
}

void Submissions::Then(Queue &queue, std::function<void()> work) {
    LaneOf(queue).next.push_back({0, 0, std::move(work)});
    Pump();
}

bool Submissions::Advance(Lane &lane) {
    bool moved = false;
    while (true) {
        Queue &queue = *lane.queue;
        if (queue.buffers.empty()) {
            if (lane.next.empty()) return moved;
            const Lane::Item item = std::move(lane.next.front());
            lane.next.pop_front();
            moved = true;
            if (item.then) {
                item.then();
                continue;
            }
            if (!reader_.Start(queue, item.address, item.words)) continue;
        }
        const size_t depth = queue.buffers.size();
        const uint32_t position = queue.buffers.back().position;
        if (!reader_.Run(queue)) return moved || queue.buffers.size() != depth || queue.buffers.back().position != position;
        moved = true;
    }
}

void Submissions::Pump() {
    for (bool moved = true; moved;) {
        moved = false;
        for (auto &[number, lane] : lanes_) moved |= Advance(lane);
    }
}

// One wait at a time, since it may be all that the others need.
bool Submissions::ForceOne() {
    for (auto &[number, lane] : lanes_) {
        if (lane.queue->buffers.empty()) continue;
        force_ = true;
        Advance(lane);
        force_ = false;
        return true;
    }
    return false;
}

uint32_t Submissions::Continue(bool force) {
    const uint32_t before = forced_;
    Pump();
    if (force && ForceOne()) Pump();
    return forced_ - before;
}

uint32_t Submissions::Finish() {
    forced_ = 0;
    while (ForceOne()) Pump();
    lanes_.clear();
    written_.clear();
    unsettled_.clear();
    return forced_;
}

void Submissions::Forget(Queue &queue) {
    lanes_.erase(queue.graphics ? 0 : queue.slot + 1);
    queue.buffers.clear();
}

bool Submissions::Waiting(Wait *wait, bool *graphics) const {
    for (const auto &[number, lane] : lanes_)
        if (!lane.queue->buffers.empty()) {
            *wait = lane.wait;
            *graphics = lane.queue->graphics;
            return true;
        }
    return false;
}

uint32_t Submissions::stopped() const {
    return uint32_t(std::count_if(lanes_.begin(), lanes_.end(), [](const auto &lane) { return !lane.second.queue->buffers.empty(); }));
}

void Submissions::Note(uint64_t address, uint32_t value) {
    const uint64_t number = now_ ? now_() : 0;
    written_[address & ~3ull] = {value, number};
    if (now_) unsettled_.emplace_back(number, address & ~3ull);
}

void Submissions::Settle(uint64_t done) {
    for (; !unsettled_.empty() && unsettled_.front().first <= done; unsettled_.pop_front()) {
        const auto at = written_.find(unsettled_.front().second);
        if (at != written_.end() && at->second.number <= done) written_.erase(at);
    }
}

void Submissions::Forget(uint64_t address, uint64_t bytes) {
    written_.erase(written_.lower_bound(address & ~3ull), written_.lower_bound(address + bytes));
}

void Submissions::MemoryChanged(uint64_t address, uint64_t bytes) { Forget(address, bytes); }

void Submissions::OnSignal(Queue &queue, const Signal &signal) {
    if (signal.address && (signal.kind == Signal::k32Bits || signal.kind == Signal::k64Bits)) {
        Note(signal.address, uint32_t(signal.value));
        if (signal.kind == Signal::k64Bits) Note(signal.address + 4, uint32_t(signal.value >> 32));
    } else if (signal.address && signal.kind != Signal::kNothing) {
        Forget(signal.address, 8);
    }
    sink_.OnSignal(queue, signal);
}

void Submissions::OnWrite(Queue &queue, uint64_t address, const uint32_t *values, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) Note(address + uint64_t(i) * 4, values[i]);
    sink_.OnWrite(queue, address, values, count);
}

void Submissions::OnCopy(Queue &queue, const Copy &copy) {
    if (copy.to == Copy::kMemory) {
        if (copy.bytes > kMostNoted || copy.from == Copy::kSharedData) {
            Forget(copy.target, copy.bytes);
        } else {
            for (uint32_t i = 0; i < copy.bytes; i += 4) {
                uint32_t value = uint32_t(copy.source);
                if (copy.from == Copy::kMemory) {
                    const auto known = written_.find(copy.source + i);
                    const void *memory = memory_.At(copy.source + i, 4);
                    if (known != written_.end()) value = known->second.value;
                    else if (memory) memcpy(&value, memory, 4);
                }
                Note(copy.target + i, value);
            }
        }
    }
    sink_.OnCopy(queue, copy);
}

bool Submissions::OnWait(Queue &queue, const Wait &wait) {
    uint32_t value = 0;
    const auto known = written_.find(wait.address);
    if (known != written_.end()) {
        value = known->second.value;
    } else {
        const void *memory = memory_.At(wait.address, 4);
        if (memory) memcpy(&value, memory, 4);
    }
    if (!wait.Met(value)) {
        if (!force_) {
            lanes_[queue.graphics ? 0 : queue.slot + 1].wait = wait;
            return false;
        }
        force_ = false;
        forced_++;
    }
    sink_.OnWait(queue, wait);
    return true;
}

} // namespace gpu
