// Throwback32 file, GPL-3.0-or-later; see LICENSE.
#pragma once

#include <cstdint>

namespace armbat {

// The 32-bit guest's struct itimerval: four 32-bit fields.
struct GuestItimerval {
    std::int32_t interval_sec;
    std::int32_t interval_usec;
    std::int32_t value_sec;
    std::int32_t value_usec;
};

// setitimer/getitimer for the guest process (bionic's alarm() is setitimer
// ITIMER_REAL). One host thread runs all three timers and sends SIGALRM,
// SIGVTALRM or SIGPROF to the guest process when one expires. ITIMER_REAL
// counts wall time; ITIMER_VIRTUAL and ITIMER_PROF count the host process's
// CPU time, which includes the JIT's own work. Both return 0 or -errno.
int GuestSetitimer(int which, const GuestItimerval* value, GuestItimerval* old);
int GuestGetitimer(int which, GuestItimerval* value);

}  // namespace armbat
