// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The second zygote on phones without OnePlus' zygote_tango service (Pixel, Samsung, Xiaomi, AOSP).
//
// There is no init service here, so service.sh starts this program as root and it does init's part: it makes the
// two sockets, starts the zygote in the zygote domain, starts it again when it dies or when zygote64 restarts, and
// gives up after a few quick failures. Nothing is written to init, a partition or zygote64.
//
//   tb32_slot run <pid file>   keep the second zygote running; returns only when it gives up. The pid file holds
//                              the zygote's pid while it answers.
//   tb32_slot trial            start it once, ask it for its ABI list, stop it again. 0 = it works on this phone.
//   tb32_slot check            is everything there that this program needs? 0 = yes. Starts nothing.
//   tb32_slot exec             second stage, already in the zygote domain; not for people.
//
// Two stages, because a zygote may only hold files its own domain opened: the first exec changes the domain
// (/system/bin/tb32_slot is labelled zygote_exec), the second stage opens /dev/null again and becomes
// tb32_app_process64 with the arguments of tb32_launcher.c.
//
// -DTB32_HOST_TEST (tools/fakeenv-test.sh): properties are files in /data/props and SELinux is left out.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef TB32_HOST_TEST
#define SOCKET_GID 0  // the sandbox maps one group
#else
#include <android/log.h>
#include <sys/system_properties.h>
#define SOCKET_GID 1000  // system: system_server connects
#endif

#ifndef __NR_pidfd_open
#define __NR_pidfd_open 434
#endif

#define TAG "tb32nb"
#define SLOT "/system/bin/tb32_slot"
#define TARGET "/system/bin/tb32_app_process64"
#define BRIDGE "libtb32nb.so"
#define ZYGOTE_DOMAIN "u:r:zygote:s0"
#define SOCKET_LABEL "u:object_r:zygote_socket:s0"
#define SOCKET_ZYGOTE "/dev/socket/zygote_secondary"
#define SOCKET_USAP "/dev/socket/usap_pool_secondary"
#define FD_ZYGOTE 3
#define FD_USAP 4

#ifdef TB32_HOST_TEST
#define SECOND 100  // a tenth of the waits
#else
#define SECOND 1000
#endif

enum {
    kAnswerMs = 30 * SECOND,  // run: this long without an answering zygote, and it gives up
    kTrialMs = 60 * SECOND,   // trial: nobody waits for it
    kPrimaryMs = 120 * SECOND,  // zygote64 gone for this long: the phone is going down
    kSettledMs = 60 * SECOND,   // a zygote that ran this long clears the count of quick deaths
    kMaxDeaths = 5,
};

// Exit codes; describe() has the words. 40 and up come from the child before it is a zygote.
enum {
    kOk = 0,
    kUsage = 2,
    kNoPrimary = 3,
    kNoAnswer = 4,
    kDies = 5,
    kNoBridge = 6,
    kMissing = 7,
    kStageSetup = 40,
    kStageSockets = 41,
    kStageDomain = 42,
    kStageExec = 43,
};

static void say(const char* format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    char when[32];
    time_t now = time(NULL);
    struct tm local;
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", localtime_r(&now, &local));
    fprintf(stderr, "%s slot: %s\n", when, text);
#ifndef TB32_HOST_TEST
    __android_log_print(ANDROID_LOG_INFO, TAG, "slot: %s", text);
#endif
}

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void sleep_ms(int ms) {
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
}

// The whole file, NUL-terminated; NULL when it cannot be read. The caller frees it.
static char* read_file(const char* path, size_t* size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    size_t used = 0;
    size_t room = 16384;
    char* data = malloc(room);
    while (data != NULL) {
        ssize_t n = read(fd, data + used, room - used - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
        if (room - used < 4096) {
            char* more = realloc(data, room * 2);
            if (more == NULL) break;
            data = more;
            room *= 2;
        }
    }
    close(fd);
    if (data == NULL) return NULL;
    data[used] = 0;
    if (size != NULL) *size = used;
    return data;
}

// One write; the /proc and SELinux files want it whole. NULL clears an attr file.
static int write_file(const char* path, const char* text) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    size_t size = text != NULL ? strlen(text) : 0;
    ssize_t n = write(fd, text, size);
    int error = errno;
    close(fd);
    errno = error;
    return n == (ssize_t)size ? 0 : -1;
}

#ifdef TB32_HOST_TEST
static void prop(const char* name, char value[92]) {
    char path[256];
    snprintf(path, sizeof(path), "/data/props/%s", name);
    char* text = read_file(path, NULL);
    snprintf(value, 92, "%.*s", text != NULL ? (int)strcspn(text, "\n") : 0, text != NULL ? text : "");
    free(text);
}
static int set_attr(const char* name, const char* context) {
    (void)name;
    (void)context;
    return 0;
}
// The fake phone says which domain the exec gave us.
static int in_zygote_domain(void) { return access("/data/wrong_domain", F_OK) != 0; }
#else
static void prop(const char* name, char value[92]) {
    value[0] = 0;
    __system_property_get(name, value);
}
// name: exec, fscreate or sockcreate; context NULL = back to the default.
static int set_attr(const char* name, const char* context) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/thread-self/attr/%s", name);
    return write_file(path, context);
}
static int in_zygote_domain(void) {
    char* domain = read_file("/proc/self/attr/current", NULL);
    int ok = domain != NULL && strcmp(domain, ZYGOTE_DOMAIN) == 0;
    free(domain);
    return ok;
}
#endif

static int pidfd_open_(pid_t pid) { return (int)syscall(__NR_pidfd_open, pid, 0); }

// Has the process of a pidfd ended (it may still wait for its parent)?
static int ended(int pidfd) {
    struct pollfd p = {pidfd, POLLIN, 0};
    return poll(&p, 1, 0) == 1;
}

static const char* env_find(const char* env, size_t size, const char* name) {
    size_t length = strlen(name);
    for (size_t at = 0; at < size; at += strlen(env + at) + 1) {
        if (strncmp(env + at, name, length) == 0) return env + at;
    }
    return NULL;
}

// zygote64's pid and environment, or 0. The environment is init's plus the exports of init.environ.rc and
// derive_classpath (BOOTCLASSPATH...): what a second zygote needs, without the root tool's own variables. It is
// complete once zygote64 has its own socket variable (before its exec the process still shows init's).
static pid_t zygote64(pid_t not_this, int timeout_ms, char** env, size_t* env_size) {
    int64_t end = now_ms() + timeout_ms;
    for (;;) {
        char value[92];
        prop("init.svc_debug_pid.zygote", value);
        pid_t pid = (pid_t)atoi(value);
        if (pid > 0 && pid != not_this) {
            char path[64];
            snprintf(path, sizeof(path), "/proc/%d/environ", pid);
            *env = read_file(path, env_size);
            if (*env != NULL && env_find(*env, *env_size, "ANDROID_SOCKET_zygote=") != NULL &&
                env_find(*env, *env_size, "BOOTCLASSPATH=") != NULL) {
                return pid;
            }
            free(*env);
        }
        *env = NULL;
        if (now_ms() >= end) return 0;
        sleep_ms(50);
    }
}

// init/util.cpp CreateSocket: a bound stream socket, 0660 root:system, labelled for the zygote. Not listening:
// ZygoteServer calls listen itself, so a connect fails until the zygote is ready, as on a stock phone.
static int make_socket(const char* path) {
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", path);
    if (set_attr("sockcreate", ZYGOTE_DOMAIN) != 0) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    set_attr("sockcreate", NULL);
    if (fd < 0) return -1;
    unlink(path);
    if (set_attr("fscreate", SOCKET_LABEL) != 0) return -1;
    int bound = bind(fd, (struct sockaddr*)&address, sizeof(address));
    set_attr("fscreate", NULL);
    if (bound != 0 || lchown(path, 0, SOCKET_GID) != 0 || chmod(path, 0660) != 0) return -1;
    return fd;
}

static void remove_sockets(void) {
    unlink(SOCKET_ZYGOTE);
    unlink(SOCKET_USAP);
}

static void close_from(int first) {
#ifdef __NR_close_range
    if (syscall(__NR_close_range, first, ~0U, 0) == 0) return;
#endif
    struct rlimit files;
    int end = getrlimit(RLIMIT_NOFILE, &files) == 0 && files.rlim_cur < 65536 ? (int)files.rlim_cur : 65536;
    for (int fd = first; fd < end; ++fd) close(fd);
}

// The forked child: what init does between fork and exec for `service zygote` (init.zygote64.rc). Never returns.
static void become_slot(pid_t primary, char* env, size_t env_size) {
    // Its own group, so that one kill ends it and its apps. Not a session: ZygoteInit calls setpgid(0, 0), which
    // a session leader may not.
    setpgid(0, 0);
    // The shell that started us ignores some signals in background jobs, and exec keeps that.
    for (int s = 1; s < NSIG; ++s) signal(s, SIG_DFL);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    for (int r = 0; r < RLIM_NLIMITS; ++r) {
        struct rlimit limit;
        if (prlimit(primary, r, NULL, &limit) == 0) setrlimit(r, &limit);
    }
    const gid_t groups[] = {3009, 1065};  // readproc, reserved_disk
    if (setgroups(2, groups) != 0) say("setgroups: %s", strerror(errno));
    if (setpriority(PRIO_PROCESS, 0, -20) != 0) say("setpriority: %s", strerror(errno));
    if (write_file("/proc/self/oom_score_adj", "-1000") != 0) say("oom_score_adj: %s", strerror(errno));
    umask(077);
    if (chdir("/") != 0) _exit(kStageSetup);

    int zygote = make_socket(SOCKET_ZYGOTE);
    int usap = zygote >= 0 ? make_socket(SOCKET_USAP) : -1;
    if (usap < 0) {
        say("cannot make the zygote sockets: %s", strerror(errno));
        _exit(kStageSetup);
    }
    // First out of the way of 3 and 4, then onto them.
    zygote = fcntl(zygote, F_DUPFD, 10);
    usap = fcntl(usap, F_DUPFD, 10);
    if (dup2(zygote, FD_ZYGOTE) < 0 || dup2(usap, FD_USAP) < 0) _exit(kStageSetup);

    size_t count = 0;
    for (size_t at = 0; at < env_size; at += strlen(env + at) + 1) ++count;
    char** list = calloc(count + 3, sizeof(char*));
    if (list == NULL) _exit(kStageSetup);
    count = 0;
    for (size_t at = 0; at < env_size; at += strlen(env + at) + 1) {
        if (env[at] != 0 && strncmp(env + at, "ANDROID_SOCKET_", 15) != 0) list[count++] = env + at;
    }
    list[count++] = (char*)"ANDROID_SOCKET_zygote_secondary=3";
    list[count++] = (char*)"ANDROID_SOCKET_usap_pool_secondary=4";

    if (set_attr("exec", ZYGOTE_DOMAIN) != 0) {
        say("cannot ask for %s: %s", ZYGOTE_DOMAIN, strerror(errno));
        _exit(kStageDomain);
    }
    int null = open("/dev/null", O_RDWR);
    if (null < 0) _exit(kStageSetup);
    for (int fd = 0; fd < 3; ++fd) dup2(null, fd);
    close_from(FD_USAP + 1);
    char* const args[] = {(char*)"tb32_slot", (char*)"exec", NULL};
    execve(SLOT, args, list);
    _exit(kStageExec);
}

// Second stage, in the zygote domain. Never a zygote in the root tool's domain: every app would inherit it.
static int second_stage(void) {
    if (!in_zygote_domain()) return kStageDomain;
    struct stat a;
    struct stat b;
    if (fstat(FD_ZYGOTE, &a) != 0 || fstat(FD_USAP, &b) != 0 || !S_ISSOCK(a.st_mode) || !S_ISSOCK(b.st_mode)) {
        return kStageSockets;
    }
    // Files of the root tool's domain would go to every app; these are ours.
    for (int fd = 0; fd < 3; ++fd) close(fd);
    for (int fd = 0; fd < 3; ++fd) {
        if (open("/dev/null", O_RDWR) != fd) return kStageSetup;
    }
    // The same arguments as tb32_launcher.c, which explains them.
    char* const args[] = {
        (char*)"tb32_app_process64",
        (char*)"-XX:NativeBridge=" BRIDGE,
        (char*)"-Xzygote",
        (char*)"/system/bin",
        (char*)"--zygote",
        (char*)"--nice-name=zygote",
        (char*)"--socket-name=zygote_secondary",
        (char*)"--abi-list=armeabi-v7a,armeabi",
        NULL,
    };
    execv(TARGET, args);
    return kStageExec;
}

static pid_t start(pid_t primary, char* env, size_t env_size) {
    pid_t child = fork();
    if (child == 0) become_slot(primary, env, env_size);
    if (child < 0) say("fork: %s", strerror(errno));
    if (child > 0) setpgid(child, child);
    return child;
}

static void describe(int status, char* text, size_t size) {
    if (WIFSIGNALED(status)) {
        snprintf(text, size, "killed by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
        return;
    }
    int code = WEXITSTATUS(status);
    const char* why = code == kStageSetup     ? "the setup before the zygote failed"
                      : code == kStageSockets ? "the sockets did not survive the change to the zygote domain (fd use?)"
                      : code == kStageDomain  ? "the exec did not give the zygote domain"
                      : code == kStageExec    ? "the zygote program could not be started"
                                              : "logcat has its reason";
    snprintf(text, size, "exit %d: %s", code, why);
}

// The zygote and every app it started.
static void stop(pid_t child) {
    if (child <= 0) return;
    kill(-child, SIGKILL);
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
    }
}

static int read_all(int fd, void* data, size_t size) {
    char* at = data;
    while (size > 0) {
        ssize_t n = read(fd, at, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        at += n;
        size -= (size_t)n;
    }
    return 0;
}

// Asks as ZygoteProcess.getAbiList does. 1 = it lists armeabi-v7a.
static int answers(void) {
    struct sockaddr_un address = {.sun_family = AF_UNIX, .sun_path = SOCKET_ZYGOTE};
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct timeval wait = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
    const char question[] = "1\n--query-abi-list\n";
    unsigned char length[4];
    char list[256] = "";
    int ok = 0;
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) == 0 &&
        write(fd, question, sizeof(question) - 1) == (ssize_t)sizeof(question) - 1 &&
        read_all(fd, length, sizeof(length)) == 0) {
        size_t size = (size_t)length[0] << 24 | (size_t)length[1] << 16 | (size_t)length[2] << 8 | length[3];
        ok = size < sizeof(list) && read_all(fd, list, size) == 0 && strstr(list, "armeabi-v7a") != NULL;
    }
    close(fd);
    return ok;
}

static int has_bridge(pid_t child) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/maps", child);
    char* maps = read_file(path, NULL);
    int found = maps != NULL && strstr(maps, BRIDGE) != NULL;
    free(maps);
    return found;
}

// Waits until the new zygote answers. kOk: it runs with our bridge. kDies: it is gone (already reaped). Else it
// still runs and has to be stopped.
static int wait_answer(pid_t child, int64_t end) {
    int64_t begin = now_ms();
    while (now_ms() < end) {
        int status;
        if (waitpid(child, &status, WNOHANG) == child) {
            char why[160];
            describe(status, why, sizeof(why));
            say("the 32-bit zygote (pid %d) ended after %d ms: %s", child, (int)(now_ms() - begin), why);
            return kDies;
        }
        if (answers()) {
            if (!has_bridge(child)) {
                say("the 32-bit zygote answers, but without %s", BRIDGE);
                return kNoBridge;
            }
            say("the 32-bit zygote (pid %d) answers after %d ms", child, (int)(now_ms() - begin));
            return kOk;
        }
        sleep_ms(50);
    }
    say("the 32-bit zygote (pid %d) does not answer after %d ms", child, (int)(now_ms() - begin));
    return kNoAnswer;
}

static void write_pid(const char* path, pid_t pid) {
    char part[256];
    snprintf(part, sizeof(part), "%s.new", path);
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    int ok = dprintf(fd, "%d\n", pid) > 0;
    close(fd);
    if (ok) rename(part, path);
}

static void own_process(void) {
    setsid();
    if (write_file("/proc/self/oom_score_adj", "-1000") != 0) say("oom_score_adj: %s", strerror(errno));
    // The root tool may have started us in a mount namespace of its own; init's is the one zygote64 uses.
    int fd = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || setns(fd, CLONE_NEWNS) != 0) say("init's mount namespace: %s", strerror(errno));
    if (fd >= 0) close(fd);
}

static int trial(void) {
    own_process();
    char* env;
    size_t env_size;
    pid_t primary = zygote64(0, kPrimaryMs, &env, &env_size);
    if (primary == 0) {
        say("trial: no zygote64 to copy the environment from");
        return kNoPrimary;
    }
    pid_t child = start(primary, env, env_size);
    int result = child > 0 ? wait_answer(child, now_ms() + kTrialMs) : kDies;
    if (result != kDies) stop(child);
    remove_sockets();
    say("trial: %s", result == kOk ? "it works" : "it does not work");
    return result;
}

static int run(const char* pid_file) {
    own_process();
    pid_t primary = 0;
    int primary_fd = -1;
    char* env = NULL;
    size_t env_size = 0;
    int deaths = 0;
    int result = kOk;
    int64_t without = now_ms();  // since when no zygote answers
    while (result == kOk) {
        unlink(pid_file);
        if (primary_fd < 0) {
            free(env);
            primary = zygote64(primary, kPrimaryMs, &env, &env_size);
            primary_fd = primary > 0 ? pidfd_open_(primary) : -1;
            if (primary_fd < 0) {
                say("no zygote64 to follow");
                result = kNoPrimary;
                break;
            }
            without = now_ms();
        }
        pid_t child = start(primary, env, env_size);
        int answer = child > 0 ? wait_answer(child, without + kAnswerMs) : kDies;
        if (answer == kOk) {
            int64_t begin = now_ms();
            write_pid(pid_file, child);
            struct pollfd ends[2] = {{pidfd_open_(child), POLLIN, 0}, {primary_fd, POLLIN, 0}};
            while (poll(ends, 2, -1) < 0 && errno == EINTR) {
            }
            close(ends[0].fd);
            int status;
            if (waitpid(child, &status, WNOHANG) == child) {
                char why[160];
                describe(status, why, sizeof(why));
                say("the 32-bit zygote (pid %d) ended: %s", child, why);
            }
            if (now_ms() - begin > kSettledMs) deaths = 0;
            without = now_ms();
        }
        // Also after its death: apps and pool processes it left behind belong to the old zygote.
        stop(child);
        if (ended(primary_fd)) {
            say("zygote64 (pid %d) is gone; following the next one", primary);
            close(primary_fd);
            primary_fd = -1;
            continue;
        }
        if (answer == kNoAnswer || answer == kNoBridge) {
            result = answer;
        } else if (++deaths >= kMaxDeaths) {
            result = kDies;
        } else {
            sleep_ms(200 * deaths);
        }
    }
    unlink(pid_file);
    remove_sockets();
    free(env);
    say("giving up (%d)", result);
    return result;
}

// --- check

#ifndef TB32_HOST_TEST
static unsigned long selinux_number(const char* path) {
    char* text = read_file(path, NULL);
    unsigned long value = text != NULL ? strtoul(text, NULL, 10) : 0;
    free(text);
    return value;
}

// 1 allowed, 0 denied, -1 unknown.
static int selinux_allows(const char* source, const char* target, const char* class, const char* permission) {
    char path[160];
    snprintf(path, sizeof(path), "/sys/fs/selinux/class/%s/index", class);
    unsigned long index = selinux_number(path);
    snprintf(path, sizeof(path), "/sys/fs/selinux/class/%s/perms/%s", class, permission);
    unsigned long bit = selinux_number(path);
    int fd = open("/sys/fs/selinux/access", O_RDWR | O_CLOEXEC);
    if (fd < 0 || index == 0 || bit == 0 || bit > 32) {
        if (fd >= 0) close(fd);
        return -1;
    }
    char text[512];
    int size = snprintf(text, sizeof(text), "%s %s %lu ffffffff", source, target, index);
    // A context can be up to a page long; one cut short would be another context.
    ssize_t n = -1;
    if (size < (int)sizeof(text) && write(fd, text, (size_t)size) == size) n = read(fd, text, sizeof(text) - 1);
    close(fd);
    if (n <= 0) return -1;
    text[n] = 0;
    unsigned allowed = 0;
    unsigned flags = 0;
    if (sscanf(text, "%x %*x %*x %*x %*u %x", &allowed, &flags) != 2) return -1;
    return (allowed >> (bit - 1) & 1) != 0 || (flags & 1) != 0;  // flags bit 0: permissive domain
}

static void check_selinux(void) {
    char* self = read_file("/proc/self/attr/current", NULL);
    if (self == NULL) return;
    const char* file = "u:object_r:zygote_exec:s0";
    const char* rows[][5] = {
        {self, ZYGOTE_DOMAIN, "process", "transition", ""},
        {ZYGOTE_DOMAIN, file, "file", "entrypoint", ""},
        {ZYGOTE_DOMAIN, file, "file", "execute_no_trans", " (sepolicy.rule adds it after the reboot)"},
        {ZYGOTE_DOMAIN, self, "fd", "use", ""},
        {"u:r:system_server:s0", ZYGOTE_DOMAIN, "unix_stream_socket", "connectto", ""},
    };
    // Said, not judged: the trial decides, and it runs under the policy of the next boot.
    for (size_t i = 0; i < sizeof(rows) / sizeof(rows[0]); ++i) {
        int allowed = selinux_allows(rows[i][0], rows[i][1], rows[i][2], rows[i][3]);
        if (allowed == 1) continue;
        say("check: SELinux %s: %s to %s, %s %s%s", allowed == 0 ? "denies" : "gives no answer on", rows[i][0], rows[i][1],
            rows[i][2], rows[i][3], rows[i][4]);
    }
    free(self);
}
#endif

static int check(void) {
    int ok = 1;
    int fd = pidfd_open_(getpid());
    if (fd < 0) {
        say("check: the kernel has no pidfd_open: %s", strerror(errno));
        ok = 0;
    } else {
        close(fd);
    }
    char* env = NULL;
    size_t env_size = 0;
    if (zygote64(0, 0, &env, &env_size) == 0) {
        say("check: init.svc_debug_pid.zygote names no running zygote64");
        ok = 0;
    }
    free(env);
#ifndef TB32_HOST_TEST
    if (write_file("/sys/fs/selinux/context", ZYGOTE_DOMAIN) != 0) {
        say("check: this SELinux policy has no %s: %s", ZYGOTE_DOMAIN, strerror(errno));
        ok = 0;
    }
    check_selinux();
#endif
    return ok ? kOk : kMissing;
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    if (strcmp(mode, "exec") == 0) {
        int code = second_stage();
#ifndef TB32_HOST_TEST
        __android_log_print(ANDROID_LOG_ERROR, TAG, "slot: second stage failed (%d): %s", code, strerror(errno));
#endif
        return code;
    }
    if (strcmp(mode, "run") == 0 && argc == 3) return run(argv[2]);
    if (strcmp(mode, "trial") == 0) return trial();
    if (strcmp(mode, "check") == 0) return check();
    fprintf(stderr, "usage: tb32_slot run <pid file> | trial | check\n");
    return kUsage;
}
