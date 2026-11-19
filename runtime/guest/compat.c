// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// libc entry points newer than the guest's libc.
//
// The guest's libc is Android 7's (API 24/25). Libraries built for a newer
// minimum API import functions it does not have, and a strong import that does
// not bind stops the library from loading at all (Qt 6's libQt6Core.so needs
// getentropy, nl_langinfo, pthread_getname_np and the SysV IPC calls). A weak
// import binds to null, and the caller then takes a slower or less safe path
// (getentropy, getrandom, android_fdsan_*).
//
// This library is mapped into the global symbol group before the application,
// like libthrowback32_props.so, so those imports bind here. Each function does
// what bionic does (bionic/libc/bionic/*.cpp, AOSP): the system calls go to the
// container's kernel, which answers them as a device's kernel would or fails
// them with the device kernel's error.
//
// close() is here too, because fdsan needs it: a plain close() of a descriptor
// a tag owns is an fdsan error on a device, and it must clear the tag, or the
// next owner of the same number would be reported.
//
// tmpfile() is here too, with a newer libc's $TMPDIR.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

#include <langinfo.h>

#define EXPORT __attribute__((visibility("default")))

// --- random bytes (bionic getentropy.cpp, getrandom.cpp) --------------------

#define TB32_GRND_NONBLOCK 0x0001

EXPORT ssize_t getrandom(void* buffer, size_t buffer_size, unsigned int flags) {
    return syscall(__NR_getrandom, buffer, buffer_size, flags);
}

static int getentropy_urandom(void* buffer, size_t buffer_size, int saved_errno) {
    int fd;
    do {
        fd = open("/dev/urandom", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    } while (fd == -1 && errno == EINTR);
    if (fd == -1) {
        return -1;
    }
    size_t collected = 0;
    while (collected < buffer_size) {
        const ssize_t count = read(fd, (char*)buffer + collected, buffer_size - collected);
        if (count == -1 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            close(fd);
            return -1;
        }
        collected += (size_t)count;
    }
    close(fd);
    errno = saved_errno;
    return 0;
}

EXPORT int getentropy(void* buffer, size_t buffer_size) {
    if (buffer_size > 256) {
        errno = EIO;
        return -1;
    }
    const int saved_errno = errno;
    size_t collected = 0;
    while (collected < buffer_size) {
        const ssize_t count =
            getrandom((char*)buffer + collected, buffer_size - collected, TB32_GRND_NONBLOCK);
        if (count == -1) {
            if (errno == EINTR) {
                continue;
            }
            // Not enough entropy yet, or no getrandom: /dev/urandom, as bionic.
            if (errno == EAGAIN || errno == ENOSYS || errno == EINVAL) {
                return getentropy_urandom(buffer, buffer_size, saved_errno);
            }
            return -1;
        }
        collected += (size_t)count;
    }
    errno = saved_errno;
    return 0;
}

// --- descriptors -------------------------------------------------------------

EXPORT int close_range(unsigned int first, unsigned int last, int flags) {
    return (int)syscall(__NR_close_range, first, last, flags);
}

EXPORT ssize_t copy_file_range(int fd_in, off64_t* off_in, int fd_out, off64_t* off_out,
                               size_t length, unsigned int flags) {
    return syscall(__NR_copy_file_range, fd_in, off_in, fd_out, off_out, length, flags);
}

// --- fdsan (bionic fdsan.cpp) ---------------------------------------------------

enum {
    TB32_FDSAN_DISABLED = 0,
    TB32_FDSAN_WARN_ONCE = 1,
    TB32_FDSAN_WARN_ALWAYS = 2,
    TB32_FDSAN_FATAL = 3,
};

// The owner tag of each descriptor below the limit; bionic grows its table in
// pages, and a descriptor past the end is unowned there too until it grows.
#define TB32_FDSAN_LIMIT 4096
static uint64_t fd_tags[TB32_FDSAN_LIMIT];
// A zygote-forked app starts at warn-once, which disables itself after a report.
static int fdsan_level = TB32_FDSAN_WARN_ONCE;

static uint64_t* tag_slot(int fd) {
    return fd >= 0 && fd < TB32_FDSAN_LIMIT ? &fd_tags[fd] : NULL;
}

EXPORT uint64_t android_fdsan_create_owner_tag(int type, uint64_t tag) {
    if (tag == 0) {
        return 0;
    }
    const uint64_t mask = ((uint64_t)1 << 56) - 1;
    return ((uint64_t)(uint8_t)type << 56) | (tag & mask);
}

// The type's name, as bionic's android_fdsan_get_tag_type gives it.
EXPORT const char* android_fdsan_get_tag_type(uint64_t tag) {
    static const char* const names[] = {
        "native object of unknown type", "FILE*", "DIR*", "unique_fd", "sqlite",
        "FileInputStream", "FileOutputStream", "RandomAccessFile", "ParcelFileDescriptor",
        "ART FdFile", "DatagramSocketImpl", "SocketImpl", "ZipArchive", "native_handle_t",
        "Parcel",
    };
    const unsigned type = (unsigned)(tag >> 56);
    if (type < sizeof(names) / sizeof(names[0])) {
        return names[type];
    }
    return type == 255 ? "Java object of unknown type" : "native object of unknown type";
}

EXPORT uint64_t android_fdsan_get_tag_value(uint64_t tag) {
    // The type byte comes off and the rest is sign-extended, as in bionic.
    return (uint64_t)((int64_t)(tag << 8) >> 8);
}

static const char* tag_type_name(uint64_t tag) {
    return tag == 0 ? "unowned" : android_fdsan_get_tag_type(tag);
}

typedef int (*log_print_fn)(int, const char*, const char*, ...);

static void fdsan_error(const char* format, ...) {
    const int level = __atomic_load_n(&fdsan_level, __ATOMIC_RELAXED);
    if (level == TB32_FDSAN_DISABLED) {
        return;
    }
    char message[256];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    static log_print_fn log_print;
    if (log_print == NULL) {
        log_print = (log_print_fn)dlsym(RTLD_DEFAULT, "__android_log_print");
    }
    if (log_print != NULL) {
        log_print(level == TB32_FDSAN_FATAL ? 7 /*FATAL*/ : 5 /*WARN*/, "fdsan", "%s", message);
    }
    if (level == TB32_FDSAN_FATAL) {
        abort();
    }
    if (level == TB32_FDSAN_WARN_ONCE) {
        int expected = TB32_FDSAN_WARN_ONCE;
        __atomic_compare_exchange_n(&fdsan_level, &expected, TB32_FDSAN_DISABLED, 0,
                                    __ATOMIC_RELAXED, __ATOMIC_RELAXED);
    }
}

EXPORT void android_fdsan_exchange_owner_tag(int fd, uint64_t expected_tag, uint64_t new_tag) {
    uint64_t* slot = tag_slot(fd);
    if (slot == NULL) {
        return;
    }
    uint64_t old_tag = expected_tag;
    if (!__atomic_compare_exchange_n(slot, &old_tag, new_tag, 0, __ATOMIC_SEQ_CST,
                                     __ATOMIC_SEQ_CST)) {
        if (expected_tag != 0 && old_tag != 0) {
            fdsan_error(
                "failed to exchange ownership of file descriptor: fd %d is owned by %s 0x%llx, "
                "was expected to be owned by %s 0x%llx",
                fd, tag_type_name(old_tag), (unsigned long long)android_fdsan_get_tag_value(old_tag),
                tag_type_name(expected_tag),
                (unsigned long long)android_fdsan_get_tag_value(expected_tag));
        } else if (expected_tag != 0) {
            fdsan_error(
                "failed to exchange ownership of file descriptor: fd %d is unowned, was expected "
                "to be owned by %s 0x%llx",
                fd, tag_type_name(expected_tag),
                (unsigned long long)android_fdsan_get_tag_value(expected_tag));
        } else {
            fdsan_error(
                "failed to exchange ownership of file descriptor: fd %d is owned by %s 0x%llx, "
                "was expected to be unowned",
                fd, tag_type_name(old_tag), (unsigned long long)android_fdsan_get_tag_value(old_tag));
        }
    }
}

static int raw_close(int fd) {
    const int result = (int)syscall(__NR_close, fd);
    // bionic: an interrupted close has still closed the descriptor.
    if (result == -1 && errno == EINTR) {
        return 0;
    }
    return result;
}

EXPORT int android_fdsan_close_with_tag(int fd, uint64_t expected_tag) {
    uint64_t* slot = tag_slot(fd);
    if (slot == NULL) {
        return raw_close(fd);
    }
    uint64_t tag = expected_tag;
    if (!__atomic_compare_exchange_n(slot, &tag, 0, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        if (expected_tag != 0 && tag != 0) {
            fdsan_error(
                "attempted to close file descriptor %d, expected to be owned by %s 0x%llx, "
                "actually owned by %s 0x%llx",
                fd, tag_type_name(expected_tag),
                (unsigned long long)android_fdsan_get_tag_value(expected_tag), tag_type_name(tag),
                (unsigned long long)android_fdsan_get_tag_value(tag));
        } else if (expected_tag != 0) {
            fdsan_error(
                "attempted to close file descriptor %d, expected to be owned by %s 0x%llx, "
                "actually unowned",
                fd, tag_type_name(expected_tag),
                (unsigned long long)android_fdsan_get_tag_value(expected_tag));
        } else {
            fdsan_error("attempted to close file descriptor %d, expected to be unowned, actually "
                        "owned by %s 0x%llx",
                        fd, tag_type_name(tag),
                        (unsigned long long)android_fdsan_get_tag_value(tag));
        }
        // bionic closes it anyway once the error is reported, and leaves the
        // other owner's tag in place.
    }
    const int result = raw_close(fd);
    if (expected_tag != 0 && result == -1 && errno == EBADF) {
        fdsan_error("double-close of file descriptor %d detected", fd);
    }
    return result;
}

EXPORT uint64_t android_fdsan_get_owner_tag(int fd) {
    uint64_t* slot = tag_slot(fd);
    return slot == NULL ? 0 : __atomic_load_n(slot, __ATOMIC_SEQ_CST);
}

EXPORT int android_fdsan_get_error_level(void) {
    return __atomic_load_n(&fdsan_level, __ATOMIC_RELAXED);
}

EXPORT int android_fdsan_set_error_level(int new_level) {
    return __atomic_exchange_n(&fdsan_level, new_level, __ATOMIC_RELAXED);
}

EXPORT int android_fdsan_set_error_level_from_property(int default_level) {
    // bionic reads debug.fdsan; a user build leaves it unset.
    return android_fdsan_set_error_level(default_level);
}

EXPORT int close(int fd) {
    return android_fdsan_close_with_tag(fd, 0);
}

// --- temporary files (bionic tmpfile.cpp) -------------------------------------

// Android 7's tmpfile() only tries /data/local/tmp and /tmp, which no app can
// write; a newer libc tries $TMPDIR first, and the platform sets $TMPDIR to the
// application's cache directory (ActivityThread). libjpeg's backing store
// calls tmpfile() for a large image and exits the process with "Failed to
// create temporary file" when it gets null (Angry Birds' start screen).
static FILE* tmpfile_in(const char* directory) {
    char path[4096];
    const int length = snprintf(path, sizeof(path), "%s/tmp.XXXXXXXXXX", directory);
    if (length < 0 || (size_t)length >= sizeof(path)) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    const int fd = mkstemp(path);
    if (fd == -1) {
        return NULL;
    }
    // Unlinked now, so it goes away when closed.
    unlink(path);
    struct stat status;
    if (fstat(fd, &status) == -1) {
        const int saved = errno;
        close(fd);
        errno = saved;
        return NULL;
    }
    FILE* file = fdopen(fd, "w+");
    if (file == NULL) {
        const int saved = errno;
        close(fd);
        errno = saved;
    }
    return file;
}

EXPORT FILE* tmpfile(void) {
    const char* directory = getenv("TMPDIR");
    FILE* file = tmpfile_in(directory != NULL ? directory : "/data/local/tmp");
    if (file == NULL) {
        file = tmpfile_in("/tmp");
    }
    return file;
}

EXPORT FILE* tmpfile64(void) { return tmpfile(); }

// --- threads (bionic pthread_setname_np.cpp) ----------------------------------

#define TB32_TASK_COMM_LEN 16

EXPORT int pthread_getname_np(pthread_t thread, char* buffer, size_t buffer_size) {
    if (buffer_size < TB32_TASK_COMM_LEN) {
        return ERANGE;
    }
    const int saved_errno = errno;
    int result = 0;
    if (thread == pthread_self()) {
        if (prctl(PR_GET_NAME, buffer) == -1) {
            result = errno;
        }
    } else {
        const pid_t tid = pthread_gettid_np(thread);
        if (tid == -1) {
            errno = saved_errno;
            return ESRCH;
        }
        char path[64];
        snprintf(path, sizeof(path), "/proc/self/task/%d/comm", (int)tid);
        const int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd == -1) {
            result = errno;
        } else {
            ssize_t count;
            do {
                count = read(fd, buffer, buffer_size);
            } while (count == -1 && errno == EINTR);
            if (count == -1) {
                result = errno;
            } else if (count > 0 && buffer[count - 1] == '\n') {
                buffer[count - 1] = '\0';
            } else if ((size_t)count == buffer_size) {
                result = ERANGE;
            } else {
                buffer[count] = '\0';
            }
            raw_close(fd);
        }
    }
    errno = saved_errno;
    return result;
}

// --- locale (bionic langinfo.cpp) ----------------------------------------------

EXPORT char* nl_langinfo(nl_item item) {
    const char* result = "";
    switch (item) {
    case CODESET: result = (MB_CUR_MAX == 1) ? "ASCII" : "UTF-8"; break;
    case D_T_FMT: result = "%F %T %z"; break;
    case D_FMT: result = "%F"; break;
    case T_FMT: result = "%T"; break;
    case T_FMT_AMPM: result = "%I:%M:%S %p"; break;
    case AM_STR: result = "AM"; break;
    case PM_STR: result = "PM"; break;
    case DAY_1: result = "Sunday"; break;
    case DAY_2: result = "Monday"; break;
    case DAY_3: result = "Tuesday"; break;
    case DAY_4: result = "Wednesday"; break;
    case DAY_5: result = "Thursday"; break;
    case DAY_6: result = "Friday"; break;
    case DAY_7: result = "Saturday"; break;
    case ABDAY_1: result = "Sun"; break;
    case ABDAY_2: result = "Mon"; break;
    case ABDAY_3: result = "Tue"; break;
    case ABDAY_4: result = "Wed"; break;
    case ABDAY_5: result = "Thu"; break;
    case ABDAY_6: result = "Fri"; break;
    case ABDAY_7: result = "Sat"; break;
    case MON_1: result = "January"; break;
    case MON_2: result = "February"; break;
    case MON_3: result = "March"; break;
    case MON_4: result = "April"; break;
    case MON_5: result = "May"; break;
    case MON_6: result = "June"; break;
    case MON_7: result = "July"; break;
    case MON_8: result = "August"; break;
    case MON_9: result = "September"; break;
    case MON_10: result = "October"; break;
    case MON_11: result = "November"; break;
    case MON_12: result = "December"; break;
    case ABMON_1: result = "Jan"; break;
    case ABMON_2: result = "Feb"; break;
    case ABMON_3: result = "Mar"; break;
    case ABMON_4: result = "Apr"; break;
    case ABMON_5: result = "May"; break;
    case ABMON_6: result = "Jun"; break;
    case ABMON_7: result = "Jul"; break;
    case ABMON_8: result = "Aug"; break;
    case ABMON_9: result = "Sep"; break;
    case ABMON_10: result = "Oct"; break;
    case ABMON_11: result = "Nov"; break;
    case ABMON_12: result = "Dec"; break;
    case RADIXCHAR: result = "."; break;
    case YESEXPR: result = "^[yY]"; break;
    case NOEXPR: result = "^[nN]"; break;
    default: break;  // ERA*, ALT_DIGITS, THOUSEP, CRNCYSTR: "" in the C locale
    }
    return (char*)result;
}

EXPORT char* nl_langinfo_l(nl_item item, locale_t locale) {
    (void)locale;  // bionic has only the C and C.UTF-8 data
    return nl_langinfo(item);
}

// --- SysV IPC (bionic sys_sem.cpp, sys_shm.cpp) ----------------------------------
// The 32-bit kernel wants IPC_64 on the control commands.

#define TB32_IPC_64 0x0100

EXPORT int semctl(int id, int num, int cmd, ...) {
    va_list args;
    va_start(args, cmd);
    void* argument = va_arg(args, void*);  // union semun: one word
    va_end(args);
    return (int)syscall(__NR_semctl, id, num, cmd | TB32_IPC_64, argument);
}

EXPORT int semget(key_t key, int count, int flags) {
    return (int)syscall(__NR_semget, key, count, flags);
}

EXPORT int semtimedop(int id, void* ops, size_t count, const struct timespec* timeout) {
    return (int)syscall(__NR_semtimedop, id, ops, count, timeout);
}

EXPORT int semop(int id, void* ops, size_t count) {
    return semtimedop(id, ops, count, NULL);
}

EXPORT void* shmat(int id, const void* address, int flags) {
    return (void*)syscall(__NR_shmat, id, address, flags);
}

EXPORT int shmctl(int id, int cmd, void* buffer) {
    return (int)syscall(__NR_shmctl, id, cmd | TB32_IPC_64, buffer);
}

EXPORT int shmdt(const void* address) {
    return (int)syscall(__NR_shmdt, address);
}

EXPORT int shmget(key_t key, size_t size, int flags) {
    return (int)syscall(__NR_shmget, key, size, flags);
}
