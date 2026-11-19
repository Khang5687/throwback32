// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A FIFO in the guest's own data tree, made the way Realm makes its
// notification pipe next to its database: mkfifo, a second mkfifo gets EEXIST,
// stat says FIFO, two opens of the path reach the same pipe (a byte written
// through one is read through the other), unlink removes it and mkfifo makes
// it again. Exit status: the failure count.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    if (!ok) failures++;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    mkdir("/data/data/tb32.fifo", 0700);
    mkdir("/data/data/tb32.fifo/files", 0700);
    const char* path = "/data/data/tb32.fifo/files/default.realm.note";
    unlink(path);
    char detail[200];

    int rc = mkfifo(path, 0600);
    snprintf(detail, sizeof(detail), "[mkfifo -> %d errno=%d]", rc, rc ? errno : 0);
    check("fifo.make", rc == 0, detail);

    rc = mkfifo(path, 0600);
    snprintf(detail, sizeof(detail), "[mkfifo -> %d errno=%d]", rc, rc ? errno : 0);
    check("fifo.make_again_eexist", rc == -1 && errno == EEXIST, detail);

    struct stat st;
    rc = stat(path, &st);
    snprintf(detail, sizeof(detail), "[stat -> %d mode=0%o]", rc, rc == 0 ? (unsigned)st.st_mode : 0u);
    check("fifo.stat_is_fifo", rc == 0 && S_ISFIFO(st.st_mode), detail);

    int reader = open(path, O_RDWR | O_NONBLOCK);
    int writer = open(path, O_WRONLY | O_NONBLOCK);
    snprintf(detail, sizeof(detail), "[reader=%d writer=%d errno=%d]", reader, writer,
             (reader < 0 || writer < 0) ? errno : 0);
    check("fifo.open_both_ends", reader >= 0 && writer >= 0, detail);
    char byte = 'n', got = 0;
    ssize_t wrote = write(writer, &byte, 1);
    ssize_t read_back = read(reader, &got, 1);
    snprintf(detail, sizeof(detail), "[write=%zd read=%zd got=%c]", wrote, read_back, got ? got : '-');
    check("fifo.same_pipe", wrote == 1 && read_back == 1 && got == 'n', detail);
    close(writer);
    close(reader);

    rc = unlink(path);
    int gone = stat(path, &st) == -1 && errno == ENOENT;
    snprintf(detail, sizeof(detail), "[unlink -> %d]", rc);
    check("fifo.unlink", rc == 0 && gone, detail);

    rc = mkfifo(path, 0600);
    snprintf(detail, sizeof(detail), "[mkfifo -> %d errno=%d]", rc, rc ? errno : 0);
    check("fifo.make_after_unlink", rc == 0, detail);
    unlink(path);

    printf("FIFO DONE (%d failure(s))\n", failures);
    return failures;
}
