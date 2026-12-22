// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// System calls of the 32-bit ARM table that games and apps reach by their raw
// number (their own libc, an engine's syscall(), a runtime's assembly), each
// checked by what it does, not only by its return value. Among them the numbers
// that once ran the wrong call: 351 is eventfd and 352 fallocate, the timerfd
// calls are 353 and 354. The same program is the native reference. Exit
// status: the failure count.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

// By number, so that a header cannot hide a wrong one.
enum {
    NR_exit = 1,
    NR_link = 9,
    NR_setuid32 = 213,
    NR_times = 43,
    NR_setsid = 66,
    NR_symlink = 83,
    NR_mlock = 150,
    NR_munlock = 151,
    NR_sched_getparam = 155,
    NR_getgroups32 = 205,
    NR_fchown32 = 207,
    NR_getresuid32 = 209,
    NR_fsetxattr = 228,
    NR_fgetxattr = 231,
    NR_sendfile64 = 239,
    NR_set_tid_address = 256,
    NR_clock_settime = 262,
    NR_arm_fadvise64_64 = 270,
    NR_splice = 340,
    NR_getcpu = 345,
    NR_timerfd_create = 350,
    NR_eventfd = 351,
    NR_fallocate = 352,
    NR_timerfd_settime = 353,
    NR_timerfd_gettime = 354,
    NR_preadv = 361,
    NR_pwritev = 362,
    NR_recvmmsg = 365,
    NR_sendmmsg = 374,
    NR_renameat2 = 382,
};

struct message {
    struct msghdr header;
    unsigned int length;
};

static int failures;

static void check(const char* name, int ok, long result) {
    printf("%s %s [-> %ld errno=%d]\n", ok ? "PASS" : "FAIL", name, result, ok ? 0 : errno);
    if (!ok) failures++;
}

static void timers(void) {
    const int fd = (int)syscall(NR_timerfd_create, CLOCK_MONOTONIC, 0);
    check("timerfd_create", fd >= 0, fd);
    // Long enough that some is left at the next call, also under a sanitizer.
    struct itimerspec set = {{0, 0}, {0, 500 * 1000 * 1000}};
    struct itimerspec left = {{0, 0}, {0, 0}};
    long rc = syscall(NR_timerfd_settime, fd, 0, &set, NULL);
    check("timerfd_settime", rc == 0, rc);
    rc = syscall(NR_timerfd_gettime, fd, &left);
    check("timerfd_gettime", rc == 0 && left.it_value.tv_nsec > 0 &&
                                 left.it_value.tv_nsec <= set.it_value.tv_nsec, rc);
    uint64_t fired = 0;
    rc = rc == 0 ? read(fd, &fired, sizeof(fired)) : -1;
    check("timerfd.fires", rc == 8 && fired == 1, rc);
    rc = close(fd);
    check("timerfd.close", rc == 0, rc);

    const int event = (int)syscall(NR_eventfd, 7);
    uint64_t value = 0;
    rc = event >= 0 ? read(event, &value, sizeof(value)) : -1;
    check("eventfd", rc == 8 && value == 7, rc);
    close(event);
}

static void files(void) {
    mkdir("/data/data/tb32.syscalls", 0700);
    mkdir("/data/data/tb32.syscalls/files", 0700);
    const char* path = "/data/data/tb32.syscalls/files/a";
    const char* other = "/data/data/tb32.syscalls/files/b";
    unlink(path);
    unlink(other);
    const int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    check("open", fd >= 0, fd);
    struct stat st;

    // fd, mode, then two register pairs.
    long rc = syscall(NR_fallocate, fd, 0, 4096, 0, 8192, 0);
    fstat(fd, &st);
    check("fallocate", rc == 0 && st.st_size == 12288, rc);
    rc = syscall(NR_arm_fadvise64_64, fd, 2 /* SEQUENTIAL */, 0, 0, 0, 0);
    check("fadvise64_64", rc == 0, rc);

    char one[] = "gath";
    char two[] = "ered";
    struct iovec out[2] = {{one, 4}, {two, 4}};
    rc = syscall(NR_pwritev, fd, out, 2, 4094, 0);
    check("pwritev", rc == 8, rc);
    char first[3] = {0};
    char rest[6] = {0};
    struct iovec in[2] = {{first, 2}, {rest, 5}};
    rc = syscall(NR_preadv, fd, in, 2, 4095, 0);
    check("preadv", rc == 7 && memcmp(first, "at", 2) == 0 && memcmp(rest, "hered", 5) == 0, rc);
    struct iovec tail[2] = {{first, 2}, {rest, 5}};
    rc = syscall(NR_preadv, fd, tail, 2, 12287, 0);
    check("preadv.end_of_file", rc == 1, rc);

    int ends[2] = {-1, -1};
    rc = pipe(ends);
    int64_t offset = 4094;
    char moved[9] = {0};
    rc = syscall(NR_sendfile64, ends[1], fd, &offset, 8);
    const long got = rc == 8 ? read(ends[0], moved, 8) : -1;
    check("sendfile64", got == 8 && offset == 4102 && memcmp(moved, "gathered", 8) == 0, rc);
    offset = 4094;
    memset(moved, 0, sizeof(moved));
    rc = syscall(NR_splice, fd, &offset, ends[1], NULL, 4, 0);
    const long spliced = rc == 4 ? read(ends[0], moved, 8) : -1;
    check("splice", spliced == 4 && offset == 4098 && memcmp(moved, "gath", 4) == 0, rc);
    close(ends[0]);
    close(ends[1]);

    // Its own user and group are not a change; a file system without
    // attributes answers EOPNOTSUPP.
    rc = syscall(NR_fchown32, fd, getuid(), getgid());
    check("fchown.self", rc == 0, rc);
    rc = syscall(NR_fsetxattr, fd, "user.tb32", "note", 4, 0);
    if (rc == 0) {
        char note[8] = {0};
        rc = syscall(NR_fgetxattr, fd, "user.tb32", note, sizeof(note));
        check("xattr", rc == 4 && memcmp(note, "note", 4) == 0, rc);
    } else {
        check("xattr", errno == EOPNOTSUPP || errno == EPERM || errno == EACCES, rc);
    }

    rc = syscall(NR_symlink, "a", other);
    check("symlink", rc == 0 && lstat(other, &st) == 0 && S_ISLNK(st.st_mode), rc);
    unlink(other);
    // Android's policy refuses hard links to an app; the path mapping is what
    // is checked here.
    rc = syscall(NR_link, path, other);
    check("link", (rc == 0 && stat(other, &st) == 0 && st.st_nlink == 2) ||
                      (rc != 0 && (errno == EACCES || errno == EPERM)), rc);
    if (rc != 0) close(open(other, O_WRONLY | O_CREAT, 0600));
    rc = syscall(NR_renameat2, AT_FDCWD, path, AT_FDCWD, other, 1 /* RENAME_NOREPLACE */);
    check("renameat2.noreplace", rc == -1 && (errno == EEXIST || errno == EINVAL), rc);
    rc = syscall(NR_renameat2, AT_FDCWD, path, AT_FDCWD, other, 0);
    check("renameat2", rc == 0 && access(other, F_OK) == 0, rc);
    close(fd);
    unlink(path);
    unlink(other);
}

static void sockets(void) {
    int pair[2] = {-1, -1};
    check("socketpair", socketpair(AF_UNIX, SOCK_DGRAM, 0, pair) == 0, 0);
    char text[2][8] = {"first", "second"};
    char back[3][8] = {{0}};
    struct iovec out[2] = {{text[0], 6}, {text[1], 7}};
    struct iovec in[3] = {{back[0], 8}, {back[1], 8}, {back[2], 8}};
    struct message send[2];
    struct message receive[3];
    memset(send, 0, sizeof(send));
    memset(receive, 0, sizeof(receive));
    for (int i = 0; i < 3; ++i) {
        if (i < 2) {
            send[i].header.msg_iov = &out[i];
            send[i].header.msg_iovlen = 1;
        }
        receive[i].header.msg_iov = &in[i];
        receive[i].header.msg_iovlen = 1;
    }
    long rc = syscall(NR_sendmmsg, pair[0], send, 2, 0);
    check("sendmmsg", rc == 2 && send[0].length == 6 && send[1].length == 7, rc);
    // Three asked, two there: the third must not block.
    if (rc == 2) {
        rc = syscall(NR_recvmmsg, pair[1], receive, 3, 0x10000 /* MSG_WAITFORONE */, NULL);
        check("recvmmsg", rc == 2 && receive[0].length == 6 && receive[1].length == 7 &&
                              strcmp(back[0], "first") == 0 && strcmp(back[1], "second") == 0, rc);
    }
    rc = syscall(NR_recvmmsg, pair[1], receive, 1, MSG_DONTWAIT, NULL);
    check("recvmmsg.empty", rc == -1 && errno == EAGAIN, rc);
    close(pair[0]);
    close(pair[1]);
}

static void* spin(void* clock) {
    struct timespec now = {0, 0};
    do {
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &now);
    } while (now.tv_sec == 0 && now.tv_nsec < 20 * 1000 * 1000);
    *(clockid_t*)clock = -1;
    pthread_getcpuclockid(pthread_self(), (clockid_t*)clock);
    return NULL;
}

static void process(void) {
    int priority = 0x5a5a5a5a;
    long rc = syscall(NR_sched_getparam, 0, &priority);
    check("sched_getparam", rc == 0 && priority == 0, rc);
    int policy = -1;
    struct sched_param param = {0x5a5a5a5a};
    rc = pthread_getschedparam(pthread_self(), &policy, &param);
    check("pthread_getschedparam", rc == 0 && policy == SCHED_OTHER && param.sched_priority == 0, rc);

    uint32_t groups[256];
    const long asked = syscall(NR_getgroups32, 0, NULL);
    rc = syscall(NR_getgroups32, 256, groups);
    check("getgroups32", asked >= 0 && rc == asked, rc);
    uint32_t ids[3] = {0, 0, 0};
    rc = syscall(NR_getresuid32, &ids[0], &ids[1], &ids[2]);
    check("getresuid32", rc == 0 && ids[0] == getuid() && ids[1] == getuid() && ids[2] == getuid(), rc);
    rc = syscall(NR_setuid32, getuid());
    check("setuid.self", rc == 0, rc);
    if (getuid() != 0) {
        rc = syscall(NR_setuid32, 0);
        check("setuid.root", rc == -1 && errno == EPERM, rc);
        struct timespec now = {1, 0};
        rc = syscall(NR_clock_settime, CLOCK_REALTIME, &now);
        check("clock_settime", rc == -1 && errno == EPERM, rc);
    }

    static char page[8192] __attribute__((aligned(4096)));
    rc = syscall(NR_mlock, page, 4096);
    check("mlock", rc == 0 || errno == ENOMEM || errno == EPERM, rc);
    rc = syscall(NR_munlock, page, 4096);
    check("munlock", rc == 0, rc);
    unsigned int cpu = 9999;
    unsigned int node = 9999;
    rc = syscall(NR_getcpu, &cpu, &node, NULL);
    check("getcpu", rc == 0 && cpu < 1024 && node < 1024, rc);

    clockid_t clock = 0;
    pthread_t thread;
    pthread_create(&thread, NULL, spin, &clock);
    pthread_join(thread, NULL);
    check("thread_clock.id", clock < 0, clock);
    int32_t ticks[4] = {-1, -1, -1, -1};
    errno = 0;
    rc = syscall(NR_times, ticks);
    check("times", ticks[0] >= 0 && ticks[1] >= 0 && ticks[0] + ticks[1] >= 1, rc);
    struct timespec used = {0, 0};
    pthread_getcpuclockid(pthread_self(), &clock);
    rc = clock_gettime(clock, &used);
    check("thread_clock.read", rc == 0 && (used.tv_sec != 0 || used.tv_nsec != 0), rc);
    rc = clock_gettime(12345, &used);
    check("clock.unknown", rc == -1 && errno == EINVAL, rc);
}

// The word a thread leaves cleared when it ends. bionic's detached threads take
// theirs back before they free their stack; clearing it all the same wrote a
// zero into whatever thread had been given that memory since.
static volatile int moved_word = 0x5a5a;

static void* leave_with_moved_word(void* arg) {
    (void)arg;
    syscall(NR_set_tid_address, &moved_word);
    syscall(NR_exit, 0);
    return NULL;
}

static int becomes_zero(volatile int* word) {
    for (int waited = 0; waited < 5000; ++waited) {
        if (__atomic_load_n(word, __ATOMIC_ACQUIRE) == 0) return 1;
        usleep(1000);
    }
    return 0;
}

// clone() for a thread that exits at once, on its own stack and without a TLS
// block: no C runs in it.
static __attribute__((noinline)) long clone_and_exit(unsigned flags, void* stack, volatile int* word) {
    register long r0 __asm__("r0") = (long)flags;
    register void* r1 __asm__("r1") = stack;
    register volatile int* r2 __asm__("r2") = word;
    register long r3 __asm__("r3") = 0;
    register volatile int* r4 __asm__("r4") = word;
    __asm__ volatile(
        "push {r7}\n"
        "mov r7, #120\n"
        "svc #0\n"
        "cmp r0, #0\n"
        "bne 1f\n"
        "mov r7, #1\n"
        "svc #0\n"
        "1: pop {r7}\n"
        : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4) : "cc", "memory");
    return r0;
}

static void thread_words(void) {
    pthread_t thread;
    pthread_create(&thread, NULL, leave_with_moved_word, NULL);
    const int tid = pthread_gettid_np(thread);
    check("set_tid_address.new_word", becomes_zero(&moved_word), moved_word);
    check("set_tid_address.old_word", tid > 0 && pthread_gettid_np(thread) == tid,
          pthread_gettid_np(thread));

    // The tid is stored before the thread runs, so its end is what stays.
    static char stack[16384] __attribute__((aligned(16)));
    static volatile int word;
    const unsigned flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                           CLONE_SYSVSEM | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
    int stuck = 0;
    long rc = 0;
    for (int round = 0; round < 100 && stuck == 0 && rc >= 0; ++round) {
        word = -1;
        rc = clone_and_exit(flags, stack + sizeof(stack), &word);
        stuck += rc > 0 && !becomes_zero(&word);
    }
    check("clone.tid_word", rc > 0 && stuck == 0, rc);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    timers();
    files();
    sockets();
    process();
    thread_words();
    printf("%s syscalls: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures;
}
