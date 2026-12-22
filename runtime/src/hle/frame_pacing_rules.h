// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The arithmetic of armbat/frame_pacing.h: when a guest's refreshes are, and
// when a frame may be shown. No platform and no clock in here, so
// tests/runtime/frame_pacing_test.cpp can run it against simulated panels.
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace armbat::pacing {

inline constexpr std::int64_t kSecondNs = 1'000'000'000;

constexpr std::int64_t PeriodOf(float rate) {
    return static_cast<std::int64_t>(static_cast<double>(kSecondNs) / static_cast<double>(rate));
}

// Whether a panel refreshing every `panel` ns outruns a guest whose frame is
// `guest` ns long. 3% apart is the same rate: panels report 59.94, 60.000004
// or 60.3 for "60". An unknown panel (0) does not count as fast.
constexpr bool Outruns(std::int64_t panel, std::int64_t guest) {
    return panel > 0 && panel < guest - guest * 3 / 100;
}

// The guest's own refreshes are the multiples of its period on CLOCK_MONOTONIC,
// so every thread sees the same ones, as with a real panel.
constexpr std::int64_t TickAt(std::int64_t now, std::int64_t period) { return now - now % period; }
constexpr std::int64_t TickAfter(std::int64_t now, std::int64_t period) {
    return TickAt(now, period) + period;
}

// Lets one surface's frames through on an even grid, one per period.
class FrameGate {
public:
    // The time the frame offered at `now` may go, `now` itself when it is not
    // early. The frame counts as shown then. One that is late by no more than
    // `patience` keeps the grid, so jitter costs no frame; a later one starts a
    // new grid, `credit` behind it: that much of the delay may be made up for.
    std::int64_t Admit(std::int64_t now, std::int64_t period, std::int64_t patience, std::int64_t credit) {
        if (now - next_ > patience) {
            next_ = now - credit;
        }
        next_ = std::min(next_, now + period);  // after a change of rate
        const std::int64_t go = std::max(now, next_);
        next_ += period;
        return go;
    }

private:
    std::int64_t next_ = 0;  // when the next frame is on the grid
};

// One surface's side of eglSwapBuffers.
class SwapPacer {
public:
    // The guest called eglSwapInterval(interval). Android knows 0 and 1 only
    // (Surface.cpp, maxSwapInterval): 2 paces like 1 on a real phone too.
    void SetInterval(int interval) { free_ = interval <= 0; }

    // The time a frame offered at `now` may be handed to the platform.
    // `outrun`: the panel is faster than the guest.
    std::int64_t Offer(std::int64_t now, std::int64_t guest_period, bool outrun) {
        // Interval 0 asks for no pacing, and gets none from a 60 Hz panel.
        if (free_) {
            return now;
        }
        if (outrun) {
            return gate_.Admit(now, guest_period, guest_period / 2, 0);
        }
        // Out of the way: after a hitch the empty buffers may fill at once, as
        // on any panel. What stays over the rate by more than 3% is held.
        const std::int64_t buffers = 3 * guest_period;
        return gate_.Admit(now, guest_period - guest_period * 3 / 100, buffers, buffers);
    }

private:
    FrameGate gate_;
    bool free_ = false;
};

// What waits for the guest's refreshes on one looper thread. A post runs at the
// first refresh after now + delay, so once per refresh when every callback
// posts the next, as with a choreographer.
template <typename Work>
class TickQueue {
public:
    // The refresh the post waits for.
    std::int64_t Post(std::int64_t now, std::int64_t delay, std::int64_t period, Work work) {
        const std::int64_t due = TickAfter(now + delay, period);
        waiting_.push_back({due, std::move(work)});
        return due;
    }

    // Takes out what is due at `now`, in the order it was posted.
    std::vector<Work> Take(std::int64_t now) {
        std::vector<Work> due;
        std::erase_if(waiting_, [&](Entry& entry) {
            if (entry.due > now) {
                return false;
            }
            due.push_back(std::move(entry.work));
            return true;
        });
        return due;
    }

    // The earliest refresh something waits for, 0 for none.
    std::int64_t Next() const {
        std::int64_t next = 0;
        for (const Entry& entry : waiting_) {
            next = next == 0 ? entry.due : std::min(next, entry.due);
        }
        return next;
    }

private:
    struct Entry {
        std::int64_t due;
        Work work;
    };
    std::vector<Entry> waiting_;
};

}  // namespace armbat::pacing
