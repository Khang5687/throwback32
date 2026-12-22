// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A guest that crashes on purpose, one exported function per way to die (see
// tests/runtime/crash_record.cpp, which calls them). Each returns only when it
// did not die. crash_recover, crash_repair and crash_quit are the ends that
// must leave no crash record.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default"), noinline))
#define NOINLINE __attribute__((noinline))

static volatile int sink;

// Three frames, so the record has callers to name.
static NOINLINE void poke(volatile int* where) {
  *where = 42;
  sink++;
}
static NOINLINE void poke_deeper(volatile int* where) {
  poke(where);
  sink++;
}

EXPORT int crash_null(void) {
  poke_deeper((volatile int*)0x10);
  return ++sink;
}

EXPORT int crash_abort(void) {
  abort();
  return ++sink;
}

// The check a fortified memcpy makes, called directly: _FORTIFY_SOURCE would
// have the compiler refuse this at build time.
extern void* __memcpy_chk(void*, const void*, size_t, size_t);
EXPORT int crash_fortify(void) {
  char from[32] = "sixteen and more bytes of text";
  char to[8];
  __memcpy_chk(to, from, sizeof(from), sizeof(to));
  return sink += to[0];
}

EXPORT int crash_illegal(void) {
  __asm__ volatile("udf #0");
  return ++sink;
}

// ARM has no trapping divide: the compiler's division helper raises SIGFPE.
EXPORT int crash_divide(void) {
  raise(SIGFPE);
  return ++sink;
}

EXPORT int crash_bus(void) {
  char path[256];
  const char* folder = getenv("TMPDIR");
  snprintf(path, sizeof(path), "%s/crash-bus", folder != NULL ? folder : "/data/local/tmp");
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (fd < 0 || ftruncate(fd, 65536) != 0) {
    printf("crash_bus: %s: %s\n", path, strerror(errno));
    return 1;
  }
  volatile int* map = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  unlink(path);
  if (map == MAP_FAILED || ftruncate(fd, 0) != 0) {
    return 2;
  }
  poke_deeper(map + 1024);
  return ++sink;
}

static NOINLINE int recurse(int depth) {
  volatile char frame[256];
  if (depth < 0) {
    return 0;
  }
  frame[depth & 255] = (char)depth;
  return recurse(depth + 1) + frame[(depth + 1) & 255];
}
static void* overflow_thread(void* argument) {
  pthread_setname_np(pthread_self(), "Deep Thread");
  sink = recurse((int)(size_t)argument);
  return NULL;
}
EXPORT int crash_overflow(void) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, overflow_thread, NULL) != 0) {
    return 1;
  }
  pthread_join(thread, NULL);
  return ++sink;
}

// What Breakpad, Crashlytics and the engines do: take the signal, write their
// own file, put the previous handler back and return, so the fault happens again.
static struct sigaction before;
static void reporter(int signal, siginfo_t* info, void* context) {
  (void)info, (void)context;
  sink++;
  sigaction(signal, &before, NULL);
}
EXPORT int crash_reporter(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_sigaction = reporter;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigaction(SIGSEGV, &action, &before);
  poke_deeper((volatile int*)0x20);
  return ++sink;
}

// A handler that gives up with abort(): the fault is still the reason.
static void giving_up(int signal, siginfo_t* info, void* context) {
  (void)signal, (void)info, (void)context;
  abort();
}
EXPORT int crash_handler_abort(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_sigaction = giving_up;
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigaction(SIGSEGV, &action, NULL);
  poke_deeper((volatile int*)0x30);
  return ++sink;
}

static sigjmp_buf resume;
static void jump_out(int signal, siginfo_t* info, void* context) {
  (void)signal, (void)info, (void)context;
  siglongjmp(resume, 1);
}
static int recover(void) {
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_sigaction = jump_out;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &action, NULL);
  volatile int caught = 0;
  for (volatile int i = 0; i < 100; i++) {
    if (sigsetjmp(resume, 1) == 0) {
      poke_deeper((volatile int*)0x10);
    } else {
      caught++;
    }
  }
  return caught == 100 ? 0 : 1;
}
// It returns to the host right after the last longjmp out of the handler, with
// no system call or fault in between.
EXPORT int crash_recover(void) { return recover(); }

// The faults it recovered from are not why it dies.
EXPORT int crash_recover_abort(void) {
  if (recover() == 0) {
    abort();
  }
  return ++sink;
}

static void* page;
static void unprotect(int signal, siginfo_t* info, void* context) {
  (void)signal, (void)info, (void)context;
  mprotect(page, 4096, PROT_READ | PROT_WRITE);
}
EXPORT int crash_repair(void) {
  page = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  struct sigaction action;
  memset(&action, 0, sizeof(action));
  action.sa_sigaction = unprotect;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &action, NULL);
  poke_deeper(page);
  return *(volatile int*)page == 42 ? 0 : 1;
}

// How some games close themselves.
EXPORT int crash_quit(void) {
  kill(getpid(), SIGKILL);
  return ++sink;
}

// `tb32-arm32-crash <case>`: the same on a real 32-bit phone, to compare.
int main(int argc, char** argv) {
  static const struct {
    const char* name;
    int (*run)(void);
  } cases[] = {
      {"crash_null", crash_null},         {"crash_abort", crash_abort},
      {"crash_fortify", crash_fortify},   {"crash_illegal", crash_illegal},
      {"crash_divide", crash_divide},     {"crash_bus", crash_bus},
      {"crash_overflow", crash_overflow}, {"crash_reporter", crash_reporter},
      {"crash_handler_abort", crash_handler_abort},
      {"crash_recover_abort", crash_recover_abort},
      {"crash_recover", crash_recover},   {"crash_repair", crash_repair},
      {"crash_quit", crash_quit},
  };
  for (size_t i = 0; argc > 1 && i < sizeof(cases) / sizeof(cases[0]); i++) {
    if (strcmp(argv[1], cases[i].name) == 0) {
      return cases[i].run();
    }
  }
  return 64;
}
