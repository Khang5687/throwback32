// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Everything libc, libm, libz and libdl gained between Android 7 and Android 15
// that compat.c does not have.
//
// This library is a DT_NEEDED of the guest's own libc.so (tools/
// add_guest_needed.py), so every lookup reaches it, and reaches it after the
// application's own libraries: the linker searches a library's dependencies
// breadth first. The global libraries (compat.c) are searched before them, and
// an application that carries its own iconv, zlib or unwinder would get these
// instead of its own: MX Player's libmxutil.so exports an iconv with the
// charsets bionic's does not have. dlsym on libc, libm or libz finds these too.
//
// It is mapped at every guest process start, before libc's own constructors, so
// it has no constructors, and it binds to the guest's libc and libdl only.
//
// glob, iconv, posix_spawn, hsearch, C11 threads, message catalogues,
// backtrace, the stdio_ext calls and the complex functions come from the NDK's
// static bionic (libc.a, libm.a). gen_platform_shims.py --newer writes the list of
// names to export, so a name none of these has is a link error.

// For an old API level the NDK's headers have these inline, or under the name of
// the call without _l.
#define android_get_device_api_level header_android_get_device_api_level
#define mbsrtowcs_l header_mbsrtowcs_l
#define strptime_l header_strptime_l
#define wcsftime_l header_wcsftime_l
#define wcsrtombs_l header_wcsrtombs_l
#define wcstod_l header_wcstod_l
#define wcstof_l header_wcstof_l
#define wcstol_l header_wcstol_l
#define wcstoul_l header_wcstoul_l
#define strtod_l header_strtod_l
#define strtof_l header_strtof_l
#define strtol_l header_strtol_l
#define strtoul_l header_strtoul_l
#define swab header_swab
#define tcgetwinsize header_tcgetwinsize
#define tcsetwinsize header_tcsetwinsize

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <locale.h>
#include <malloc.h>
#include <mntent.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#undef android_get_device_api_level
#undef mbsrtowcs_l
#undef strptime_l
#undef wcsftime_l
#undef wcsrtombs_l
#undef wcstod_l
#undef wcstof_l
#undef wcstol_l
#undef wcstoul_l
#undef strtod_l
#undef strtof_l
#undef strtol_l
#undef strtoul_l
#undef swab
#undef tcgetwinsize
#undef tcsetwinsize

#define EXPORT __attribute__((visibility("default")))

// The kernel's signal set is 64 bits; this libc's sigset_t has 32.
typedef uint64_t sigset64;
#define KERNEL_SET_SIZE 8

static sigset64 widen(const sigset_t* set) { return set != NULL ? *(const uint32_t*)set : 0; }

static int invalid(int error) {
    errno = error;
    return -1;
}

// --- memory and strings -------------------------------------------------------

EXPORT void* aligned_alloc(size_t alignment, size_t size) {
    if (alignment == 0 || (alignment & (alignment - 1)) != 0 || size % alignment != 0) {
        errno = EINVAL;
        return NULL;
    }
    return memalign(alignment, size);
}

EXPORT void* reallocarray(void* pointer, size_t count, size_t size) {
    size_t bytes;
    if (__builtin_mul_overflow(count, size, &bytes)) {
        errno = ENOMEM;
        return NULL;
    }
    return realloc(pointer, bytes);
}

// 0 is mallopt's failure: this heap has none of the options.
EXPORT int mallopt(int parameter, int value) {
    (void)parameter;
    (void)value;
    return 0;
}

EXPORT void* (*volatile __malloc_hook)(size_t, const void*);
EXPORT void* (*volatile __realloc_hook)(void*, size_t, const void*);
EXPORT void (*volatile __free_hook)(void*, const void*);
EXPORT void* (*volatile __memalign_hook)(size_t, size_t, const void*);

EXPORT void* memset_explicit(void* destination, int value, size_t size) {
    memset(destination, value, size);
    __asm__ __volatile__("" : : "r"(destination) : "memory");
    return destination;
}

EXPORT void* __mempcpy_chk(void* destination, const void* source, size_t size, size_t room) {
    if (size > room) {
        abort();
    }
    return (char*)memcpy(destination, source, size) + size;
}

EXPORT void swab(const void* from, void* to, ssize_t length) {
    const uint8_t* source = from;
    uint8_t* target = to;
    for (; length > 1; length -= 2, source += 2, target += 2) {
        const uint8_t first = source[0];
        target[0] = source[1];
        target[1] = first;
    }
}

EXPORT int ffsl(long value) { return __builtin_ffsl(value); }
EXPORT int ffsll(long long value) { return __builtin_ffsll(value); }

EXPORT int mblen(const char* text, size_t length) {
    static mbstate_t state;
    return (int)mbrlen(text, length, &state);
}

static const struct {
    int number;
    const char* name;
} kErrorNames[] = {
#define E(name) {name, #name}
    E(EPERM), E(ENOENT), E(ESRCH), E(EINTR), E(EIO), E(ENXIO), E(E2BIG), E(ENOEXEC), E(EBADF),
    E(ECHILD), E(EAGAIN), E(ENOMEM), E(EACCES), E(EFAULT), E(ENOTBLK), E(EBUSY), E(EEXIST),
    E(EXDEV), E(ENODEV), E(ENOTDIR), E(EISDIR), E(EINVAL), E(ENFILE), E(EMFILE), E(ENOTTY),
    E(ETXTBSY), E(EFBIG), E(ENOSPC), E(ESPIPE), E(EROFS), E(EMLINK), E(EPIPE), E(EDOM),
    E(ERANGE), E(EDEADLK), E(ENAMETOOLONG), E(ENOLCK), E(ENOSYS), E(ENOTEMPTY), E(ELOOP),
    E(ENOMSG), E(EIDRM), E(ECHRNG), E(EL2NSYNC), E(EL3HLT), E(EL3RST), E(ELNRNG), E(EUNATCH),
    E(ENOCSI), E(EL2HLT), E(EBADE), E(EBADR), E(EXFULL), E(ENOANO), E(EBADRQC), E(EBADSLT),
    E(EBFONT), E(ENOSTR), E(ENODATA), E(ETIME), E(ENOSR), E(ENONET), E(ENOPKG), E(EREMOTE),
    E(ENOLINK), E(EADV), E(ESRMNT), E(ECOMM), E(EPROTO), E(EMULTIHOP), E(EDOTDOT), E(EBADMSG),
    E(EOVERFLOW), E(ENOTUNIQ), E(EBADFD), E(EREMCHG), E(ELIBACC), E(ELIBBAD), E(ELIBSCN),
    E(ELIBMAX), E(ELIBEXEC), E(EILSEQ), E(ERESTART), E(ESTRPIPE), E(EUSERS), E(ENOTSOCK),
    E(EDESTADDRREQ), E(EMSGSIZE), E(EPROTOTYPE), E(ENOPROTOOPT), E(EPROTONOSUPPORT),
    E(ESOCKTNOSUPPORT), E(EOPNOTSUPP), E(EPFNOSUPPORT), E(EAFNOSUPPORT), E(EADDRINUSE),
    E(EADDRNOTAVAIL), E(ENETDOWN), E(ENETUNREACH), E(ENETRESET), E(ECONNABORTED), E(ECONNRESET),
    E(ENOBUFS), E(EISCONN), E(ENOTCONN), E(ESHUTDOWN), E(ETOOMANYREFS), E(ETIMEDOUT),
    E(ECONNREFUSED), E(EHOSTDOWN), E(EHOSTUNREACH), E(EALREADY), E(EINPROGRESS), E(ESTALE),
    E(EUCLEAN), E(ENOTNAM), E(ENAVAIL), E(EISNAM), E(EREMOTEIO), E(EDQUOT), E(ENOMEDIUM),
    E(EMEDIUMTYPE), E(ECANCELED), E(ENOKEY), E(EKEYEXPIRED), E(EKEYREVOKED), E(EKEYREJECTED),
    E(EOWNERDEAD), E(ENOTRECOVERABLE), E(ERFKILL), E(EHWPOISON),
#undef E
};

EXPORT const char* strerrorname_np(int number) {
    if (number == 0) {
        return "0";
    }
    for (size_t index = 0; index < sizeof(kErrorNames) / sizeof(kErrorNames[0]); ++index) {
        if (kErrorNames[index].number == number) {
            return kErrorNames[index].name;
        }
    }
    return NULL;
}

// --- the _l variants (bionic has only the C and C.UTF-8 locales) -----------------

EXPORT double strtod_l(const char* text, char** end, locale_t locale) {
    (void)locale;
    return strtod(text, end);
}
EXPORT float strtof_l(const char* text, char** end, locale_t locale) {
    (void)locale;
    return strtof(text, end);
}
EXPORT long strtol_l(const char* text, char** end, int base, locale_t locale) {
    (void)locale;
    return strtol(text, end, base);
}
EXPORT unsigned long strtoul_l(const char* text, char** end, int base, locale_t locale) {
    (void)locale;
    return strtoul(text, end, base);
}
EXPORT double wcstod_l(const wchar_t* text, wchar_t** end, locale_t locale) {
    (void)locale;
    return wcstod(text, end);
}
EXPORT float wcstof_l(const wchar_t* text, wchar_t** end, locale_t locale) {
    (void)locale;
    return wcstof(text, end);
}
EXPORT long wcstol_l(const wchar_t* text, wchar_t** end, int base, locale_t locale) {
    (void)locale;
    return wcstol(text, end, base);
}
EXPORT unsigned long wcstoul_l(const wchar_t* text, wchar_t** end, int base, locale_t locale) {
    (void)locale;
    return wcstoul(text, end, base);
}
EXPORT size_t mbsrtowcs_l(wchar_t* to, const char** from, size_t count, mbstate_t* state,
                          locale_t locale) {
    (void)locale;
    return mbsrtowcs(to, from, count, state);
}
EXPORT size_t wcsrtombs_l(char* to, const wchar_t** from, size_t count, mbstate_t* state,
                          locale_t locale) {
    (void)locale;
    return wcsrtombs(to, from, count, state);
}
EXPORT size_t wcsftime_l(wchar_t* to, size_t size, const wchar_t* format, const struct tm* time,
                         locale_t locale) {
    (void)locale;
    return wcsftime(to, size, format, time);
}
EXPORT char* strptime_l(const char* text, const char* format, struct tm* time, locale_t locale) {
    (void)locale;
    return strptime(text, format, time);
}

EXPORT wctrans_t wctrans(const char* name) {
    if (strcmp(name, "tolower") == 0) {
        return (wctrans_t)1;
    }
    if (strcmp(name, "toupper") == 0) {
        return (wctrans_t)2;
    }
    errno = EINVAL;
    return (wctrans_t)0;
}
EXPORT wctrans_t wctrans_l(const char* name, locale_t locale) {
    (void)locale;
    return wctrans(name);
}
EXPORT wint_t towctrans(wint_t character, wctrans_t transform) {
    if (transform == (wctrans_t)1) {
        return towlower(character);
    }
    if (transform == (wctrans_t)2) {
        return towupper(character);
    }
    errno = EINVAL;
    return 0;
}
EXPORT wint_t towctrans_l(wint_t character, wctrans_t transform, locale_t locale) {
    (void)locale;
    return towctrans(character, transform);
}

// --- stdio --------------------------------------------------------------------

// The locked call is a correct unlocked one.
EXPORT int fflush_unlocked(FILE* file) { return fflush(file); }
EXPORT int fgetc_unlocked(FILE* file) { return getc_unlocked(file); }
EXPORT int fputc_unlocked(int character, FILE* file) { return putc_unlocked(character, file); }
EXPORT char* fgets_unlocked(char* text, int size, FILE* file) { return fgets(text, size, file); }
EXPORT int fputs_unlocked(const char* text, FILE* file) { return fputs(text, file); }
EXPORT size_t fread_unlocked(void* data, size_t size, size_t count, FILE* file) {
    return fread(data, size, count, file);
}
EXPORT size_t fwrite_unlocked(const void* data, size_t size, size_t count, FILE* file) {
    return fwrite(data, size, count, file);
}

EXPORT char* ctermid(char* text) {
    return text != NULL ? strcpy(text, "/dev/tty") : (char*)"/dev/tty";
}

EXPORT int tcgetwinsize(int fd, struct winsize* size) { return ioctl(fd, TIOCGWINSZ, size); }
EXPORT int tcsetwinsize(int fd, const struct winsize* size) { return ioctl(fd, TIOCSWINSZ, size); }

EXPORT char* hasmntopt(const struct mntent* entry, const char* option) {
    const size_t length = strlen(option);
    for (char* at = entry->mnt_opts; at != NULL; at = strchr(at, ',')) {
        at += *at == ',';
        if (strncmp(at, option, length) == 0 &&
            (at[length] == '\0' || at[length] == ',' || at[length] == '=')) {
            return at;
        }
    }
    return NULL;
}

// --- time ---------------------------------------------------------------------

EXPORT int timespec_get(struct timespec* time, int base) {
    return base > 0 && clock_gettime(base - 1, time) == 0 ? base : 0;
}
EXPORT int timespec_getres(struct timespec* time, int base) {
    return base > 0 && clock_getres(base - 1, time) == 0 ? base : 0;
}

// The time zone objects of API 35: this libc's zone code has one zone per
// process, so there are none, and tzalloc says so.
EXPORT void* tzalloc(const char* name) {
    (void)name;
    errno = ENOSYS;
    return NULL;
}
EXPORT void tzfree(void* zone) { (void)zone; }
EXPORT struct tm* localtime_rz(void* zone, const time_t* time, struct tm* result) {
    (void)zone;
    (void)time;
    (void)result;
    errno = ENOSYS;
    return NULL;
}
EXPORT time_t mktime_z(void* zone, struct tm* time) {
    (void)zone;
    (void)time;
    return invalid(ENOSYS);
}

static const struct timespec* from_timeval(const struct timeval* from, struct timespec* to) {
    if (from == NULL) {
        return NULL;
    }
    for (int index = 0; index < 2; ++index) {
        to[index].tv_sec = from[index].tv_sec;
        to[index].tv_nsec = from[index].tv_usec * 1000;
    }
    return to;
}
EXPORT int futimes(int fd, const struct timeval times[2]) {
    struct timespec converted[2];
    return futimens(fd, from_timeval(times, converted));
}
EXPORT int lutimes(const char* path, const struct timeval times[2]) {
    struct timespec converted[2];
    return utimensat(AT_FDCWD, path, from_timeval(times, converted), AT_SYMLINK_NOFOLLOW);
}
EXPORT int futimesat(int directory, const char* path, const struct timeval times[2]) {
    struct timespec converted[2];
    return utimensat(directory, path, from_timeval(times, converted), 0);
}

// --- threads ------------------------------------------------------------------

// This libc waits against the real-time clock; a deadline on the monotonic one
// is moved over by the difference the two clocks have now.
static int realtime_deadline(clockid_t clock, const struct timespec* deadline,
                             struct timespec* converted) {
    if (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME) {
        return EINVAL;
    }
    *converted = *deadline;
    if (clock == CLOCK_REALTIME || deadline->tv_nsec < 0 || deadline->tv_nsec >= 1000000000) {
        return 0;
    }
    struct timespec here;
    struct timespec real;
    clock_gettime(clock, &here);
    clock_gettime(CLOCK_REALTIME, &real);
    converted->tv_sec += real.tv_sec - here.tv_sec;
    converted->tv_nsec += real.tv_nsec - here.tv_nsec;
    if (converted->tv_nsec < 0) {
        converted->tv_nsec += 1000000000;
        converted->tv_sec -= 1;
    } else if (converted->tv_nsec >= 1000000000) {
        converted->tv_nsec -= 1000000000;
        converted->tv_sec += 1;
    }
    return 0;
}

EXPORT int pthread_mutex_clocklock(pthread_mutex_t* mutex, clockid_t clock,
                                   const struct timespec* deadline) {
    struct timespec real;
    const int error = realtime_deadline(clock, deadline, &real);
    return error != 0 ? error : pthread_mutex_timedlock(mutex, &real);
}
EXPORT int pthread_mutex_timedlock_monotonic_np(pthread_mutex_t* mutex,
                                                const struct timespec* deadline) {
    return pthread_mutex_clocklock(mutex, CLOCK_MONOTONIC, deadline);
}
EXPORT int pthread_rwlock_clockrdlock(pthread_rwlock_t* lock, clockid_t clock,
                                      const struct timespec* deadline) {
    struct timespec real;
    const int error = realtime_deadline(clock, deadline, &real);
    return error != 0 ? error : pthread_rwlock_timedrdlock(lock, &real);
}
EXPORT int pthread_rwlock_clockwrlock(pthread_rwlock_t* lock, clockid_t clock,
                                      const struct timespec* deadline) {
    struct timespec real;
    const int error = realtime_deadline(clock, deadline, &real);
    return error != 0 ? error : pthread_rwlock_timedwrlock(lock, &real);
}
EXPORT int pthread_rwlock_timedrdlock_monotonic_np(pthread_rwlock_t* lock,
                                                   const struct timespec* deadline) {
    return pthread_rwlock_clockrdlock(lock, CLOCK_MONOTONIC, deadline);
}
EXPORT int pthread_rwlock_timedwrlock_monotonic_np(pthread_rwlock_t* lock,
                                                   const struct timespec* deadline) {
    return pthread_rwlock_clockwrlock(lock, CLOCK_MONOTONIC, deadline);
}
EXPORT int sem_clockwait(sem_t* semaphore, clockid_t clock, const struct timespec* deadline) {
    struct timespec real;
    const int error = realtime_deadline(clock, deadline, &real);
    return error != 0 ? invalid(error) : sem_timedwait(semaphore, &real);
}
EXPORT int sem_timedwait_monotonic_np(sem_t* semaphore, const struct timespec* deadline) {
    return sem_clockwait(semaphore, CLOCK_MONOTONIC, deadline);
}

extern int pthread_cond_timedwait_monotonic_np(pthread_cond_t*, pthread_mutex_t*,
                                               const struct timespec*);

EXPORT int pthread_cond_clockwait(pthread_cond_t* condition, pthread_mutex_t* mutex,
                                  clockid_t clock, const struct timespec* deadline) {
    switch (clock) {
    case CLOCK_MONOTONIC:
        return pthread_cond_timedwait_monotonic_np(condition, mutex, deadline);
    case CLOCK_REALTIME: return pthread_cond_timedwait(condition, mutex, deadline);
    default: return EINVAL;
    }
}

// This libc's mutexes have no priority inheritance.
EXPORT int pthread_mutexattr_getprotocol(const pthread_mutexattr_t* attributes, int* protocol) {
    (void)attributes;
    *protocol = 0;  // PTHREAD_PRIO_NONE
    return 0;
}
EXPORT int pthread_mutexattr_setprotocol(pthread_mutexattr_t* attributes, int protocol) {
    (void)attributes;
    return protocol == 0 ? 0 : protocol == 1 ? ENOTSUP : EINVAL;
}

// This libc's pthread_create applies a policy other than SCHED_NORMAL and
// ignores flag bits it does not know; the choice is kept in one of those.
#define TB32_ATTR_INHERIT 0x40000000u
EXPORT int pthread_attr_setinheritsched(pthread_attr_t* attributes, int choice) {
    if (choice != 0 && choice != 1) {  // PTHREAD_EXPLICIT_SCHED, PTHREAD_INHERIT_SCHED
        return EINVAL;
    }
    uint32_t* flags = (uint32_t*)attributes;
    *flags = choice == 1 ? *flags | TB32_ATTR_INHERIT : *flags & ~TB32_ATTR_INHERIT;
    if (choice == 1) {
        attributes->sched_policy = SCHED_NORMAL;
        attributes->sched_priority = 0;
    }
    return 0;
}
EXPORT int pthread_attr_getinheritsched(const pthread_attr_t* attributes, int* choice) {
    *choice = (*(const uint32_t*)attributes & TB32_ATTR_INHERIT) != 0;
    return 0;
}

EXPORT int pthread_setschedprio(pthread_t thread, int priority) {
    int policy;
    struct sched_param parameters;
    const int error = pthread_getschedparam(thread, &policy, &parameters);
    if (error != 0) {
        return error;
    }
    parameters.sched_priority = priority;
    return pthread_setschedparam(thread, policy, &parameters);
}

EXPORT pid_t _Fork(void) { return fork(); }

EXPORT int fexecve(int fd, char* const* arguments, char* const* environment) {
    char path[40];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    execve(path, arguments, environment);
    if (errno == ENOENT) {
        errno = EBADF;
    }
    return -1;
}

// --- signals with the kernel's 64-bit set (bionic signal.cpp, sigaction.cpp) ----

struct sigaction_kernel {
    void* handler;
    uint32_t flags;
    void (*restorer)(void);
    sigset64 mask;
} __attribute__((packed));

#define TB32_SA_RESTORER 0x04000000u

__attribute__((naked)) static void restore(void) { __asm__("mov r7, #119\n svc #0"); }
__attribute__((naked)) static void restore_rt(void) { __asm__("mov r7, #173\n svc #0"); }

EXPORT int sigaction64(int signal, const struct sigaction_kernel* action,
                       struct sigaction_kernel* old) {
    struct sigaction_kernel converted;
    if (action != NULL) {
        converted = *action;
        if ((converted.flags & TB32_SA_RESTORER) == 0) {
            converted.restorer = (converted.flags & SA_SIGINFO) != 0 ? restore_rt : restore;
            converted.flags |= TB32_SA_RESTORER;
        }
    }
    return (int)syscall(__NR_rt_sigaction, signal, action != NULL ? &converted : NULL, old,
                        KERNEL_SET_SIZE);
}

EXPORT int sigemptyset64(sigset64* set) {
    if (set == NULL) {
        return invalid(EINVAL);
    }
    *set = 0;
    return 0;
}
EXPORT int sigfillset64(sigset64* set) {
    if (set == NULL) {
        return invalid(EINVAL);
    }
    *set = ~0ull;
    return 0;
}
static int valid_signal(const void* set, int signal) {
    return set != NULL && signal >= 1 && signal <= 64;
}
EXPORT int sigaddset64(sigset64* set, int signal) {
    if (!valid_signal(set, signal)) {
        return invalid(EINVAL);
    }
    *set |= 1ull << (signal - 1);
    return 0;
}
EXPORT int sigdelset64(sigset64* set, int signal) {
    if (!valid_signal(set, signal)) {
        return invalid(EINVAL);
    }
    *set &= ~(1ull << (signal - 1));
    return 0;
}
EXPORT int sigismember64(const sigset64* set, int signal) {
    if (!valid_signal(set, signal)) {
        return invalid(EINVAL);
    }
    return (int)((*set >> (signal - 1)) & 1);
}
EXPORT int sigprocmask64(int how, const sigset64* set, sigset64* old) {
    return (int)syscall(__NR_rt_sigprocmask, how, set, old, KERNEL_SET_SIZE);
}
EXPORT int pthread_sigmask64(int how, const sigset64* set, sigset64* old) {
    const int saved = errno;
    const int error = sigprocmask64(how, set, old) == -1 ? errno : 0;
    errno = saved;
    return error;
}
EXPORT int sigpending64(sigset64* set) {
    return (int)syscall(__NR_rt_sigpending, set, KERNEL_SET_SIZE);
}
EXPORT int sigsuspend64(const sigset64* set) {
    return (int)syscall(__NR_rt_sigsuspend, set, KERNEL_SET_SIZE);
}
EXPORT int sigtimedwait64(const sigset64* set, siginfo_t* info, const struct timespec* timeout) {
    return (int)syscall(__NR_rt_sigtimedwait, set, info, timeout, KERNEL_SET_SIZE);
}
EXPORT int sigwaitinfo64(const sigset64* set, siginfo_t* info) {
    return sigtimedwait64(set, info, NULL);
}
EXPORT int sigwait64(const sigset64* set, int* signal) {
    int result;
    do {
        result = sigwaitinfo64(set, NULL);
    } while (result == -1 && errno == EINTR);
    if (result == -1) {
        return errno;
    }
    *signal = result;
    return 0;
}
EXPORT int signalfd64(int fd, const sigset64* set, int flags) {
    return (int)syscall(__NR_signalfd4, fd, set, KERNEL_SET_SIZE, flags);
}

static int change_mask(int how, int signal) {
    sigset64 set = 0;
    return sigaddset64(&set, signal) == -1 ? -1 : sigprocmask64(how, &set, NULL);
}
EXPORT int sighold(int signal) { return change_mask(SIG_BLOCK, signal); }
EXPORT int sigrelse(int signal) { return change_mask(SIG_UNBLOCK, signal); }
EXPORT int sigignore(int signal) {
    const struct sigaction_kernel action = {.handler = (void*)SIG_IGN};
    return sigaction64(signal, &action, NULL);
}
EXPORT int sigpause(int signal) {
    sigset64 set = 0;
    if (sigprocmask64(SIG_SETMASK, NULL, &set) == -1 || sigdelset64(&set, signal) == -1) {
        return -1;
    }
    return sigsuspend64(&set);
}
#define TB32_SIG_HOLD ((void*)2)
EXPORT void* sigset(int signal, void* handler) {
    const struct sigaction_kernel action = {.handler = handler};
    struct sigaction_kernel old;
    sigset64 set = 0;
    sigset64 old_set = 0;
    if (sigaddset64(&set, signal) == -1 ||
        sigaction64(signal, handler == TB32_SIG_HOLD ? NULL : &action, &old) == -1 ||
        sigprocmask64(handler == TB32_SIG_HOLD ? SIG_BLOCK : SIG_UNBLOCK, &set, &old_set) == -1) {
        return (void*)SIG_ERR;
    }
    return (old_set & set) != 0 ? TB32_SIG_HOLD : old.handler;
}

EXPORT int pthread_sigqueue(pthread_t thread, int signal, const union sigval value) {
    const pid_t tid = pthread_gettid_np(thread);
    if (tid == -1) {
        return ESRCH;
    }
    siginfo_t info;
    memset(&info, 0, sizeof(info));
    info.si_signo = signal;
    info.si_code = SI_QUEUE;
    info.si_pid = getpid();
    info.si_uid = getuid();
    info.si_value = value;
    const int saved = errno;
    const int error =
        syscall(__NR_rt_tgsigqueueinfo, getpid(), tid, signal, &info) == -1 ? errno : 0;
    errno = saved;
    return error;
}

// --- waiting with a 64-bit signal set ------------------------------------------

EXPORT int ppoll64(struct pollfd* fds, nfds_t count, const struct timespec* timeout,
                   const sigset64* set) {
    struct timespec left;  // the kernel writes back the time that is left
    if (timeout != NULL) {
        left = *timeout;
    }
    return (int)syscall(__NR_ppoll, fds, count, timeout != NULL ? &left : NULL, set,
                        KERNEL_SET_SIZE);
}
EXPORT int __ppoll64_chk(struct pollfd* fds, nfds_t count, const struct timespec* timeout,
                         const sigset64* set, size_t room) {
    if (room / sizeof(*fds) < count) {
        abort();
    }
    return ppoll64(fds, count, timeout, set);
}
EXPORT int pselect64(int count, fd_set* readable, fd_set* writable, fd_set* failed,
                     const struct timespec* timeout, const sigset64* set) {
    struct timespec left;
    if (timeout != NULL) {
        left = *timeout;
    }
    const struct {
        const sigset64* set;
        uint32_t size;
    } argument = {set, KERNEL_SET_SIZE};
    return (int)syscall(__NR_pselect6, count, readable, writable, failed,
                        timeout != NULL ? &left : NULL, &argument);
}
EXPORT int epoll_pwait64(int fd, struct epoll_event* events, int count, int timeout,
                         const sigset64* set) {
    return (int)syscall(__NR_epoll_pwait, fd, events, count, timeout, set, KERNEL_SET_SIZE);
}
EXPORT int epoll_pwait2_64(int fd, struct epoll_event* events, int count,
                           const struct timespec* timeout, const sigset64* set) {
    // epoll_pwait2 is Linux 5.11; milliseconds, rounded up, wait long enough.
    int milliseconds = -1;
    if (timeout != NULL) {
        const long long total =
            (long long)timeout->tv_sec * 1000 + (timeout->tv_nsec + 999999) / 1000000;
        milliseconds = total > INT32_MAX ? INT32_MAX : (int)total;
    }
    return epoll_pwait64(fd, events, count, milliseconds, set);
}
EXPORT int epoll_pwait2(int fd, struct epoll_event* events, int count,
                        const struct timespec* timeout, const sigset_t* set) {
    const sigset64 wide = widen(set);
    return epoll_pwait2_64(fd, events, count, timeout, set != NULL ? &wide : NULL);
}

// --- system calls this libc has no wrapper for (numbers: asm/unistd-eabi.h) -------

EXPORT int pidfd_open(pid_t process, unsigned flags) { return (int)syscall(434, process, flags); }
EXPORT int pidfd_getfd(int fd, int target, unsigned flags) {
    return (int)syscall(438, fd, target, flags);
}
EXPORT int sync_file_range(int fd, off64_t offset, off64_t length, unsigned flags) {
    return (int)syscall(341, fd, flags, offset, length);
}
EXPORT int getdomainname(char* name, size_t size) {
    struct utsname system;
    if (uname(&system) == -1) {
        return -1;
    }
    if (size < sizeof(system.domainname) && size <= strlen(system.domainname)) {
        return invalid(EINVAL);
    }
    strncpy(name, system.domainname, size);
    return 0;
}

#define TB32_IPC_64 0x0100
EXPORT int msgctl(int id, int command, void* buffer) {
    return (int)syscall(304, id, command | TB32_IPC_64, buffer);
}
EXPORT int msgget(key_t key, int flags) { return (int)syscall(303, key, flags); }
EXPORT ssize_t msgrcv(int id, void* message, size_t size, long type, int flags) {
    return syscall(302, id, message, size, type, flags);
}
EXPORT int msgsnd(int id, const void* message, size_t size, int flags) {
    return (int)syscall(301, id, message, size, flags);
}

static ssize_t vectored(int number, int fd, const struct iovec* ranges, int count, off64_t offset,
                        int flags) {
    // The offset is two words, low first, whatever the ABI's register pairs are.
    return syscall(number, fd, ranges, count, (uint32_t)offset, (uint32_t)(offset >> 32), flags);
}
EXPORT ssize_t preadv64v2(int fd, const struct iovec* ranges, int count, off64_t offset,
                          int flags) {
    return vectored(flags == 0 && offset != -1 ? 361 : 392, fd, ranges, count, offset, flags);
}
EXPORT ssize_t pwritev64v2(int fd, const struct iovec* ranges, int count, off64_t offset,
                           int flags) {
    return vectored(flags == 0 && offset != -1 ? 362 : 393, fd, ranges, count, offset, flags);
}
EXPORT ssize_t preadv2(int fd, const struct iovec* ranges, int count, off_t offset, int flags) {
    return preadv64v2(fd, ranges, count, offset, flags);
}
EXPORT ssize_t pwritev2(int fd, const struct iovec* ranges, int count, off_t offset, int flags) {
    return pwritev64v2(fd, ranges, count, offset, flags);
}

EXPORT ssize_t __sendto_chk(int fd, const void* data, size_t size, size_t room, int flags,
                            const struct sockaddr* address, socklen_t length) {
    if (size > room) {
        abort();
    }
    return sendto(fd, data, size, flags, address, length);
}

EXPORT int getloadavg(double averages[], int count) {
    struct sysinfo info;
    if (count < 0 || sysinfo(&info) == -1) {
        return -1;
    }
    if (count > 3) {
        count = 3;
    }
    for (int index = 0; index < count; ++index) {
        averages[index] = (double)info.loads[index] / 65536.0;
    }
    return count;
}

// --- users, networks, protocols -------------------------------------------------

EXPORT int getlogin_r(char* name, size_t size) {
    const char* login = getlogin();
    if (login == NULL) {
        return errno;
    }
    return strlcpy(name, login, size) >= size ? ERANGE : 0;
}

// The platform's own ids are the ones below 10000.
#define TB32_FIRST_APP_ID 10000
static uid_t next_user;
static gid_t next_group;
EXPORT void setpwent(void) { next_user = 0; }
EXPORT struct passwd* getpwent(void) {
    while (next_user < TB32_FIRST_APP_ID) {
        struct passwd* entry = getpwuid(next_user++);
        if (entry != NULL) {
            return entry;
        }
    }
    return NULL;
}
EXPORT void setgrent(void) { next_group = 0; }
EXPORT void endgrent(void) { next_group = 0; }
EXPORT struct group* getgrent(void) {
    while (next_group < TB32_FIRST_APP_ID) {
        struct group* entry = getgrgid(next_group++);
        if (entry != NULL) {
            return entry;
        }
    }
    return NULL;
}

// bionic has no such databases either: nothing to open, and the list is empty.
EXPORT void setnetent(int stay) { (void)stay; }
EXPORT void endnetent(void) {}
EXPORT struct netent* getnetent(void) { return NULL; }
EXPORT void setprotoent(int stay) { (void)stay; }
EXPORT void endprotoent(void) {}
EXPORT struct protoent* getprotoent(void) { return NULL; }
EXPORT void sethostent(int stay) { (void)stay; }
EXPORT void endhostent(void) {}

extern uint32_t arc4random(void);
EXPORT unsigned __res_randomid(void) { return arc4random() & 0xffff; }

// --- Android's own ---------------------------------------------------------------

// The property calls live in libthrowback32_props.so, which is opened later.
EXPORT int android_get_device_api_level(void) {
    int (*get)(const char*, char*) =
        (int (*)(const char*, char*))dlsym(RTLD_DEFAULT, "__system_property_get");
    char value[92] = "";
    const int level = get != NULL && get("ro.build.version.sdk", value) > 0 ? atoi(value) : 0;
    return level > 0 ? level : -1;
}

EXPORT int __system_property_wait(const void* property, uint32_t old_serial, uint32_t* new_serial,
                                  const struct timespec* timeout) {
    uint32_t (*serial_of)(const void*) =
        (uint32_t(*)(const void*))dlsym(RTLD_DEFAULT, "__system_property_serial");
    uint32_t (*area_serial)(void) =
        (uint32_t(*)(void))dlsym(RTLD_DEFAULT, "__system_property_area_serial");
    long long left = timeout != NULL ? (long long)timeout->tv_sec * 1000 + timeout->tv_nsec / 1000000
                                     : INT64_MAX;
    for (;;) {
        const uint32_t serial = property != NULL
                                    ? (serial_of != NULL ? serial_of(property) : old_serial)
                                    : (area_serial != NULL ? area_serial() : old_serial);
        if (serial != old_serial) {
            *new_serial = serial;
            return 1;
        }
        if (left <= 0) {
            return 0;
        }
        const long step = left < 50 ? (long)left : 50;
        const struct timespec pause = {0, step * 1000000};
        nanosleep(&pause, NULL);
        left -= step;
    }
}

// Extra text for a tombstone, which the container's reports do not carry.
struct crash_detail {
    const void* name;
    size_t name_size;
    const void* data;
    size_t data_size;
};
EXPORT struct crash_detail* android_crash_detail_register(const void* name, size_t name_size,
                                                          const void* data, size_t data_size) {
    struct crash_detail* detail = malloc(sizeof(*detail));
    if (detail != NULL) {
        *detail = (struct crash_detail){name, name_size, data, data_size};
    }
    return detail;
}
EXPORT void android_crash_detail_unregister(struct crash_detail* detail) { free(detail); }
EXPORT void android_crash_detail_replace_data(struct crash_detail* detail, const void* data,
                                              size_t size) {
    detail->data = data;
    detail->data_size = size;
}
EXPORT void android_crash_detail_replace_name(struct crash_detail* detail, const void* name,
                                              size_t size) {
    detail->name = name;
    detail->name_size = size;
}

EXPORT void android_reset_stack_guards(void) {}

// No library can have ELF thread-locals here: this linker does not know their
// relocations. So the static block is empty and nothing is ever dynamic.
EXPORT void __libc_get_static_tls_bounds(void** begin, void** end) {
    *begin = NULL;
    *end = NULL;
}
EXPORT void __libc_iterate_dynamic_tls(pid_t thread, void* callback, void* data) {
    (void)thread;
    (void)callback;
    (void)data;
}
EXPORT void __libc_register_dynamic_tls_listeners(void* created, void* destroyed) {
    (void)created;
    (void)destroyed;
}
EXPORT void* __tls_get_addr(void* index) {
    (void)index;
    abort();
}
__attribute__((naked)) EXPORT void __aeabi_read_tp(void) {
    __asm__("mrc p15, 0, r0, c13, c0, 3\n bx lr");
}

static pthread_key_t exit_key;
static pthread_once_t exit_once = PTHREAD_ONCE_INIT;
struct exit_callback {
    struct exit_callback* next;
    void (*run)(void);
};
static void run_exit_callbacks(void* list) {
    for (struct exit_callback* at = list; at != NULL;) {
        struct exit_callback* next = at->next;
        at->run();
        free(at);
        at = next;
    }
}
static void make_exit_key(void) { pthread_key_create(&exit_key, run_exit_callbacks); }
EXPORT void __libc_register_thread_exit_callback(void (*callback)(void)) {
    pthread_once(&exit_once, make_exit_key);
    struct exit_callback* entry = malloc(sizeof(*entry));
    if (entry != NULL) {
        entry->next = pthread_getspecific(exit_key);
        entry->run = callback;
        pthread_setspecific(exit_key, entry);
    }
}

// --- the unwinder's register calls ---------------------------------------------
// unwind.h has them inline for the ARM unwinder; libc exports them since API 30.

extern int _Unwind_VRS_Get(void* context, int bank, uint32_t number, int type, void* value);
extern int _Unwind_VRS_Set(void* context, int bank, uint32_t number, int type, void* value);

EXPORT uintptr_t _Unwind_GetGR(void* context, int number) {
    uint32_t value = 0;
    _Unwind_VRS_Get(context, 0, (uint32_t)number, 0, &value);
    return value;
}
EXPORT void _Unwind_SetGR(void* context, int number, uintptr_t value) {
    uint32_t word = value;
    _Unwind_VRS_Set(context, 0, (uint32_t)number, 0, &word);
}
EXPORT uintptr_t _Unwind_GetIP(void* context) { return _Unwind_GetGR(context, 15) & ~1u; }
EXPORT uintptr_t _Unwind_GetIPInfo(void* context, int* before) {
    *before = 0;
    return _Unwind_GetIP(context);
}
EXPORT void _Unwind_SetIP(void* context, uintptr_t value) {
    _Unwind_SetGR(context, 15, value | (_Unwind_GetGR(context, 15) & 1));
}
// ARM code has unwind tables in .ARM.exidx, not frame descriptions.
EXPORT const void* _Unwind_Find_FDE(const void* address, void* bases) {
    (void)address;
    (void)bases;
    return NULL;
}
EXPORT void* _Unwind_FindEnclosingFunction(void* address) {
    Dl_info info;
    return dladdr(address, &info) != 0 ? info.dli_saddr : NULL;
}

// --- libdl: control flow integrity ------------------------------------------------
// The checks a library brings are off, as they are on a device whose linker has
// no CFI shadow.

EXPORT size_t __cfi_shadow_size(void) { return 0; }
EXPORT void __cfi_slowpath(uint64_t type, void* target) {
    (void)type;
    (void)target;
}
EXPORT void __cfi_slowpath_diag(uint64_t type, void* target, void* data) {
    (void)type;
    (void)target;
    (void)data;
}

// --- libm: long double is double on 32-bit ARM ------------------------------------

#define COMPLEX_ALIAS(name)                          \
    extern _Complex double name(_Complex double);    \
    EXPORT _Complex long double name##l(_Complex long double value) { return name(value); }
COMPLEX_ALIAS(cacos)
COMPLEX_ALIAS(cacosh)
COMPLEX_ALIAS(casin)
COMPLEX_ALIAS(casinh)
COMPLEX_ALIAS(catan)
COMPLEX_ALIAS(catanh)
COMPLEX_ALIAS(ccos)
COMPLEX_ALIAS(ccosh)
COMPLEX_ALIAS(cexp)
COMPLEX_ALIAS(clog)
COMPLEX_ALIAS(csin)
COMPLEX_ALIAS(csinh)
COMPLEX_ALIAS(ctan)
COMPLEX_ALIAS(ctanh)
extern _Complex double cpow(_Complex double, _Complex double);
EXPORT _Complex long double cpowl(_Complex long double base, _Complex long double power) {
    return cpow(base, power);
}

// --- libz: the calls newer than the guest's zlib 1.2.8 ------------------------------
// The caller has libz.so loaded; it is not a dependency here, so a process that
// does not use it does not map it.

#define Z_OK 0
#define Z_STREAM_END 1
#define Z_NEED_DICT 2
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR (-3)
#define Z_BUF_ERROR (-5)
#define Z_VERSION_ERROR (-6)

struct z_stream_guest {
    const uint8_t* next_in;
    uint32_t avail_in;
    unsigned long total_in;
    uint8_t* next_out;
    uint32_t avail_out;
    unsigned long total_out;
    const char* msg;
    void* state;
    void* zalloc;
    void* zfree;
    void* opaque;
    int data_type;
    unsigned long adler;
    unsigned long reserved;
};

static void* zlib(const char* name) {
    static void* handle;
    void* library = __atomic_load_n(&handle, __ATOMIC_ACQUIRE);
    if (library == NULL) {
        library = dlopen("libz.so", RTLD_NOW);
        __atomic_store_n(&handle, library, __ATOMIC_RELEASE);
    }
    return library != NULL ? dlsym(library, name) : NULL;
}

typedef unsigned long (*checksum_fn)(unsigned long, const uint8_t*, uint32_t);
EXPORT unsigned long crc32_z(unsigned long value, const uint8_t* data, size_t size) {
    return ((checksum_fn)zlib("crc32"))(value, data, size);
}
EXPORT unsigned long adler32_z(unsigned long value, const uint8_t* data, size_t size) {
    return ((checksum_fn)zlib("adler32"))(value, data, size);
}

EXPORT int uncompress2(uint8_t* to, unsigned long* to_size, const uint8_t* from,
                       unsigned long* from_size) {
    int (*init)(struct z_stream_guest*, const char*, int) =
        (int (*)(struct z_stream_guest*, const char*, int))zlib("inflateInit_");
    int (*run)(struct z_stream_guest*, int) = (int (*)(struct z_stream_guest*, int))zlib("inflate");
    int (*end)(struct z_stream_guest*) = (int (*)(struct z_stream_guest*))zlib("inflateEnd");
    if (init == NULL || run == NULL || end == NULL) {
        return Z_VERSION_ERROR;
    }
    uint8_t spare;  // an empty output buffer still has to tell "too big" from "bad"
    const unsigned long room = *to_size;
    struct z_stream_guest stream;
    memset(&stream, 0, sizeof(stream));
    stream.next_in = from;
    int error = init(&stream, "1.2.8", sizeof(stream));
    if (error != Z_OK) {
        return error;
    }
    stream.avail_in = *from_size;
    stream.next_out = room != 0 ? to : &spare;
    stream.avail_out = room != 0 ? room : 1;
    do {
        error = run(&stream, 0);
    } while (error == Z_OK);
    const unsigned long produced = stream.total_out;
    *from_size = stream.total_in;
    if (room != 0) {
        *to_size = produced;
    }
    const uint32_t left = stream.avail_out;
    end(&stream);
    if (error == Z_STREAM_END) {
        return room == 0 && produced != 0 ? Z_BUF_ERROR : Z_OK;
    }
    if (error == Z_NEED_DICT || (error == Z_BUF_ERROR && left != 0)) {
        return Z_DATA_ERROR;
    }
    return error;
}

static size_t gz_transfer(const char* name, void* data, size_t size, size_t count, void* file) {
    size_t bytes;
    int (*transfer)(void*, void*, uint32_t) = (int (*)(void*, void*, uint32_t))zlib(name);
    if (transfer == NULL || size == 0 || count == 0 ||
        __builtin_mul_overflow(size, count, &bytes)) {
        return 0;
    }
    size_t done = 0;
    while (done < bytes) {
        const size_t left = bytes - done;
        const int moved =
            transfer(file, (uint8_t*)data + done, left > 0x40000000u ? 0x40000000u : left);
        if (moved <= 0) {
            break;
        }
        done += (size_t)moved;
    }
    return done / size;
}
EXPORT size_t gzfread(void* data, size_t size, size_t count, void* file) {
    return gz_transfer("gzread", data, size, count, file);
}
EXPORT size_t gzfwrite(const void* data, size_t size, size_t count, void* file) {
    return gz_transfer("gzwrite", (void*)data, size, count, file);
}

// These read the stream's internals, which this zlib keeps to itself.
EXPORT int inflateValidate(void* stream, int check) {
    (void)stream;
    (void)check;
    return Z_STREAM_ERROR;
}
EXPORT unsigned long inflateCodesUsed(void* stream) {
    (void)stream;
    return (unsigned long)-1;
}
EXPORT int deflateGetDictionary(void* stream, uint8_t* dictionary, uint32_t* length) {
    (void)stream;
    (void)dictionary;
    if (length != NULL) {
        *length = 0;
    }
    return Z_STREAM_ERROR;
}
