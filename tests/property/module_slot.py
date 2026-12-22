#!/usr/bin/env python3
# Throwback32 file, GPL-3.0-or-later; see LICENSE.
"""tb32_slot.c, the program that starts the second zygote as root: what it reads from /proc, the zygote's socket
and SELinux may hold anything. The file is C and its parts are static, so a small harness includes it, with its
files and sockets replaced, built with AddressSanitizer."""

import os
import re
import shutil
import struct
import subprocess
import tempfile

import module_common as prop

SOURCE = os.path.join(prop.ROOT, "module/src/launcher/tb32_slot.c")
STUBS = {
    "android/log.h": "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n"
                     "#define __android_log_print(...) ((void)0)\n",
    "sys/system_properties.h": "int __system_property_get(const char* name, char* value);\n",
}
HARNESS = r"""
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
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static char g_prop[92];
static char* g_file[4];      // environ, class index, permission number, nothing
static size_t g_size[4];
static char* g_reply;        // what the socket or the SELinux file answers
static size_t g_reply_size;
static int g_far = -1;       // the other end of it
struct Seen { size_t count, size; char text[1 << 20]; };
static struct Seen* g_seen;  // the environment the second zygote gets

int __system_property_get(const char* name, char* value) { (void)name; strcpy(value, g_prop); return 0; }

static int answered(void) {
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends) != 0) abort();
    if (write(ends[1], g_reply, g_reply_size) != (ssize_t)g_reply_size) abort();
    shutdown(ends[1], SHUT_WR);
    g_far = ends[1];
    return ends[0];
}
static int text_file(int which) {
    int fd = memfd_create("text", 0);
    if (write(fd, g_file[which], g_size[which]) != (ssize_t)g_size[which]) abort();
    lseek(fd, 0, SEEK_SET);
    return fd;
}
static int fake_open(const char* path, int flags, ...) {
    if (strstr(path, "/environ")) return text_file(0);
    if (strstr(path, "/index")) return text_file(1);
    if (strstr(path, "/perms/")) return text_file(2);
    if (strcmp(path, "/sys/fs/selinux/access") == 0) return answered();
    if (strncmp(path, "/proc/thread-self/attr/", 23) == 0 || strstr(path, "oom_score_adj")) path = "/dev/null";
    return open(path, flags & ~O_CREAT);
}
static int fake_connect(int fd, const struct sockaddr* address, socklen_t size) {
    (void)address; (void)size;
    int end = answered();
    dup2(end, fd);
    close(end);
    return 0;
}
static int fake_execve(const char* path, char* const* args, char* const* env) {
    (void)path; (void)args;
    for (; *env != NULL; ++env) {
        size_t size = strlen(*env) + 1;
        memcpy(g_seen->text + g_seen->size, *env, size);
        g_seen->size += size;
        ++g_seen->count;
    }
    _exit(0);
}
#define open fake_open
#define connect fake_connect
#define execve fake_execve
#define bind(...) 0
#define lchown(...) 0
#define chmod(...) 0
#define unlink(...) 0
#define setgroups(...) 0
#define setpriority(...) 0
#define setrlimit(...) 0
#define main slot_main
#include TB32_SLOT
#undef main

static size_t number(void) {
    unsigned n;
    if (fread(&n, 4, 1, stdin) != 1) exit(0);
    return n;
}
// A block of its own for every text, so one byte too far is caught.
static char* text(size_t* size) {
    size_t n = number();
    char* data = malloc(n + 1);
    if (fread(data, 1, n, stdin) != n) exit(0);
    data[n] = 0;
    if (size != NULL) *size = n;
    return data;
}
static void reply(const void* data, size_t size) {
    unsigned n = (unsigned)size;
    fwrite(&n, 4, 1, stdout);
    fwrite(data, 1, size, stdout);
    fflush(stdout);
}

int main(void) {
    g_seen = mmap(NULL, sizeof(*g_seen), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    signal(SIGPIPE, SIG_IGN);
    for (;;) {
        size_t what = number();
        int answer = 0;
        if (what == 'E') {
            char* value = text(NULL);
            snprintf(g_prop, sizeof(g_prop), "%s", value);
            free(value);
            g_file[0] = text(&g_size[0]);
            char* env = NULL;
            size_t size = 0;
            g_seen->count = g_seen->size = 0;
            pid_t pid = zygote64(0, 0, &env, &size);
            if (pid > 0) {
                pid_t child = fork();
                if (child == 0) become_slot(getpid(), env, size);
                int status;
                waitpid(child, &status, 0);
                if (status != 0) return 99;
            }
            free(env);
            free(g_file[0]);
            reply(&pid, 4);
            reply(g_seen->text, g_seen->size);
            continue;
        }
        if (what == 'A') {
            g_reply = text(&g_reply_size);
            answer = answers();
            reply(&answer, 4);
            close(g_far);
            free(g_reply);
            continue;
        }
        char* source = text(NULL);
        char* target = text(NULL);
        g_file[1] = text(&g_size[1]);
        g_file[2] = text(&g_size[2]);
        g_reply = text(&g_reply_size);
        g_far = -1;
        answer = selinux_allows(source, target, "process", "transition");
        char asked[4096];
        ssize_t n = g_far < 0 ? 0 : recv(g_far, asked, sizeof(asked), MSG_DONTWAIT);
        reply(&answer, 4);
        reply(asked, n > 0 ? (size_t)n : 0);
        if (g_far >= 0) close(g_far);
        free(source); free(target); free(g_file[1]); free(g_file[2]); free(g_reply);
    }
}
"""


class Slot:
    """The harness, started again after a case that killed it."""

    def __init__(self, folder):
        for name, text in STUBS.items():
            os.makedirs(os.path.dirname(os.path.join(folder, name)), exist_ok=True)
            with open(os.path.join(folder, name), "w") as f:
                f.write(text)
        with open(os.path.join(folder, "slot.c"), "w") as f:
            f.write(HARNESS)
        self.program = os.path.join(folder, "slot")
        self.errors = os.path.join(folder, "errors")
        subprocess.run(["cc", "-O1", "-g", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I", folder, '-DTB32_SLOT="%s"' % SOURCE, "-o", self.program, os.path.join(folder, "slot.c")],
                       check=True)
        self.process = None

    def ask(self, what, *texts, replies=1):
        if self.process is None:
            self.process = subprocess.Popen([self.program], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                            stderr=open(self.errors, "wb"), env=dict(os.environ, ASAN_OPTIONS="detect_leaks=0"))
        try:
            self.process.stdin.write(struct.pack("<I", ord(what)) + b"".join(struct.pack("<I", len(t)) + t for t in texts))
            self.process.stdin.flush()
        except BrokenPipeError:
            pass
        out = []
        for _ in range(replies):
            head = self.process.stdout.read(4)
            if len(head) < 4:
                self.process.communicate()
                self.process = None
                with open(self.errors, errors="replace") as f:
                    found = re.search(r"(ERROR: AddressSanitizer: \S+|runtime error: .*)[\s\S]*?( in \w+ \S*tb32_slot\.c:\d+|\Z)", f.read())
                raise RuntimeError("the slot tool died: " + (" ".join(found.group(1, 2)) if found else "no reason"))
            out.append(self.process.stdout.read(struct.unpack("<I", head)[0]))
        return out

    def end(self):
        if self.process:
            self.process.communicate()


def entry(random):
    return random.choice([b"PATH=/system/bin", b"ANDROID_SOCKET_adbd=9", b"", b"X", b"=", b"ANDROID_SOCKET", b"\xff\xfe=\x01",
                          b"XBOOTCLASSPATH=/no", b"ANDROID_ROOT=/system", b"L=" + b"y" * random.choice([10, 4000, 13000])])


def second_environment(random):
    # The second zygote gets zygote64's environment, less its sockets, plus its own two.
    env = [entry(random) for _ in range(random.randrange(12))]
    if random.random() < 0.85:
        env.insert(random.randrange(len(env) + 1), b"ANDROID_SOCKET_zygote=27")
    if random.random() < 0.85:
        env.insert(random.randrange(len(env) + 1), b"BOOTCLASSPATH=/apex/a.jar")
    blob = b"\0".join(env) + random.choice([b"\0", b"\0", b"", b"\0\0\0"])
    if random.random() < 0.3:  # a size at which the reader's buffer grows
        edge = random.choice([12288, 16384, 28672, 32768]) + random.randrange(-2, 3)
        blob = (blob + b"\0PAD=" + b"p" * edge)[:edge]
    value = random.choice([b"4711", b"4711", b"4711", b"4711", b"", b"0", b"-5", b"x", b"9" * 9])
    pid, got = slot.ask("E", value, blob, replies=2)
    pid = struct.unpack("<i", pid)[0]
    entries = blob.split(b"\0")
    ready = value[:1] in (b"4", b"9") and all(any(e.startswith(n) for e in entries)
                                              for n in (b"ANDROID_SOCKET_zygote=", b"BOOTCLASSPATH="))
    if (pid > 0) != ready:
        return "zygote64 %r with %d entries: pid %d" % (value, len(entries), pid)
    want = [e for e in entries if e and not e.startswith(b"ANDROID_SOCKET_")]
    want += [b"ANDROID_SOCKET_zygote_secondary=3", b"ANDROID_SOCKET_usap_pool_secondary=4"]
    if ready and got != b"".join(e + b"\0" for e in want):
        return "%d bytes of environment gave %r" % (len(blob), got[:300])


def abi_answer(random):
    # The answer has its length in front; a zygote that dies half way or lies about it is not an answer.
    text = random.choice([b"armeabi-v7a,armeabi", b"armeabi-v7a", b"arm64-v8a", b"", b"armeabi-v7", b"\0armeabi-v7a",
                          b"x" * random.randrange(300) + b",armeabi-v7a"])
    size = random.choice([len(text)] * 6 + [len(text) + 1, max(0, len(text) - 1), 255, 256, 0xFFFFFFFF, 0x80000000])
    sent = struct.pack(">I", size) + text
    if random.random() < 0.2:
        sent = sent[:random.randrange(len(sent) + 1)]
    got = struct.unpack("<i", slot.ask("A", sent)[0])[0]
    body = sent[4:4 + size]
    want = len(sent) >= 4 and size < 256 and len(body) == size and b"armeabi-v7a" in body.split(b"\0")[0]
    if got != want:
        return "answer %r: %d" % (sent[:80], got)


def ask_selinux(random, longest):
    source = b"u:r:su:s0:c" + b"1" * random.randrange(longest)
    target = b"u:r:zygote:s0"
    index = random.choice([b"2", b"97", b"65535", b"0", b"", b"x"])
    bit = random.choice([1, 2, 9, 31, 32])
    allowed = random.getrandbits(32)
    flags = random.randrange(4)
    answer = b"%x ffffffff 0 ffffffff 7 %x" % (allowed, flags)
    torn = random.random() < 0.3
    if torn:
        answer = answer[:random.randrange(len(answer))]
    got, asked = slot.ask("S", source, target, index, b"%d" % bit, answer, replies=2)
    got = struct.unpack("<i", got)[0]
    if index in (b"0", b"", b"x"):
        want = -1
    else:
        question = b"%s %s %s ffffffff" % (source, target, index)
        if asked not in (b"", question) or not asked and len(question) < 500:
            return "asked %r, not %r" % (asked[-80:], question[-80:])
        want = int(bool(allowed >> (bit - 1) & 1 or flags & 1)) if asked else -1
    if got not in ((-1, 0, 1) if torn else (want,)):
        return "permission %d of %r: %d, not %d" % (bit, answer, got, want)


folder = tempfile.mkdtemp(prefix="tb32-slot-")
try:
    slot = Slot(folder)
    prop.check("slot: the second zygote's environment", 400, second_environment)
    prop.check("slot: the zygote's ABI answer", 2000, abi_answer)
    prop.check("slot: an SELinux answer", 1000, lambda random: ask_selinux(random, 200))
    prop.check("slot: a long SELinux context", 200, lambda random: ask_selinux(random, 900))
    slot.end()
finally:
    shutil.rmtree(folder)
prop.finish()
