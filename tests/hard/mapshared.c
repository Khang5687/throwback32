// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Shared file mappings the way SQLite's WAL index (the -shm file) and MMKV use
// them: MAP_SHARED of a file opened O_RDWR whose size is a page multiple. Such
// a mapping is the file's own pages, so a store through it is seen by read(),
// by a second mapping and by the file after a reopen, and a write() is seen
// through the mapping. A copy instead of the file's pages would lose the
// guest's data without any error. LMDB maps far more than the file holds and
// lets the file grow under the view; a touch the file does not reach is
// SIGBUS, which the guest's own handler may answer.
//
// One "SHM <name> PASS|FAIL detail" line per check, then "SHM DONE fails=N".
// Built as a guest library for throwback32-run (entry `main`) and as an ARMv7
// executable for the platform's own translator. The file lives where an app
// keeps its own files and is removed at the end: through the runner the guest's
// working directory is "/", read-only as an app's is on a device, and every
// /data/data/<package>/ path is the container's data directory; run straight
// from a shell there is no such directory, so the shell's working one is used.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define WAL_CHUNK 32768  // SQLite maps the WAL index 32 KiB at a time

static char kPath[256];
static int fails;
#define R(name, ok, ...)                                                  \
    do {                                                                  \
        printf("SHM %s %s ", name, (ok) ? "PASS" : "FAIL");               \
        printf(__VA_ARGS__);                                              \
        printf("\n");                                                     \
        fflush(stdout);                                                   \
        if (!(ok)) fails++;                                               \
    } while (0)

static void fill(uint8_t *at, size_t size, uint32_t seed) {
    for (size_t i = 0; i < size; i++) at[i] = (uint8_t)(seed + i * 131u + (i >> 8));
}

// Index of the first byte that differs from the pattern, or size when none.
static size_t check(const uint8_t *at, size_t size, uint32_t seed) {
    for (size_t i = 0; i < size; i++) {
        if (at[i] != (uint8_t)(seed + i * 131u + (i >> 8))) return i;
    }
    return size;
}

static int reads_back(int fd, off_t offset, size_t size, uint32_t seed, size_t *bad) {
    static uint8_t buffer[2 * WAL_CHUNK];
    if (size > sizeof(buffer) || pread(fd, buffer, size, offset) != (ssize_t)size) {
        *bad = (size_t)-1;
        return 0;
    }
    *bad = check(buffer, size, seed);
    return *bad == size;
}

static void *map(int fd, size_t size, off_t offset, int prot) {
    void *at = mmap(NULL, size, prot, MAP_SHARED, fd, offset);
    return at == MAP_FAILED ? NULL : at;
}

// The WAL index: one 32 KiB chunk, then a second one mapped on its own after
// the file grows, as walIndexPage does.
static void wal_index(void) {
    unlink(kPath);
    int fd = open(kPath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0 || ftruncate(fd, WAL_CHUNK) != 0) {
        R("wal_open", 0, "open/ftruncate errno=%d", errno);
        if (fd >= 0) close(fd);
        return;
    }
    uint8_t *first = map(fd, WAL_CHUNK, 0, PROT_READ | PROT_WRITE);
    if (first == NULL) {
        R("wal_map", 0, "mmap errno=%d", errno);
        close(fd);
        return;
    }
    size_t bad;
    fill(first, WAL_CHUNK, 7);
    R("wal_store_seen_by_read", reads_back(fd, 0, WAL_CHUNK, 7, &bad), "first bad byte %zd",
      (ssize_t)bad);

    static uint8_t buffer[WAL_CHUNK];
    fill(buffer, 4096, 99);
    int wrote = pwrite(fd, buffer, 4096, 8192) == 4096;
    R("wal_write_seen_by_map", wrote && check(first + 8192, 4096, 99) == 4096,
      "pwrite=%d first bad byte %zu", wrote, check(first + 8192, 4096, 99));

    uint8_t *second_view = map(fd, WAL_CHUNK, 0, PROT_READ | PROT_WRITE);
    if (second_view != NULL) {
        second_view[100] = 0x5a;
        first[200] = 0xa5;
        R("wal_two_views_alias", first[100] == 0x5a && second_view[200] == 0xa5,
          "first[100]=0x%02x second[200]=0x%02x", first[100], second_view[200]);
        munmap(second_view, WAL_CHUNK);
    } else {
        R("wal_two_views_alias", 0, "second mmap errno=%d", errno);
    }

    if (ftruncate(fd, 2 * WAL_CHUNK) == 0) {
        uint8_t *chunk = map(fd, WAL_CHUNK, WAL_CHUNK, PROT_READ | PROT_WRITE);
        if (chunk != NULL) {
            fill(chunk, WAL_CHUNK, 21);
            R("wal_second_chunk", reads_back(fd, WAL_CHUNK, WAL_CHUNK, 21, &bad),
              "first bad byte %zd", (ssize_t)bad);
            munmap(chunk, WAL_CHUNK);
        } else {
            R("wal_second_chunk", 0, "mmap at offset %d errno=%d", WAL_CHUNK, errno);
        }
    } else {
        R("wal_second_chunk", 0, "ftruncate errno=%d", errno);
    }
    munmap(first, WAL_CHUNK);
    close(fd);
}

// MMKV: map the whole file, grow it by unmapping, extending and mapping again,
// msync, close; the data is in the file when it is opened again.
static void mmkv(void) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    unlink(kPath);
    int fd = open(kPath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)page) != 0) {
        R("mmkv_open", 0, "open/ftruncate errno=%d", errno);
        if (fd >= 0) close(fd);
        return;
    }
    uint8_t *at = map(fd, page, 0, PROT_READ | PROT_WRITE);
    if (at == NULL) {
        R("mmkv_map", 0, "mmap errno=%d", errno);
        close(fd);
        return;
    }
    fill(at, page, 3);
    munmap(at, page);
    if (ftruncate(fd, (off_t)(4 * page)) != 0) {
        R("mmkv_grow", 0, "ftruncate errno=%d", errno);
        close(fd);
        return;
    }
    at = map(fd, 4 * page, 0, PROT_READ | PROT_WRITE);
    if (at == NULL) {
        R("mmkv_grow", 0, "mmap errno=%d", errno);
        close(fd);
        return;
    }
    R("mmkv_grow_keeps_data", check(at, page, 3) == page, "first bad byte %zu",
      check(at, page, 3));
    fill(at + page, 3 * page, 11);
    int synced = msync(at, 4 * page, MS_SYNC) == 0;
    munmap(at, 4 * page);
    close(fd);

    fd = open(kPath, O_RDONLY | O_CLOEXEC);
    struct stat st;
    int sized = fd >= 0 && fstat(fd, &st) == 0 && st.st_size == (off_t)(4 * page);
    const uint8_t *again = fd >= 0 ? map(fd, 4 * page, 0, PROT_READ) : NULL;
    size_t bad_first = again ? check(again, page, 3) : 0;
    size_t bad_rest = again ? check(again + page, 3 * page, 11) : 0;
    R("mmkv_reopen", synced && sized && again && bad_first == page && bad_rest == 3 * page,
      "msync=%d size_ok=%d map=%d first bad %zu/%zu", synced, sized, again != NULL, bad_first,
      bad_rest);
    if (again) munmap((void *)again, 4 * page);
    if (fd >= 0) close(fd);
}

// An ashmem-style odd size: the mapping covers the file's last page, whose
// tail past the end reads as zero; stores before the end reach the file.
static void odd_size(void) {
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    const size_t length = 25 * page + 1000;
    const size_t mapped = 26 * page;
    unlink(kPath);
    int fd = open(kPath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)length) != 0) {
        R("odd_open", 0, "open/ftruncate errno=%d", errno);
        if (fd >= 0) close(fd);
        return;
    }
    uint8_t *at = map(fd, mapped, 0, PROT_READ | PROT_WRITE);
    if (at == NULL) {
        R("odd_map", 0, "mmap errno=%d", errno);
        close(fd);
        return;
    }
    int tail_zero = 1;
    for (size_t i = length; i < mapped; i++) tail_zero &= at[i] == 0;
    at[length - 1] = 0x77;
    uint8_t last = 0;
    int read_ok = pread(fd, &last, 1, (off_t)(length - 1)) == 1;
    R("odd_size_shared", tail_zero && read_ok && last == 0x77, "tail_zero=%d read=%d last=0x%02x",
      tail_zero, read_ok, last);
    munmap(at, mapped);
    close(fd);
}

// ---- LMDB: a view longer than the file ----

#define STEP 65536  // a page of any kernel, and more

static sigjmp_buf out_of_fault;
static volatile sig_atomic_t signal_seen, code_seen, grow_fd = -1;
static void *volatile address_seen;

// Leaves by siglongjmp, or with grow_fd set repairs the fault: the file grows
// and the access is tried again.
static void on_bus(int signal, siginfo_t *info, void *context) {
    (void)context;
    signal_seen = signal;
    code_seen = info->si_code;
    address_seen = info->si_addr;
    if (grow_fd >= 0) {
        const int fd = grow_fd;
        grow_fd = -1;
        if (ftruncate(fd, 24 * STEP) == 0) return;
    }
    siglongjmp(out_of_fault, 1);
}

// 1 when the access at `at` raised SIGBUS there, as the kernel reports it.
static int bus_at(volatile uint8_t *at, int store) {
    signal_seen = 0;
    address_seen = NULL;
    if (sigsetjmp(out_of_fault, 1) == 0) {
        if (store) {
            *at = 1;
        } else {
            (void)*at;
        }
        return 0;
    }
    return signal_seen == SIGBUS && code_seen == BUS_ADRERR && address_seen == (void *)at;
}

static void lmdb(void) {
    enum { kView = 32 * 1024 * 1024, kFile = 8192 };
    static uint8_t block[STEP];
    unlink(kPath);
    int fd = open(kPath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    fill(block, sizeof(block), 5);
    if (fd < 0 || pwrite(fd, block, kFile, 0) != kFile) {
        R("lmdb_open", 0, "open/pwrite errno=%d", errno);
        if (fd >= 0) close(fd);
        return;
    }
    uint8_t *view = map(fd, kView, 0, PROT_READ);
    uint8_t *other = map(fd, kView, 0, PROT_READ | PROT_WRITE);
    if (view == NULL || other == NULL) {
        R("lmdb_map", 0, "mmap errno=%d", errno);
        close(fd);
        return;
    }
    R("lmdb_first_read", check(view, kFile, 5) == kFile, "first bad byte %zu", check(view, kFile, 5));

    // A commit: pages by pwrite, some behind the end, then the page that names them.
    fill(block, sizeof(block), 77);
    int wrote = pwrite(fd, block, STEP, STEP) == STEP && pwrite(fd, block, 4096, 4096) == 4096;
    size_t near = check(view + 4096, 4096, 77), far = wrote ? check(view + STEP, STEP, 77) : 0;
    R("lmdb_commit_seen_by_view", wrote && near == 4096 && far == STEP, "pwrite=%d first bad byte %zu/%zu", wrote,
      near, far);
    other[STEP + 9] = 0xe1;
    uint8_t byte = 0;
    int got = pread(fd, &byte, 1, STEP + 9) == 1;
    R("lmdb_store_seen_by_all", got && byte == 0xe1 && view[STEP + 9] == 0xe1, "read=%d 0x%02x view 0x%02x", got, byte,
      view[STEP + 9]);

    struct sigaction action, before;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_bus;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &action, &before);
    int load = bus_at(view + 8 * STEP + 12, 0);
    R("lmdb_past_the_end_load", load, "signal %d code %d at %p, not %p", (int)signal_seen, (int)code_seen,
      address_seen, (void *)(view + 8 * STEP + 12));
    int store = bus_at(other + kView - 1, 1);
    R("lmdb_past_the_end_store", store, "signal %d code %d at %p, not %p", (int)signal_seen, (int)code_seen,
      address_seen, (void *)(other + kView - 1));
    struct stat st;
    int sized = fstat(fd, &st) == 0 && st.st_size == 2 * STEP;
    R("lmdb_the_file_did_not_grow", sized, "size %lld", (long long)st.st_size);

    // The handler gives the file the page: the store that faulted lands in it.
    grow_fd = fd;
    int raised = 0;
    if (sigsetjmp(out_of_fault, 1) == 0) {
        *(volatile uint8_t *)(other + 20 * STEP + 3) = 0x9c;
    } else {
        raised = 1;
    }
    byte = 0;
    got = pread(fd, &byte, 1, 20 * STEP + 3) == 1;
    R("lmdb_handler_grows_the_file", !raised && grow_fd < 0 && got && byte == 0x9c && view[20 * STEP + 3] == 0x9c,
      "left by jump %d, read=%d 0x%02x", raised, got, byte);
    // The same code again, on pages with and without a file.
    int again = 1;
    for (int i = 0; i < 24; i++) again &= bus_at(view + i * STEP, 0) == 0;
    for (int i = 24; i < 48; i++) again &= bus_at(view + i * STEP, 0) == 1;
    R("lmdb_same_code_both_ways", again, "%d", again);
    sigaction(SIGBUS, &before, NULL);

    // A part of the view goes, the rest stays the file.
    munmap(other + 4 * STEP, STEP);
    other[5 * STEP] = 0x71;
    R("lmdb_part_unmapped", view[5 * STEP] == 0x71 && view[4 * STEP] == 0, "0x%02x 0x%02x", view[5 * STEP],
      view[4 * STEP]);
    munmap(other, 4 * STEP);
    munmap(other + 5 * STEP, kView - 5 * STEP);
    munmap(view, kView);
    close(fd);

    fd = open(kPath, O_RDWR | O_CLOEXEC);
    view = fd >= 0 ? map(fd, kView, 0, PROT_READ) : NULL;
    R("lmdb_reopen", view && view[STEP + 9] == 0xe1 && view[20 * STEP + 3] == 0x9c && check(view + 4096, 4096, 77) == 4096,
      "map=%d", view != NULL);
    if (view) munmap(view, kView);

    // An empty file, mapped first and sized after.
    if (fd >= 0 && ftruncate(fd, 0) == 0) {
        uint8_t *empty = map(fd, STEP, 0, PROT_READ | PROT_WRITE);
        int grown = empty != NULL && ftruncate(fd, STEP) == 0;
        if (grown) empty[17] = 0x44;
        byte = 0;
        got = pread(fd, &byte, 1, 17) == 1;
        R("empty_file_sized_later", grown && got && byte == 0x44, "map=%d read=%d 0x%02x", empty != NULL, got, byte);
        if (empty) munmap(empty, STEP);
    }
    if (fd >= 0) close(fd);
}

// The app's cache directory when there is one, else the working directory.
static void pick_path(void) {
    static const char *const dirs[] = {"/data/data/dev.throwback32.bench/cache", "."};
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(kPath, sizeof(kPath), "%s/tb32-mapshared.dat", dirs[i]);
        const int fd = open(kPath, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0) {
            close(fd);
            return;
        }
    }
}

int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    pick_path();
    printf("SHM start pid=%d page=%ld file=%s\n", getpid(), sysconf(_SC_PAGESIZE), kPath);
    wal_index();
    mmkv();
    odd_size();
    lmdb();
    unlink(kPath);
    printf("SHM DONE fails=%d\n", fails);
    fflush(stdout);
    return fails != 0;
}
