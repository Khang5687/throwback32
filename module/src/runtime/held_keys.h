// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The keys of a native activity between the platform's input queue and the guest's.
//
// Android waits for the answer to every key it gives a native activity (AInputQueue_finishEvent): one the game
// left alone goes on to the activity, which is how Back closes a game that has no use for it. The guest answers on
// its own thread, a moment later, so the platform's event is held here until then.
#pragma once

#include <cstdint>
#include <iterator>
#include <map>
#include <mutex>

namespace tb32 {

class HeldKeys {
public:
    // AInputQueue_finishEvent. Called with the lock held, so that Forget cannot free the queue meanwhile.
    using Finish = void (*)(void* queue, void* event, bool handled);
    explicit HeldKeys(Finish finish) : finish_(finish) {}

    // The ticket to answer for `event`, never 0.
    std::uint64_t Hold(void* queue, void* event, std::int64_t now) {
        const std::lock_guard lock(mutex_);
        const std::uint64_t ticket = ++last_;
        held_[ticket] = {queue, event, now};
        return ticket;
    }

    // Hands the guest's answer to the platform. A ticket that is no longer held was answered by Expire or Forget.
    void Answer(std::uint64_t ticket, bool handled) {
        const std::lock_guard lock(mutex_);
        const auto found = held_.find(ticket);
        if (found == held_.end()) {
            return;
        }
        const Key key = found->second;
        held_.erase(found);
        finish_(key.queue, key.event, handled);
    }

    // The platform is freeing `queue` and finishes its events itself.
    void Forget(void* queue) {
        const std::lock_guard lock(mutex_);
        for (auto entry = held_.begin(); entry != held_.end();) {
            entry = entry->second.queue == queue ? held_.erase(entry) : std::next(entry);
        }
    }

    // Answers "taken" for every key held since `before` or longer: a game that is busy loading must not become
    // "isn't responding" for a key press. The time the oldest key left was held at, or -1 when none is.
    std::int64_t Expire(std::int64_t before) {
        const std::lock_guard lock(mutex_);
        while (!held_.empty() && held_.begin()->second.since <= before) {
            const Key key = held_.begin()->second;
            held_.erase(held_.begin());
            finish_(key.queue, key.event, true);
        }
        return held_.empty() ? -1 : held_.begin()->second.since;
    }

private:
    struct Key {
        void* queue;
        void* event;
        std::int64_t since;
    };

    const Finish finish_;
    std::mutex mutex_;
    std::uint64_t last_ = 0;
    std::map<std::uint64_t, Key> held_;  // tickets grow, so the first is the oldest
};

}  // namespace tb32
