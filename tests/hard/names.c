/*
 * Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * names - what the guest's getaddrinfo() family answers without a network.
 *
 * bionic asks netd for names and the container has no netd, so
 * runtime/guest/net.c answers instead and must keep bionic's rules:
 *
 *   numeric.*    AI_NUMERICHOST answers an address and refuses a name.
 *                Facebook asks this way whether its server is an address; a
 *                "yes" made it look for an IP in the certificate and refuse
 *                every server ("openssl cert verify error: unspecified").
 *   service.*    a service is a number or a name from bionic's own table
 *   null.*       a null host is the wildcard with AI_PASSIVE, else loopback
 *   canonname    AI_CANONNAME fills the first entry's ai_canonname
 *   hostent.*    gethostbyname() keeps one answer per thread, and the _r form
 *                uses the caller's buffer and says when it is too small
 *
 * Each check prints "ok <name>" or "FAIL <name>"; the exit status is the number
 * of failures.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>

static int failures;

static void check(const char* name, int ok, long got) {
    if (ok) {
        printf("ok %s\n", name);
    } else {
        printf("FAIL %s (got %ld)\n", name, got);
        ++failures;
    }
}

/* The first answer as "address:port", or "" with the error in *error. */
static const char* ask(const char* node, const char* service, int flags, int family, int type,
                       int* error) {
    static char text[80];
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_flags = flags;
    hints.ai_family = family;
    hints.ai_socktype = type;
    struct addrinfo* found = NULL;
    text[0] = '\0';
    *error = getaddrinfo(node, service, &hints, &found);
    if (*error != 0) {
        return text;
    }
    char address[INET6_ADDRSTRLEN] = "?";
    int port = -1;
    if (found->ai_family == AF_INET) {
        const struct sockaddr_in* in = (const struct sockaddr_in*)found->ai_addr;
        inet_ntop(AF_INET, &in->sin_addr, address, sizeof(address));
        port = ntohs(in->sin_port);
    } else {
        const struct sockaddr_in6* in6 = (const struct sockaddr_in6*)found->ai_addr;
        inet_ntop(AF_INET6, &in6->sin6_addr, address, sizeof(address));
        port = ntohs(in6->sin6_port);
        if (in6->sin6_scope_id != 0) {
            snprintf(address + strlen(address), sizeof(address) - strlen(address), "%%%u",
                     in6->sin6_scope_id);
        }
    }
    snprintf(text, sizeof(text), "%s:%d", address, port);
    freeaddrinfo(found);
    return text;
}

static void lookups(void) {
    int error = 0;
    const char* got;

    /* The flags folly::SocketAddress sends. "localhost" resolves everywhere, so
     * a lookup that ignores the flag says yes with no network at all. */
    const int folly = AI_PASSIVE | AI_NUMERICHOST | AI_NUMERICSERV;
    got = ask("localhost", "0", folly, AF_UNSPEC, SOCK_STREAM, &error);
    check("numeric.name", error == EAI_NONAME, error);
    got = ask("192.0.2.7", "443", folly, AF_UNSPEC, SOCK_STREAM, &error);
    check("numeric.ipv4", error == 0 && strcmp(got, "192.0.2.7:443") == 0, error);
    got = ask("2001:db8::7", "443", folly, AF_UNSPEC, SOCK_STREAM, &error);
    check("numeric.ipv6", error == 0 && strcmp(got, "2001:db8::7:443") == 0, error);
    got = ask("fe80::1%1", "443", folly, AF_UNSPEC, SOCK_STREAM, &error);
    check("numeric.scope", error == 0 && strcmp(got, "fe80::1%1:443") == 0, error);
    got = ask("192.0.2.7", "443", 0, AF_INET6, SOCK_STREAM, &error);
    check("numeric.family", error != 0, error);
    got = ask("localhost", "80", 0, AF_INET, SOCK_STREAM, &error);
    check("name", error == 0 && strcmp(got, "127.0.0.1:80") == 0, error);

    got = ask("192.0.2.7", "https", 0, AF_INET, SOCK_STREAM, &error);
    check("service.name", error == 0 && strcmp(got, "192.0.2.7:443") == 0, error);
    got = ask("192.0.2.7", "https", AI_NUMERICSERV, AF_INET, SOCK_STREAM, &error);
    check("service.numeric", error == EAI_NONAME, error);
    got = ask("192.0.2.7", "no-such-service", 0, AF_INET, SOCK_STREAM, &error);
    check("service.unknown", error == EAI_SERVICE, error);
    got = ask("192.0.2.7", "70000", 0, AF_INET, SOCK_STREAM, &error);
    check("service.range", error == EAI_SERVICE, error);

    got = ask(NULL, "8080", AI_PASSIVE, AF_INET, SOCK_STREAM, &error);
    check("null.passive", error == 0 && strcmp(got, "0.0.0.0:8080") == 0, error);
    got = ask(NULL, "8080", 0, AF_INET, SOCK_STREAM, &error);
    check("null.loopback", error == 0 && strcmp(got, "127.0.0.1:8080") == 0, error);
    got = ask(NULL, "8080", 0, AF_INET6, SOCK_STREAM, &error);
    check("null.loopback6", error == 0 && strcmp(got, "::1:8080") == 0, error);
    got = ask(NULL, NULL, AI_PASSIVE, AF_INET, SOCK_STREAM, &error);
    check("null.both", error == EAI_NONAME, error);
    (void)got;

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_flags = AI_CANONNAME;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* found = NULL;
    error = getaddrinfo("192.0.2.7", NULL, &hints, &found);
    check("canonname",
          error == 0 && found->ai_canonname != NULL && strcmp(found->ai_canonname, "192.0.2.7") == 0,
          error);
    if (error == 0) {
        freeaddrinfo(found);
    }
}

static void* other_thread(void* unused) {
    (void)unused;
    return gethostbyname("192.0.2.2");
}

static void hosts(void) {
    const struct hostent* mine = gethostbyname("192.0.2.1");
    pthread_t thread;
    pthread_create(&thread, NULL, other_thread, NULL);
    pthread_join(thread, NULL);
    check("hostent.per_thread",
          mine != NULL && mine->h_length == 4 && mine->h_addr_list[0] != NULL &&
              memcmp(mine->h_addr_list[0], "\xc0\x00\x02\x01", 4) == 0 &&
              mine->h_addr_list[1] == NULL && strcmp(mine->h_name, "192.0.2.1") == 0,
          mine != NULL);

    const struct hostent* six = gethostbyname2("2001:db8::7", AF_INET6);
    check("hostent.ipv6", six != NULL && six->h_addrtype == AF_INET6 && six->h_length == 16,
          six != NULL);

    struct hostent entry;
    struct hostent* result = NULL;
    char buffer[256];
    int error = 0;
    int rc = gethostbyname_r("192.0.2.3", &entry, buffer + 1, sizeof(buffer) - 1, &result, &error);
    check("hostent.r",
          rc == 0 && result == &entry && memcmp(entry.h_addr_list[0], "\xc0\x00\x02\x03", 4) == 0 &&
              entry.h_aliases[0] == NULL,
          rc);
    result = &entry;
    rc = gethostbyname_r("192.0.2.3", &entry, buffer, 8, &result, &error);
    check("hostent.small", rc == ERANGE && result == NULL, rc);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    lookups();
    hosts();
    printf("%s names: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures;
}
