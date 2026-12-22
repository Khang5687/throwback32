// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// The fake phone's /system/bin/app_process64 (../fakeenv-test.sh), so that tb32_slot has a zygote to run.
//
// Second zygote (arguments as tb32_slot gives them): writes what it was given to /data/zygote.report, maps the
// bridge, then listens and answers --query-abi-list as ZygoteConnection does. /data/zygote_mode changes that:
// exit (ends at once), hang (never listens), nobridge, dies (answers, then ends after 300 ms).
// zygote64 (argument "primary"): only waits to be killed.
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

extern char** environ;

static void report(int argc, char** argv) {
    // Read the descriptor table before opening the report, which would be in it.
    char fds[1024] = "";
    DIR* dir = opendir("/proc/self/fd");
    for (struct dirent* e; dir != NULL && (e = readdir(dir)) != NULL;) {
        if (e->d_name[0] == '.' || atoi(e->d_name) == dirfd(dir)) continue;
        char path[300];
        char target[128];
        snprintf(path, sizeof(path), "/proc/self/fd/%s", e->d_name);
        ssize_t n = readlink(path, target, sizeof(target) - 1);
        target[n > 0 ? n : 0] = 0;
        target[strcspn(target, "[")] = 0;  // no socket numbers
        size_t used = strlen(fds);
        snprintf(fds + used, sizeof(fds) - used, " %s=%s", e->d_name, target);
    }
    closedir(dir);
    FILE* f = fopen("/data/zygote.report.new", "w");
    fprintf(f, "args:");
    for (int i = 0; i < argc; ++i) fprintf(f, " %s", argv[i]);
    fprintf(f, "\nfds:%s\n", fds);
    for (char** e = environ; *e != NULL; ++e) fprintf(f, "env: %s\n", *e);
    mode_t mask = umask(077);
    fprintf(f, "group leader: %d session leader: %d umask: %03o\n", getpgid(0) == getpid(), getsid(0) == getpid(), mask);
    fclose(f);
    rename("/data/zygote.report.new", "/data/zygote.report");
}

static void answer(int client) {
    char text[256];
    ssize_t n = read(client, text, sizeof(text) - 1);
    text[n > 0 ? n : 0] = 0;
    if (strstr(text, "--query-abi-list") != NULL) {
        const char list[] = "armeabi-v7a,armeabi";
        uint32_t size = htonl(sizeof(list) - 1);
        if (write(client, &size, 4) != 4 || write(client, list, sizeof(list) - 1) < 0) _exit(9);
    }
    close(client);
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "primary") == 0) {
        for (;;) pause();
    }
    char mode[32] = "";
    FILE* f = fopen("/data/zygote_mode", "r");
    if (f != NULL) {
        if (fscanf(f, "%31s", mode) != 1) mode[0] = 0;
        fclose(f);
    }
    f = fopen("/data/zygote.starts", "a");
    fprintf(f, "start\n");
    fclose(f);
    report(argc, argv);
    if (strcmp(mode, "exit") == 0) return 7;
    if (strcmp(mode, "hang") == 0) {
        for (;;) pause();
    }
    if (strcmp(mode, "nobridge") != 0) {
        int fd = open("/system/lib64/libtb32nb.so", O_RDONLY);
        if (fd < 0 || mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED) return 8;
        close(fd);
    }
    // One "app" child in the zygote's group.
    if (fork() == 0) {
        for (;;) pause();
    }
    const char* name = getenv("ANDROID_SOCKET_zygote_secondary");
    int server = name != NULL ? atoi(name) : -1;
    if (listen(server, 8) != 0) return 9;
    if (strcmp(mode, "dies") == 0) {
        answer(accept(server, NULL, NULL));
        usleep(300000);
        return 7;
    }
    for (;;) answer(accept(server, NULL, NULL));
}
