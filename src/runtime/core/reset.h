// Back to how a module was when the app started, for the next start of the game. Each module that keeps
// something says how, next to what it keeps:
//
//   const core::Reset reset([] { queues.clear(), next = 1; });
//
// It runs when the game's threads and the renderer are gone and the game's memory is still there. The order
// is not fixed.
#pragma once

namespace core {

class Reset {
  public:
    explicit Reset(void (*work)()) : work_(work), next_(first) { first = this; }
    static void All() {
        for (const Reset *each = first; each; each = each->next_) each->work_();
    }

  private:
    void (*const work_)();
    const Reset *const next_;
    static inline constinit const Reset *first = nullptr;
};

} // namespace core
