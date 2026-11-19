// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A filesystem-named AF_UNIX socket in the guest's own data tree, with a name
// longer than sun_path (cut at 107 bytes, as Opera Mini's snprintf does for
// its turboproxy socket): it binds, listens, connects, reports its guest name,
// refuses a second bind while it listens, and binds again after the listener
// closed without anyone unlinking the node. Exit status: the failure count.
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int failures;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    if (!ok) failures++;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char dir[160];
    snprintf(dir, sizeof(dir), "/data/data/tb32.sock/files/%s",
             "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd");
    mkdir("/data/data/tb32.sock/files", 0700);
    mkdir(dir, 0700);
    char full[200];
    snprintf(full, sizeof(full), "%s/turboproxy", dir);

    struct sockaddr_un address;
    memset(&address, 0, sizeof(address));
    address.sun_family = AF_UNIX;
    snprintf(address.sun_path, sizeof(address.sun_path), "%s", full);
    char detail[300];

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    int rc = bind(listener, (struct sockaddr*)&address, sizeof(address));
    snprintf(detail, sizeof(detail), "[bind -> %d errno=%d, name %zu bytes]", rc, rc ? errno : 0,
             strlen(address.sun_path));
    check("sock.bind_long_name", rc == 0, detail);
    rc = listen(listener, 4);
    check("sock.listen", rc == 0, "");

    int client = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = connect(client, (struct sockaddr*)&address, sizeof(address));
    snprintf(detail, sizeof(detail), "[connect -> %d errno=%d]", rc, rc ? errno : 0);
    check("sock.connect", rc == 0, detail);
    int server = accept(listener, NULL, NULL);
    char byte = 'x', got = 0;
    write(client, &byte, 1);
    read(server, &got, 1);
    check("sock.roundtrip", server >= 0 && got == 'x', "");

    struct sockaddr_un local;
    socklen_t local_length = sizeof(local);
    memset(&local, 0, sizeof(local));
    rc = getsockname(listener, (struct sockaddr*)&local, &local_length);
    snprintf(detail, sizeof(detail), "[%s]", local.sun_path);
    check("sock.getsockname_guest_name",
          rc == 0 && strcmp(local.sun_path, address.sun_path) == 0, detail);

    int second = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = bind(second, (struct sockaddr*)&address, sizeof(address));
    snprintf(detail, sizeof(detail), "[bind -> %d errno=%d]", rc, rc ? errno : 0);
    check("sock.bind_in_use", rc == -1 && errno == EADDRINUSE, detail);
    close(second);

    close(server);
    close(client);
    close(listener);
    int again = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = bind(again, (struct sockaddr*)&address, sizeof(address));
    snprintf(detail, sizeof(detail), "[bind -> %d errno=%d]", rc, rc ? errno : 0);
    check("sock.rebind_stale_node", rc == 0, detail);
    close(again);

    printf("SOCK DONE (%d failure(s))\n", failures);
    return failures;
}
