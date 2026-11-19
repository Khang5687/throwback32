// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Temporary files and file times, the way libjpeg's backing store and a
// download cache use them: $TMPDIR names a directory the guest can write,
// tmpfile() hands back a working stream there (Android 7's libc only tried
// /data/local/tmp and /tmp), and utime/futimens set a file's modification
// time (utimensat, which the container did not answer). Exit status: the
// failure count.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

static int failures;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    if (!ok) failures++;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char detail[300];

    const char* tmpdir = getenv("TMPDIR");
    struct stat st;
    int rc = tmpdir != NULL ? stat(tmpdir, &st) : -1;
    snprintf(detail, sizeof(detail), "[TMPDIR=%s stat -> %d]", tmpdir ? tmpdir : "(unset)", rc);
    check("tmpdir.is_directory", rc == 0 && S_ISDIR(st.st_mode), detail);

    FILE* file = tmpfile();
    snprintf(detail, sizeof(detail), "[tmpfile -> %p errno=%d]", (void*)file, file ? 0 : errno);
    check("tmpfile.opens", file != NULL, detail);
    if (file != NULL) {
        const char text[] = "backing store";
        char back[sizeof(text)] = {0};
        const size_t wrote = fwrite(text, 1, sizeof(text), file);
        rewind(file);
        const size_t read_back = fread(back, 1, sizeof(back), file);
        snprintf(detail, sizeof(detail), "[wrote=%zu read=%zu]", wrote, read_back);
        check("tmpfile.round_trip",
              wrote == sizeof(text) && read_back == sizeof(text) && memcmp(text, back, sizeof(text)) == 0,
              detail);
        fclose(file);
    }

    mkdir("/data/data/tb32.tmpfile", 0700);
    mkdir("/data/data/tb32.tmpfile/files", 0700);
    const char* path = "/data/data/tb32.tmpfile/files/stamp";
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    snprintf(detail, sizeof(detail), "[open -> %d errno=%d]", fd, fd < 0 ? errno : 0);
    check("stamp.create", fd >= 0, detail);

    const struct utimbuf times = {.actime = 1000000000, .modtime = 1234567890};
    rc = utime(path, &times);
    const int utime_errno = rc ? errno : 0;
    const int stat_rc = stat(path, &st);
    snprintf(detail, sizeof(detail), "[utime -> %d errno=%d mtime=%ld]", rc, utime_errno,
             stat_rc == 0 ? (long)st.st_mtime : -1L);
    check("utime.sets_mtime", rc == 0 && stat_rc == 0 && st.st_mtime == 1234567890, detail);

    if (fd >= 0) {
        const struct timespec fd_times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                             {.tv_sec = 1300000000, .tv_nsec = 0}};
        rc = futimens(fd, fd_times);
        const int futimens_errno = rc ? errno : 0;
        const int fstat_rc = fstat(fd, &st);
        snprintf(detail, sizeof(detail), "[futimens -> %d errno=%d mtime=%ld atime=%ld]", rc,
                 futimens_errno, fstat_rc == 0 ? (long)st.st_mtime : -1L,
                 fstat_rc == 0 ? (long)st.st_atime : -1L);
        check("futimens.sets_mtime_keeps_atime",
              rc == 0 && fstat_rc == 0 && st.st_mtime == 1300000000 && st.st_atime == 1000000000,
              detail);
        close(fd);
    }
    unlink(path);

    printf("%s tmpfile: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures;
}
