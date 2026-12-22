// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// Tango test kit row H1: t32hard.c (2026-11-15), with code_replaced and
// code_flushed_by_other added.
// throwback32-run calls main(0, NULL), so it runs the default counts.
// t32hard: armv7 probe for the hardest translator cases (2026-11-15).
// Prints one "HARD <name> PASS|FAIL detail" line per check.
#define _GNU_SOURCE
#include <arm_neon.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>

static int fails;
#define R(name, ok, ...) do { printf("HARD %s %s ", name, (ok) ? "PASS" : "FAIL"); printf(__VA_ARGS__); printf("\n"); fflush(stdout); if (!(ok)) fails++; } while (0)

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void cpuinfo(void) {
  FILE *f = fopen("/proc/cpuinfo", "r");
  char line[512], feat[512] = "", proc[256] = "", arch[64] = "";
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = 0;
    if (!feat[0] && !strncmp(line, "Features", 8)) snprintf(feat, sizeof feat, "%s", line);
    if (!proc[0] && (!strncmp(line, "Processor", 9) || !strncmp(line, "model name", 10))) snprintf(proc, sizeof proc, "%s", line);
    if (!arch[0] && !strncmp(line, "CPU architecture", 16)) snprintf(arch, sizeof arch, "%s", line);
  }
  if (f) fclose(f);
  // NDK cpu-features (32-bit) looks for "neon" (or "asimd") and "vfpv3"/"vfpv4" in Features.
  int neon = strstr(feat, " neon") != NULL, vfp = strstr(feat, "vfpv3") || strstr(feat, "vfpv4");
  R("cpuinfo_features", neon && vfp, "[%s] [%s] [%s]", feat, proc, arch);
  unsigned long hw = getauxval(AT_HWCAP), hw2 = getauxval(AT_HWCAP2);
  // 32-bit HWCAP bits: VFP 1<<6, NEON 1<<12, VFPv3 1<<13, VFPv4 1<<16, IDIVA 1<<17; HWCAP2 AES 1, SHA2 1<<3, CRC32 1<<4
  int ok = (hw & (1 << 12)) && (hw & (1 << 6)) && (hw & (1 << 13));
  R("auxv_hwcap", ok, "AT_HWCAP=0x%lx AT_HWCAP2=0x%lx neon=%d vfpv4=%d idiva=%d aes=%d crc32=%d", hw, hw2,
    !!(hw & (1 << 12)), !!(hw & (1 << 16)), !!(hw & (1 << 17)), !!(hw2 & 1), !!(hw2 & (1 << 4)));
  struct utsname u; uname(&u);
  int pers = personality(0xffffffff);
  R("uname", strstr(u.machine, "arm") || strstr(u.machine, "aarch64"), "machine=%s personality=0x%x", u.machine, pers);
}

static void maps(void) {
  FILE *f = fopen("/proc/self/maps", "r");
  char line[512]; int n = 0, hi = 0, self = 0;
  while (f && fgets(line, sizeof line, f)) {
    unsigned long long a = strtoull(line, NULL, 16);
    if (a >= 0x100000000ULL) hi++;
    if (strstr(line, "t32hard")) self++;
    n++;
  }
  if (f) fclose(f);
  R("proc_self_maps", n > 0 && self > 0, "lines=%d self_lines=%d above_4G=%d", n, self, hi);
}

// --- JIT + self-modifying code ---
typedef int (*fn0)(void);

// One thread rewrites a function, flushes it and says which version is out;
// this one calls it all the time. Once a version is out, no older one may run.
static uint32_t *other_code;
static int other_version, other_stop;
static void *call_flushed(void *arg) {
  (void)arg;
  long bad = 0;
  while (!__atomic_load_n(&other_stop, __ATOMIC_ACQUIRE)) {
    int out = __atomic_load_n(&other_version, __ATOMIC_ACQUIRE);
    if (((fn0)other_code)() < out) bad++;
  }
  return (void *)bad;
}
static void flushed_by_other(void) {
  other_code = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (other_code == MAP_FAILED) { R("code_flushed_by_other", 0, "mmap RWX failed"); return; }
  other_code[0] = 0xe3000000;  // movw r0, #0
  other_code[1] = 0xe12fff1e;  // bx lr
  __builtin___clear_cache((char *)other_code, (char *)(other_code + 2));
  pthread_t caller;
  if (pthread_create(&caller, NULL, call_flushed, NULL) != 0) { R("code_flushed_by_other", 0, "no thread"); return; }
  int version = 0;
  double end = now() + 4;
  while (version < 65535 && now() < end) {
    version++;
    other_code[0] = 0xe3000000 | (version >> 12) << 16 | (version & 0xfff);
    __builtin___clear_cache((char *)other_code, (char *)(other_code + 2));
    __atomic_store_n(&other_version, version, __ATOMIC_RELEASE);
  }
  usleep(20000);
  __atomic_store_n(&other_stop, 1, __ATOMIC_RELEASE);
  void *bad;
  pthread_join(caller, &bad);
  R("code_flushed_by_other", bad == NULL, "%d versions, %ld old calls", version, (long)bad);
}
static void jit(void) {
  uint32_t *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { R("jit_rwx_mmap", 0, "mmap RWX failed"); return; }
  int bad = 0, i;
  double t0 = now();
  for (i = 0; i < 20000; i++) {
    int v = i & 0xff;
    p[0] = 0xe3a00000 | v;  // mov r0, #v
    p[1] = 0xe12fff1e;      // bx lr
    __builtin___clear_cache((char *)p, (char *)(p + 2));
    if (((fn0)p)() != v) bad++;
  }
  R("jit_arm_rewrite", bad == 0, "20000 in-place rewrites of the same 8 bytes, wrong=%d, %.0f ms", bad, (now() - t0) * 1e3);
  // Thumb-2 code at a different offset: movs r0,#v ; bx lr
  uint16_t *t = (uint16_t *)(p + 256);
  bad = 0;
  for (i = 0; i < 5000; i++) {
    int v = (i * 7) & 0xff;
    t[0] = 0x2000 | v; t[1] = 0x4770;
    __builtin___clear_cache((char *)t, (char *)(t + 2));
    if (((fn0)((uintptr_t)t | 1))() != v) bad++;
  }
  R("jit_thumb_rewrite", bad == 0, "5000 Thumb rewrites, wrong=%d", bad);
  // W^X flip like modern JITs: write as RW, flip to RX, run, flip back.
  uint32_t *q = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  bad = 0;
  for (i = 0; i < 2000; i++) {
    mprotect(q, 4096, PROT_READ | PROT_WRITE);
    q[0] = 0xe3a00000 | (i & 0xff); q[1] = 0xe12fff1e;
    mprotect(q, 4096, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)q, (char *)(q + 2));
    if (((fn0)q)() != (i & 0xff)) bad++;
  }
  R("jit_wx_flip", bad == 0, "2000 RW->RX flips, wrong=%d", bad);
  // Code that patches the next instruction it will run (no cache flush between; ARM requires a flush,
  // so we only check the flushed version from another thread view): dual-mapped memfd (JIT with separate RW/RX views).
  int fd = syscall(__NR_memfd_create, "t32jit", 0);
  if (fd >= 0 && ftruncate(fd, 4096) == 0) {
    uint32_t *rw = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    uint32_t *rx = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    bad = 0;
    for (i = 0; i < 5000; i++) {
      rw[0] = 0xe3a00000 | (i & 0xff); rw[1] = 0xe12fff1e;
      __builtin___clear_cache((char *)rx, (char *)(rx + 2));
      if (((fn0)rx)() != (i & 0xff)) bad++;
    }
    R("jit_dual_map", bad == 0, "5000 writes via RW alias, run via RX alias, wrong=%d", bad);
  } else R("jit_dual_map", 0, "memfd failed");
  // One library goes, another comes to its address: mapped from a file, so the
  // guest has nothing to flush. By munmap, by MAP_FIXED over the old one, and
  // with the old pages turned back to RW first.
  enum { PAGES = 60 };
  int lib = syscall(__NR_memfd_create, "t32lib", 0);
  uint32_t page[1024];
  bad = 0;
  for (i = 0; i < PAGES; i++) {
    page[0] = 0xe3a00000 | i; page[1] = 0xe12fff1e;
    if (write(lib, page, 4096) != 4096) bad++;
  }
  uint32_t *at = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE, lib, 0);
  for (i = 1; i < PAGES && at != MAP_FAILED; i++) {
    if (((fn0)at)() != i - 1) bad++;
    if (i % 3 == 1) munmap(at, 4096);
    if (i % 3 == 2) mprotect(at, 4096, PROT_READ | PROT_WRITE);
    if (mmap(at, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, lib, i * 4096) != at) bad++;
    if (((fn0)at)() != i) bad++;
  }
  R("code_replaced", bad == 0 && at != MAP_FAILED, "%d libraries at one address, wrong=%d", PAGES, bad);
}

// --- deliberate SIGSEGV handled and resumed (Mono/ART null checks, GC barriers) ---
static sigjmp_buf jb;
static volatile int segv_seen;
static volatile void *segv_addr;
static void on_segv(int s, siginfo_t *si, void *uc) {
  (void)s; (void)uc; segv_seen++; segv_addr = si->si_addr;
  siglongjmp(jb, 1);
}
static void *guard;
static void on_segv_fix(int s, siginfo_t *si, void *uc) {
  (void)s; (void)uc; segv_seen++;
  mprotect(guard, 4096, PROT_READ | PROT_WRITE);  // fix the fault and return: the access is retried
}
static void segv(void) {
  struct sigaction sa = {0}; sa.sa_sigaction = on_segv; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigaction(SIGSEGV, &sa, NULL);
  int ok = 0, i;
  for (i = 0; i < 1000; i++) {
    if (!sigsetjmp(jb, 1)) { volatile int *z = (int *)0x10; *z = 1; }
    else if (segv_addr == (void *)0x10) ok++;
  }
  R("segv_null_longjmp", ok == 1000, "1000 null writes caught, si_addr ok=%d", ok);
  guard = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  sa.sa_sigaction = on_segv_fix; sigaction(SIGSEGV, &sa, NULL);
  segv_seen = 0;
  volatile int *g = guard; *g = 42;
  R("segv_fix_and_resume", segv_seen == 1 && *g == 42, "handler unprotected page, store retried: seen=%d val=%d", segv_seen, *g);
  // SIGILL from an undefined instruction, caught
  struct sigaction si = {0}; si.sa_sigaction = on_segv; si.sa_flags = SA_SIGINFO | SA_NODEFER;
  sigaction(SIGILL, &si, NULL);
  int ill = 0;
  if (!sigsetjmp(jb, 1)) { __builtin_trap(); } else ill = 1;  // udf in ARM or Thumb
  R("sigill_caught", ill, "udf caught=%d", ill);
  signal(SIGSEGV, SIG_DFL); signal(SIGILL, SIG_DFL);
}

static void neon(void) {
  float a[1024], b[1024], c[1024]; int i, bad = 0;
  for (i = 0; i < 1024; i++) { a[i] = i * 0.5f; b[i] = i * 2.0f; }
  double t0 = now();
  for (int r = 0; r < 2000; r++)
    for (i = 0; i < 1024; i += 4) vst1q_f32(c + i, vmlaq_f32(vld1q_f32(a + i), vld1q_f32(b + i), vdupq_n_f32(0.25f)));
  for (i = 0; i < 1024; i++) if (c[i] != a[i] + b[i] * 0.25f) bad++;
  uint8x16_t x = vdupq_n_u8(200), y = vdupq_n_u8(100);
  uint8x16_t s = vqaddq_u8(x, y);  // saturating -> 255
  R("neon_math", bad == 0 && vgetq_lane_u8(s, 7) == 255, "vmla x2000 wrong=%d, vqadd sat=%d, %.0f ms", bad, vgetq_lane_u8(s, 7), (now() - t0) * 1e3);
}

// --- ldrex/strex + dmb soak across threads ---
static volatile int counter, flag_data, flag_ready;
static int nthreads = 8, iters = 2000000;
static void *worker(void *arg) {
  (void)arg;
  for (int i = 0; i < iters; i++) __atomic_fetch_add(&counter, 1, __ATOMIC_SEQ_CST);
  return NULL;
}
static volatile int mp_bad;
static void *producer(void *arg) {
  (void)arg;
  for (int i = 1; i <= 2000000; i++) {
    while (__atomic_load_n(&flag_ready, __ATOMIC_ACQUIRE)) ;
    flag_data = i;
    __atomic_store_n(&flag_ready, 1, __ATOMIC_RELEASE);
  }
  return NULL;
}
static void *consumer(void *arg) {
  (void)arg;
  for (int i = 1; i <= 2000000; i++) {
    while (!__atomic_load_n(&flag_ready, __ATOMIC_ACQUIRE)) ;
    if (flag_data != i) mp_bad++;
    __atomic_store_n(&flag_ready, 0, __ATOMIC_RELEASE);
  }
  return NULL;
}
static void atomics(void) {
  pthread_t t[16]; int i;
  double t0 = now();
  for (i = 0; i < nthreads; i++) pthread_create(&t[i], NULL, worker, NULL);
  for (i = 0; i < nthreads; i++) pthread_join(t[i], NULL);
  R("atomic_counter", counter == nthreads * iters, "%d threads x %d ldrex/strex adds = %d (want %d), %.0f ms", nthreads, iters, counter, nthreads * iters, (now() - t0) * 1e3);
  t0 = now();
  pthread_create(&t[0], NULL, producer, NULL); pthread_create(&t[1], NULL, consumer, NULL);
  pthread_join(t[0], NULL); pthread_join(t[1], NULL);
  R("message_passing", mp_bad == 0, "2M acquire/release handoffs, wrong data=%d, %.0f ms", mp_bad, (now() - t0) * 1e3);
}

int main(int argc, char **argv) {
  if (argc > 1) iters = atoi(argv[1]);
  printf("HARD start pid=%d\n", getpid());
  cpuinfo(); maps(); jit(); flushed_by_other(); segv(); neon(); atomics();
  printf("HARD DONE fails=%d\n", fails);
  return fails != 0;
}
