// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Shared file mappings the way SQLite's WAL index (the -shm file) and MMKV use
// them: MAP_SHARED of a file opened O_RDWR whose size is a page multiple. Such
// a mapping is the file's own pages, so a store through it is seen by read(),
// by a second mapping and by the file after a reopen, and a write() is seen
// through the mapping. A copy instead of the file's pages would lose the
// guest's data without any error.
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
    unlink(kPath);
    printf("SHM DONE fails=%d\n", fails);
    fflush(stdout);
    return fails != 0;
}
