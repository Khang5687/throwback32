// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#include "armbat/guest_itimer.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <ctime>
#include <mutex>
#include <thread>
#include <vector>

#include "armbat/guest_signal.h"

namespace armbat {
namespace {

constexpr int kTimerCount = 3;  // ITIMER_REAL, ITIMER_VIRTUAL, ITIMER_PROF
constexpr int kTimerSignals[kTimerCount] = {SIGALRM, SIGVTALRM, SIGPROF};
constexpr std::int64_t kMicrosPerSecond = 1000000;

// Microseconds on the clock the timer counts: wall time for ITIMER_REAL, the
// process's CPU time for the other two.
std::int64_t Now(int which) {
    timespec now{};
    ::clock_gettime(which == 0 ? CLOCK_MONOTONIC : CLOCK_PROCESS_CPUTIME_ID, &now);
    return static_cast<std::int64_t>(now.tv_sec) * kMicrosPerSecond + now.tv_nsec / 1000;
}

bool ToMicros(std::int32_t sec, std::int32_t usec, std::int64_t* micros) {
    if (sec < 0 || usec < 0 || usec >= kMicrosPerSecond) {
        return false;
    }
    *micros = static_cast<std::int64_t>(sec) * kMicrosPerSecond + usec;
    return true;
}

class IntervalTimers {
public:
    ~IntervalTimers() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    int Set(int which, const GuestItimerval& value, GuestItimerval* old) {
        std::int64_t first = 0;
        std::int64_t interval = 0;
        if (!ToMicros(value.value_sec, value.value_usec, &first) ||
            !ToMicros(value.interval_sec, value.interval_usec, &interval)) {
            return -EINVAL;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (old != nullptr) {
            *old = DescribeLocked(which);
        }
        // A CPU timer that is off keeps its interval, the real one does not.
        timers_[which] = first != 0 ? Timer{Now(which) + first, interval} : Timer{0, which == 0 ? 0 : interval};
        if (first != 0 && !thread_.joinable()) {
            thread_ = std::thread([this] { Run(); });
        }
        wake_.notify_all();
        return 0;
    }

    GuestItimerval Get(int which) {
        std::lock_guard<std::mutex> lock(mutex_);
        return DescribeLocked(which);
    }

private:
    struct Timer {
        std::int64_t deadline = 0;  // 0: disarmed
        std::int64_t interval = 0;
    };

    GuestItimerval DescribeLocked(int which) const {
        GuestItimerval out{};
        const Timer& timer = timers_[which];
        out.interval_sec = static_cast<std::int32_t>(timer.interval / kMicrosPerSecond);
        out.interval_usec = static_cast<std::int32_t>(timer.interval % kMicrosPerSecond);
        if (timer.deadline != 0) {
            // An armed timer never reads as zero: zero means disarmed.
            const std::int64_t left = std::max<std::int64_t>(timer.deadline - Now(which), 1);
            out.value_sec = static_cast<std::int32_t>(left / kMicrosPerSecond);
            out.value_usec = static_cast<std::int32_t>(left % kMicrosPerSecond);
        }
        return out;
    }

    void Run() {
        // CPU time can run ahead of wall time by one second per core, so a CPU
        // timer's wait is its remaining time shared out over the cores.
        const std::int64_t cores =
            std::max<std::int64_t>(1, static_cast<std::int64_t>(std::thread::hardware_concurrency()));
        std::unique_lock<std::mutex> lock(mutex_);
        while (!stop_) {
            std::vector<int> fired;
            std::int64_t wait = 3600 * kMicrosPerSecond;
            for (int which = 0; which < kTimerCount; ++which) {
                Timer& timer = timers_[which];
                if (timer.deadline == 0) {
                    continue;
                }
                const std::int64_t now = Now(which);
                if (now >= timer.deadline) {
                    fired.push_back(kTimerSignals[which]);
                    // A periodic timer that fell behind fires once and restarts
                    // from now, as the kernel's does.
                    timer.deadline = timer.interval == 0
                                         ? 0
                                         : std::max(timer.deadline + timer.interval, now + 1);
                }
                if (timer.deadline != 0) {
                    const std::int64_t left = timer.deadline - Now(which);
                    wait = std::min(wait, which == 0 ? left : left / cores);
                }
            }
            if (!fired.empty()) {
                lock.unlock();
                for (int signal : fired) {
                    SendGuestProcessSignal(signal);
                }
                lock.lock();
                continue;
            }
            wake_.wait_for(lock, std::chrono::microseconds(std::max<std::int64_t>(wait, 500)));
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_;
    Timer timers_[kTimerCount];
    std::thread thread_;
    bool stop_ = false;
};

IntervalTimers& Timers() {
    static IntervalTimers timers;
    return timers;
}

}  // namespace

int GuestSetitimer(int which, const GuestItimerval* value, GuestItimerval* old) {
    if (which < 0 || which >= kTimerCount) {
        return -EINVAL;
    }
    // A null new value is allowed by Linux and disarms the timer.
    const GuestItimerval none{};
    return Timers().Set(which, value != nullptr ? *value : none, old);
}

int GuestGetitimer(int which, GuestItimerval* value) {
    if (which < 0 || which >= kTimerCount || value == nullptr) {
        return which < 0 || which >= kTimerCount ? -EINVAL : -EFAULT;
    }
    *value = Timers().Get(which);
    return 0;
}

}  // namespace armbat
