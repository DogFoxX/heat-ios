// The PS4's graphics chip reads several queues at once: that of the graphics and those of the compute
// rings. They wait for each other with values in memory. We do all work in one queue, so this runs
// what the game submits in an order in which every wait is met: a queue stops at one that is not,
// and goes on once another queue has written what it waits for.
#pragma once
#include "command_reader.h"

#include <deque>
#include <functional>
#include <map>

namespace gpu {

class Submissions final : private CommandSink {
  public:
    // `sink` gets everything in that order; its OnWait() is only told of the wait.
    Submissions(GuestMemory memory, CommandSink &sink) : memory_(memory), reader_(memory, *this), sink_(sink) {}

    // Runs it, and whatever else can now go on. The queue must stay where it is until Finish().
    // False: those commands are not in the game's memory.
    bool Submit(Queue &queue, uint64_t address, uint32_t words);
    // Calls it once the queue has run everything before.
    void Then(Queue &queue, std::function<void()> work);
    // What queues write reaches the game's memory only when the graphics chip has done it, and then
    // the game may change it again. `now` numbers the work that is being encoded.
    void set_now(std::function<uint64_t()> now) { now_ = std::move(now); }
    // That number and all before it are done: from here on memory says what they wrote.
    void Settle(uint64_t done);
    // Looks again at what queues wait for. `force`: one of them goes on without. Returns 1 if it did.
    uint32_t Continue(bool force);
    // Drops what the queue still had.
    void Forget(Queue &queue);
    // What the first queue that waits does so for; false: none waits.
    bool Waiting(Wait *wait, bool *graphics) const;
    // The game itself wrote there, so what queues wrote before does not count any more.
    void MemoryChanged(uint64_t address, uint64_t bytes);
    // Runs all that is left, met or not, and forgets the queues. Returns how many waits were not met.
    uint32_t Finish();
    // Queues that wait at the moment.
    uint32_t stopped() const;

  private:
    struct Lane {
        Queue *queue = nullptr;
        struct Item {
            uint64_t address;
            uint32_t words;
            std::function<void()> then; // instead of a buffer
        };
        std::deque<Item> next; // after the buffer it is in
        Wait wait;             // the last one that was not met
    };
    struct Written {
        uint32_t value;
        uint64_t number;
    };
    Lane &LaneOf(Queue &queue);
    bool ForceOne();
    bool Advance(Lane &lane); // false: nothing it could do
    void Pump();
    void Note(uint64_t address, uint32_t value);
    void Forget(uint64_t address, uint64_t bytes);

    void OnCommands(uint64_t address, uint32_t count) override { sink_.OnCommands(address, count); }
    void OnDraw(Queue &queue, const DrawCall &draw) override { sink_.OnDraw(queue, draw); }
    void OnDispatch(Queue &queue, const DispatchCall &dispatch) override { sink_.OnDispatch(queue, dispatch); }
    void OnBarrier(Queue &queue) override { sink_.OnBarrier(queue); }
    void OnSignal(Queue &queue, const Signal &signal) override;
    void OnWrite(Queue &queue, uint64_t address, const uint32_t *values, uint32_t count) override;
    void OnCopy(Queue &queue, const Copy &copy) override;
    void OnQuery(Queue &queue, uint64_t address) override { sink_.OnQuery(queue, address); }
    bool OnWait(Queue &queue, const Wait &wait) override;
    void OnUnknown(Queue &queue, uint32_t operation) override { sink_.OnUnknown(queue, operation); }

    GuestMemory memory_;
    CommandReader reader_;
    CommandSink &sink_;
    std::map<uint32_t, Lane> lanes_;       // 0: graphics, then the rings
    std::map<uint64_t, Written> written_;  // what queues wrote: the chip has not done it yet when we ask
    std::deque<std::pair<uint64_t, uint64_t>> unsettled_; // number and address, in this order
    std::function<uint64_t()> now_;
    bool force_ = false;
    uint32_t forced_ = 0;
};

} // namespace gpu
