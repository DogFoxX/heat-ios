// Event queues: how the game waits for the display, the graphics chip and timers.
#pragma once
#include <cstdint>

namespace kernel {

enum EventFilter : int16_t { kPeriodicEvent = -7, kUserEvent = -11, kDisplayEvent = -13, kGraphicsEvent = -14, kTimerEvent = -15 };

// Error numbers. An event that is there already gets the new user data.
int32_t AddEvent(int32_t queue, uint64_t ident, EventFilter filter, uint64_t user_data);
int32_t DeleteEvent(int32_t queue, uint64_t ident, EventFilter filter);

// Something happened: in all queues that wait for it. Times it happened since the last look are
// counted; data is the last one's. Any thread.
void TriggerEvent(uint64_t ident, EventFilter filter, int64_t data);

} // namespace kernel
