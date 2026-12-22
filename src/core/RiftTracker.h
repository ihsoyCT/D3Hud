// Follows a rift by the game's progress bar: which rift it is, how long it has been going on, and when the bar will be full
// at the present pace. The bar is off the screen while the next floor loads, in town, and now and then for a single
// snapshot, so "no bar" alone ends nothing. Pure logic, unit-tested.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <utility>

namespace d3hud {

class RiftTracker {
public:
    // Once per frame, `now` in seconds. `bar` is UiLayout::riftOpen (0 no bar, 1 rift, 2 greater rift), `place` is
    // WorldSnapshot::worldSnoId (every floor has its own; 0 = not known right now).
    void Update(double now, int bar, float progress, uint32_t place) {
        if (bar == 0) {
            oddSince_ = -1.0;
            // The same floor without its bar: the guardian is dead, or something hides it. Another place: the next floor,
            // whose bar is about to come, or the player has left.
            if (place == place_) leftAt_ = -1.0;
            else if (place != 0 && leftAt_ < 0.0) leftAt_ = now;
            if (leftAt_ >= 0.0 && now - leftAt_ > kLoadingSeconds) inside_ = false;
            return;
        }
        const bool same = number_ > 0 && bar == kind_ && progress >= progress_ - kJitter;
        if (!same || progress > progress_ + kLeap) {
            // Another rift, or a bar that shows nonsense for a moment because it has only just been put on the screen. What
            // does not fit the rift so far is believed when it stays.
            if (oddSince_ < 0.0) oddSince_ = now;
            if (now - oddSince_ < kSettleSeconds) return;
            if (!same) {
                ++number_;
                kind_ = bar;
                progress_ = progress;
                start_ = seen_ = oddSince_;
                seconds_ = 0.0;
                samples_.clear();
            }
        }
        oddSince_ = -1.0;
        if (now - seen_ <= kLoadingSeconds) seconds_ += now - seen_;  // longer without the bar: the time was spent elsewhere
        seen_ = now;
        progress_ = std::max(progress_, progress);
        inside_ = true;
        leftAt_ = -1.0;
        if (place != 0) place_ = place;
        if (samples_.empty() || seconds_ - samples_.back().first >= 1.0) samples_.push_back({seconds_, progress_});
        while (samples_.size() > 1 && seconds_ - samples_.front().first > kPaceSeconds) samples_.pop_front();
    }

    // The rift the player is in, 0 = none. Every new rift has the next number; coming back to one gives its number again.
    [[nodiscard]] int Current() const { return inside_ ? number_ : 0; }
    // About the last rift:
    [[nodiscard]] bool Greater() const { return kind_ == 2; }
    [[nodiscard]] float Progress() const { return progress_; }
    [[nodiscard]] double Seconds() const { return seconds_; }  // time in it with its bar: loading counts, the town does not
    [[nodiscard]] double Start() const { return start_; }      // when its bar came up: the limit of a greater rift runs from here
    [[nodiscard]] bool Full() const { return number_ > 0 && progress_ >= 0.995f; }  // the guardian is there, or dead already
    // Seconds until the bar is full at the pace of the last minutes; negative = not known (yet), or full.
    [[nodiscard]] double Eta() const {
        if (Full() || samples_.size() < 2) return -1.0;
        const double dt = samples_.back().first - samples_.front().first, dp = samples_.back().second - samples_.front().second;
        return dt >= 20.0 && dp > 0.005 ? (1.0 - progress_) * dt / dp : -1.0;
    }

private:
    static constexpr double kLoadingSeconds = 15.0;  // the longest a new floor is waited for
    static constexpr double kSettleSeconds = 2.0;
    // a long window, so that the pace is an average over many packs and pauses (the ETA jumped wildly with 60 s)
    static constexpr double kPaceSeconds = 300.0;
    static constexpr float kJitter = 0.02f, kLeap = 0.25f;

    int number_ = 0, kind_ = 0;
    float progress_ = 0.f;
    bool inside_ = false;
    uint32_t place_ = 0;
    double seconds_ = 0.0, start_ = 0.0, seen_ = 0.0;
    double leftAt_ = -1.0, oddSince_ = -1.0;  // since when; negative = not now
    std::deque<std::pair<double, float>> samples_;  // (seconds in the rift, progress), about one per second
};

}  // namespace d3hud
