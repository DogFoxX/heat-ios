// The PS4's dialogs all work the same way: initialize, open, ask for the status until it is
// finished, take the result, terminate.
#pragma once
#include "system.h"

#include <cstdint>

namespace console {

namespace dialog {
enum Status : int32_t { kNone, kReady, kRunning, kFinished };
inline constexpr int32_t kNoSystem = int32_t(0x80B80001), kNotReady = int32_t(0x80B80003), kReadyAlready = int32_t(0x80B80004), kNotFinished = int32_t(0x80B80005),
                         kState = int32_t(0x80B80006), kBusy = int32_t(0x80B80008), kParameter = int32_t(0x80B8000A), kNotRunning = int32_t(0x80B8000B),
                         kNull = int32_t(0x80B8000D);
} // namespace dialog

class Dialog {
  public:
    int32_t Initialize();
    int32_t Terminate();
    // Shows the question. An error if it is not ready.
    int32_t Open(const Question &question);
    // Finished at once, with this as the player's answer.
    int32_t Finish(int button);
    int32_t Close(); // by the game
    int32_t Status() const;
    // The button's number, or -1 for cancelled. False if it is not finished.
    bool Answer(int *button) const;

  private:
    int32_t status_ = 0;
    int button_ = 0;
    uint64_t number_ = 0; // of the question; late answers to earlier ones do not count
};

} // namespace console
