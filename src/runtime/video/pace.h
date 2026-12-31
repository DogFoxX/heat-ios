// When a frame's turn on the display comes: the PS4 shows a new one at every, every second or every
// third refresh of its 60 Hz. The phone's display runs at 60 or 120 Hz, or slower to save power.
#pragma once
#include <algorithm>
#include <cmath>

namespace video {

class Pace {
  public:
    // A moment when the display took a new picture, and the seconds between two of them.
    // False: that can't be.
    bool SetDisplay(double refreshed, double interval) {
        if (interval < 1.0 / 250 || interval > 1.0 / 20) return false;
        refreshed_ = refreshed;
        interval_ = interval;
        return true;
    }
    void SetRefreshes(int refreshes) { period_ = (refreshes < 1 ? 1 : refreshes > 4 ? 4 : refreshes) / 60.0; }
    double period() const { return period_; }

    // For a frame that is drawn: the first refresh that can still take it, and not before the last
    // frame had its time. A late one moves those after it by whole refreshes, so the steps stay even.
    double Next(double now) {
        const double from = std::fmax(now + kLead, last_ + period_ - interval_ / 2);
        const double at = refreshed_ + std::ceil((from - refreshed_) / interval_) * interval_;
        last_ = at;
        return at;
    }

  private:
    static constexpr double kLead = 0.002; // for the last step, onto the display's own picture
    double refreshed_ = 0, interval_ = 1.0 / 60, period_ = 1.0 / 60, last_ = 0;
};

struct Pacing { // Settings > Display
    bool buffer = false, triple = false, hold_late = false;
    bool any() const { return buffer || hold_late; }
};

// ProStreet's Frame Buffer, Triple Buffer and Hold frames when late (its frame_pacer.h, where a frame's time counts
// from before the graphics chip has drawn it; here it is finished already). Frames go into slots,
// one period of the game apart and in line with the display's refreshes:
//  - Frame Buffer: a frame waits one period before its slot, two with Triple Buffer. One that took longer
//    still makes its slot, for so much more time between the controller and the picture.
//  - Hold frames when late: a frame that misses its slot takes the next one. Without it, it is shown as soon as
//    it can be, and the slots move to it.
// The game hears that its frame is shown at the turn that Pace gives, so its own speed stays the same.
class Slots {
  public:
    struct Plan {
        double at = 0; // the refresh it is for
        enum Kind { kInTime, kHeld, kLate, kEarlier } kind = kInTime; // kEarlier: a slot less, for frames that ran ahead
    };

    void SetPacing(const Pacing &pacing) { pacing_ = pacing, last_ = 0; }
    const Pacing &pacing() const { return pacing_; }
    void SetDisplay(double refreshed, double interval) {
        refreshed_ = refreshed;
        interval_ = interval;
    }

    // A finished frame that comes at `now`; the game shows one each `period`.
    Plan Next(double now, double period) {
        const double step = std::max(period, interval_);
        const double wait = !pacing_.buffer ? 0 : pacing_.triple ? 2 * step : step;
        const double can = Refresh(now + kLead), wanted = std::max(can, Refresh(now + wait - interval_ / 4));
        double slot = last_ + step;
        if (!last_ || slot < now - 4 * step) slot = wanted; // the first one, or after a pause
        Plan plan;
        // Held frames run up to a slot ahead, else small differences at its edge would hold and drop by turns.
        const double ahead = slot - wanted - (pacing_.hold_late ? step : 0);
        if (ahead > step - interval_ / 2) {
            slot -= step * std::floor((ahead + interval_ / 2) / step);
            plan.kind = Plan::kEarlier;
        }
        if (slot < can - interval_ / 4) { // the buffer is used up: it fills again here
            plan.kind = pacing_.hold_late ? Plan::kHeld : Plan::kLate;
            slot = pacing_.hold_late ? slot + step * std::ceil((wanted - interval_ / 4 - slot) / step) : wanted;
        }
        plan.at = last_ = slot;
        return plan;
    }
    double interval() const { return interval_; }

  private:
    static constexpr double kLead = 0.003; // for the last step, onto the display's own picture
    double Refresh(double from) const { return refreshed_ + std::ceil((from - refreshed_) / interval_ - 1e-3) * interval_; }
    Pacing pacing_;
    double refreshed_ = 0, interval_ = 1.0 / 60, last_ = 0;
};

} // namespace video
