// How long a queue waits for a value in memory before it goes on without.
#pragma once
#include <algorithm>
#include <cstdint>

namespace gpu {

// Only time in which the value could have come counts. While the graphics chip is stuck in a command buffer the
// game gets no answer, so it can't send what would write the value. A chip that hangs can take 35 s to go on. A
// queue that went on before that ran a later frame's work ahead of the graphics, over memory still in use.
class WaitLimit {
  public:
    static constexpr double kStuck = 0.1;    // seconds without a command buffer that is done
    static constexpr double kMostOnce = 0.01; // between two looks: compiling programs can take longer than any limit

    void Start() { waited_ = 0; }
    // `done` numbers the finished command buffers, `idle`: none is left. Returns whether the limit is reached.
    bool Look(double now, uint64_t done, bool idle, double limit) {
        if (done != done_ || idle) done_ = done, moved_at_ = now;
        if (now - moved_at_ <= kStuck) waited_ += std::clamp(now - looked_at_, 0., kMostOnce);
        looked_at_ = now;
        return waited_ >= limit;
    }
    double waited() const { return waited_; }

  private:
    double waited_ = 0, looked_at_ = 0, moved_at_ = 0;
    uint64_t done_ = 0;
};

} // namespace gpu
