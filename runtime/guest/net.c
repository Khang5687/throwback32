// Modified for Throwback32: android_getaddrinfofornetwork (libandroid, API 23) checks the network handle as libandroid does and answers through the same host lookup; the HLE libandroid entry calls it.
// Also: AI_NUMERICHOST never looks a name up, a service may be a name, a null host without AI_PASSIVE is loopback, AI_CANONNAME is filled, and gethostbyname2()/gethostbyname_r() answer here too.
// The guest's own libc cannot answer a name lookup on this platform: bionic
// forwards getaddrinfo() to netd over a socket, and a container has no netd.
// This library is mapped into the global symbol group before the application,
// so the application's lookups land here, and the answer comes from the host
// process -- whose resolver is the device's own.
//
// Nothing else is replaced: the trap carries the question out and the answer
// back, and addrinfo is built here with the guest's allocator so that the
// application frees what it was given.

#include <arpa/inet.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Armbat's private syscall range (see guest_kernel.cpp).
#define ARMBAT_SVC_RESOLVE (0x0f0000u + 0x101u)

#if defined(__arm__)
static long armbat_resolve(const char* name, void* buffer, unsigned long capacity) {
    register long r0 __asm__("r0") = (long)name;
    register long r1 __asm__("r1") = (long)buffer;
    register long r2 __asm__("r2") = (long)capacity;
    register long r7 __asm__("r7") = (long)ARMBAT_SVC_RESOLVE;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}
#else
static long armbat_resolve(const char* name, void* buffer, unsigned long capacity) {
    (void)name;
    (void)buffer;
    (void)capacity;
    return -1;
}
#endif

// The packed answer: a count, then one entry per address -- family, address
// length, and the address bytes padded to a word. It is a wire format, not an
// ABI the guest ever sees as a structure.
#define ARMBAT_RESULT_ENTRIES 8

static unsigned int armbat_padded(unsigned int length) {
    return (length + 3u) & ~3u;
}

void freeaddrinfo(struct addrinfo* list);

// The port in network order, from a number or from bionic's own services table.
static int armbat_port(const char* service, const struct addrinfo* settings,
                       unsigned short* port) {
    *port = 0;
    if (service == NULL) {
        return 0;
    }
    char* end = NULL;
    const long value = strtol(service, &end, 10);
    if (end != service && *end == '\0' && value >= 0) {
        if (value > 65535) {
            return EAI_SERVICE;
        }
        *port = htons((unsigned short)value);
        return 0;
    }
    if ((settings->ai_flags & AI_NUMERICSERV) != 0) {
        return EAI_NONAME;
    }
    const struct servent* known =
        getservbyname(service, settings->ai_socktype == SOCK_DGRAM ? "udp" : "tcp");
    if (known == NULL) {
        return EAI_SERVICE;
    }
    *port = (unsigned short)known->s_port;
    return 0;
}

// A numeric address, with an optional IPv6 "%scope"; 0 when `node` is a name.
static unsigned int armbat_numeric(const char* node, unsigned char bytes[16],
                                   unsigned int* scope) {
    *scope = 0;
    if (inet_pton(AF_INET, node, bytes) == 1) {
        return AF_INET;
    }
    char address[INET6_ADDRSTRLEN];
    const char* percent = strchr(node, '%');
    const size_t length = percent != NULL ? (size_t)(percent - node) : strlen(node);
    if (length >= sizeof(address)) {
        return 0;
    }
    memcpy(address, node, length);
    address[length] = '\0';
    if (inet_pton(AF_INET6, address, bytes) != 1) {
        return 0;
    }
    if (percent != NULL) {
        *scope = if_nametoindex(percent + 1);
        if (*scope == 0) {
            char* end = NULL;
            *scope = (unsigned int)strtoul(percent + 1, &end, 10);
            if (end == percent + 1 || *end != '\0') {
                return 0;
            }
        }
    }
    return AF_INET6;
}

// Adds one address at `*tail`: an entry for the kind of socket asked for, or a
// UDP and a TCP one when none was, in bionic's order. The address lies behind
// its entry in one block, as in bionic, so either library's freeaddrinfo fits.
static int armbat_add(struct addrinfo*** tail, unsigned int family, const void* bytes,
                      unsigned int scope, const struct addrinfo* settings, unsigned short port) {
    static const struct {
        int socktype;
        int protocol;
    } kinds[3] = {{SOCK_DGRAM, IPPROTO_UDP}, {SOCK_STREAM, IPPROTO_TCP}, {SOCK_RAW, 0}};
    for (int kind = 0; kind < 3; ++kind) {
        const int socktype = kinds[kind].socktype;
        const int protocol = kinds[kind].protocol;
        if (settings->ai_socktype != 0 ? settings->ai_socktype != socktype : socktype == SOCK_RAW) {
            continue;
        }
        if (settings->ai_protocol != 0 && protocol != 0 && settings->ai_protocol != protocol) {
            continue;
        }
        struct addrinfo* entry = (struct addrinfo*)calloc(
            1, sizeof(struct addrinfo) + sizeof(struct sockaddr_in6));
        if (entry == NULL) {
            return EAI_MEMORY;
        }
        entry->ai_addr = (struct sockaddr*)(entry + 1);
        if (family == AF_INET) {
            struct sockaddr_in* address = (struct sockaddr_in*)entry->ai_addr;
            address->sin_family = AF_INET;
            address->sin_port = port;
            memcpy(&address->sin_addr, bytes, 4);
            entry->ai_addrlen = sizeof(struct sockaddr_in);
        } else {
            struct sockaddr_in6* address = (struct sockaddr_in6*)entry->ai_addr;
            address->sin6_family = AF_INET6;
            address->sin6_port = port;
            memcpy(&address->sin6_addr, bytes, 16);
            address->sin6_scope_id = scope;
            entry->ai_addrlen = sizeof(struct sockaddr_in6);
        }
        entry->ai_family = (int)family;
        entry->ai_socktype = socktype;
        entry->ai_protocol = protocol != 0 ? protocol : settings->ai_protocol;
        **tail = entry;
        *tail = &entry->ai_next;
    }
    return 0;
}

// Hands `head` out, with ai_canonname on its first entry when the caller asked
// for it. The host's answer carries no alias, so it is the name asked for.
static int armbat_named(struct addrinfo* head, const char* node, const struct addrinfo* settings,
                        struct addrinfo** result) {
    if ((settings->ai_flags & AI_CANONNAME) != 0) {
        head->ai_canonname = strdup(node);
        if (head->ai_canonname == NULL) {
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
    }
    *result = head;
    return 0;
}

static int armbat_getaddrinfo(const char* node, const char* service,
                              const struct addrinfo* hints, struct addrinfo** result) {
    if (result == NULL) {
        return EAI_FAIL;
    }
    *result = NULL;

    struct addrinfo settings;
    memset(&settings, 0, sizeof(settings));
    if (hints != NULL) {
        settings = *hints;
    }
    if (settings.ai_family != AF_INET && settings.ai_family != AF_INET6) {
        settings.ai_family = AF_UNSPEC;
    }

    if (node == NULL && service == NULL) {
        return EAI_NONAME;
    }
    unsigned short port = 0;
    const int port_error = armbat_port(service, &settings, &port);
    if (port_error != 0) {
        return port_error;
    }

    // A server asks for the local wildcard address (AI_PASSIVE), not for a name:
    // there is nothing to resolve, and every port-based server in a LAN game
    // starts here. Without AI_PASSIVE a null name is this device itself.
    if (node == NULL) {
        const int passive = (settings.ai_flags & AI_PASSIVE) != 0;
        const unsigned char any4[4] = {passive ? 0 : 127, 0, 0, passive ? 0 : 1};
        const unsigned char any6[16] = {[15] = passive ? 0 : 1};
        const unsigned int families[2] = {AF_INET6, AF_INET};  // bionic's order
        struct addrinfo* head = NULL;
        struct addrinfo** tail = &head;
        for (int index = 0; index < 2; ++index) {
            const unsigned int family = families[index];
            if (settings.ai_family != AF_UNSPEC && settings.ai_family != (int)family) {
                continue;
            }
            if (armbat_add(&tail, family, family == AF_INET ? (const void*)any4 : (const void*)any6, 0,
                           &settings, port) != 0) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
        }
        if (head == NULL) {
            return EAI_NONAME;
        }
        *result = head;
        return 0;
    }

    // An address needs no lookup. AI_NUMERICHOST is how a program asks whether
    // it holds an address or a name (folly's SocketAddress, for one), so a name
    // must fail here: Facebook's certificate check took "graph.facebook.com"
    // for an address while this flag was ignored, and refused every server.
    unsigned char number[16];
    unsigned int scope = 0;
    const unsigned int numeric = armbat_numeric(node, number, &scope);
    if (numeric != 0 &&
        (settings.ai_family == AF_UNSPEC || settings.ai_family == (int)numeric)) {
        struct addrinfo* head = NULL;
        struct addrinfo** tail = &head;
        if (armbat_add(&tail, numeric, number, scope, &settings, port) != 0) {
            freeaddrinfo(head);
            return EAI_MEMORY;
        }
        if (head == NULL) {
            return EAI_BADHINTS;  // a UDP stream, say
        }
        return armbat_named(head, node, &settings, result);
    }
    if (numeric != 0 || (settings.ai_flags & AI_NUMERICHOST) != 0) {
        return EAI_NONAME;
    }

    unsigned char packed[4 + ARMBAT_RESULT_ENTRIES * (8 + 16)];
    const long length = armbat_resolve(node, packed, sizeof(packed));
    if (length < 4) {
        return EAI_NONAME;
    }
    unsigned int count = 0;
    memcpy(&count, packed, 4);

    struct addrinfo* head = NULL;
    struct addrinfo** tail = &head;
    unsigned long offset = 4;
    for (unsigned int index = 0; index < count; ++index) {
        unsigned int family = 0;
        unsigned int address_length = 0;
        if (offset + 8 > (unsigned long)length) {
            break;
        }
        memcpy(&family, packed + offset, 4);
        memcpy(&address_length, packed + offset + 4, 4);
        offset += 8;
        if (address_length > 16 || offset + address_length > (unsigned long)length) {
            break;
        }
        const int wanted = (family == AF_INET || family == AF_INET6) &&
                           (settings.ai_family == AF_UNSPEC || settings.ai_family == (int)family) &&
                           (family == AF_INET ? address_length == 4 : address_length == 16);
        if (wanted) {
            if (armbat_add(&tail, family, packed + offset, 0, &settings, port) != 0) {
                freeaddrinfo(head);
                return EAI_MEMORY;
            }
        }
        offset += armbat_padded(address_length);
    }
    if (head == NULL) {
        return EAI_NONAME;
    }
    return armbat_named(head, node, &settings, result);
}

int getaddrinfo(const char* node, const char* service, const struct addrinfo* hints,
                struct addrinfo** result) {
    return armbat_getaddrinfo(node, service, hints, result);
}

int android_getaddrinfofornet(const char* node, const char* service,
                              const struct addrinfo* hints, unsigned netid, unsigned mark,
                              struct addrinfo** result) {
    (void)netid;
    (void)mark;
    return armbat_getaddrinfo(node, service, hints, result);
}

int android_getaddrinfofornetcontext(const char* node, const char* service,
                                     const struct addrinfo* hints, const void* context,
                                     struct addrinfo** result) {
    (void)context;
    return armbat_getaddrinfo(node, service, hints, result);
}

// libandroid's android_getaddrinfofornetwork, here so the list it returns is
// built, and freed, by this library. A network handle is 0 ("unspecified") or
// the netid in the high word over 0xcafed00d; anything else is EINVAL, as in
// libandroid. The lookup itself goes out through the host's resolver like every
// other one here, so it uses the host's network choice, not this handle's.
int android_getaddrinfofornetwork(uint64_t network, const char* node, const char* service,
                                  const struct addrinfo* hints, struct addrinfo** result) {
    if (network != 0 && (uint32_t)(network & 0xffffffffu) != 0xcafed00du) {
        errno = EINVAL;
        return EAI_SYSTEM;
    }
    return android_getaddrinfofornet(node, service, hints, (unsigned)(network >> 32), 0, result);
}

void freeaddrinfo(struct addrinfo* list) {
    while (list != NULL) {
        struct addrinfo* next = list->ai_next;
        free(list->ai_canonname);
        free(list);
        list = next;
    }
}

const char* gai_strerror(int error) {
    switch (error) {
    case 0:
        return "no error";
    case EAI_AGAIN:
        return "temporary failure in name resolution";
    case EAI_BADFLAGS:
        return "invalid flags";
    case EAI_FAIL:
        return "non-recoverable failure in name resolution";
    case EAI_FAMILY:
        return "address family not supported";
    case EAI_MEMORY:
        return "out of memory";
    case EAI_NONAME:
        return "name or service not known";
    case EAI_SERVICE:
        return "service not supported";
    case EAI_SOCKTYPE:
        return "socket type not supported";
    case EAI_SYSTEM:
        return "system error";
    default:
        return "unknown error";
    }
}

// The entry points an older engine still calls. An answer is laid out in the
// caller's buffer: the address list, the addresses, then the name.
int gethostbyname2_r(const char* name, int family, struct hostent* entry, char* buffer,
                     size_t capacity, struct hostent** result, int* error) {
    *result = NULL;
    *error = HOST_NOT_FOUND;
    if (name == NULL || name[0] == '\0' || (family != AF_INET && family != AF_INET6)) {
        return 0;
    }
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* found = NULL;
    if (armbat_getaddrinfo(name, NULL, &hints, &found) != 0) {
        return 0;
    }
    size_t count = 0;
    for (const struct addrinfo* node = found; node != NULL; node = node->ai_next) {
        ++count;
    }
    const size_t size = family == AF_INET ? 4 : 16;
    const size_t name_size = strlen(name) + 1;
    const size_t skip = (0u - (uintptr_t)buffer) & (sizeof(char*) - 1);
    if (capacity < skip + (count + 1) * sizeof(char*) + count * size + name_size) {
        freeaddrinfo(found);
        *error = NETDB_INTERNAL;
        return ERANGE;
    }
    char** addresses = (char**)(buffer + skip);
    char* bytes = (char*)(addresses + count + 1);
    size_t index = 0;
    for (const struct addrinfo* node = found; node != NULL; node = node->ai_next) {
        addresses[index++] = bytes;
        memcpy(bytes,
               family == AF_INET
                   ? (const void*)&((const struct sockaddr_in*)node->ai_addr)->sin_addr
                   : (const void*)&((const struct sockaddr_in6*)node->ai_addr)->sin6_addr,
               size);
        bytes += size;
    }
    freeaddrinfo(found);
    addresses[count] = NULL;
    memcpy(bytes, name, name_size);
    entry->h_name = bytes;
    entry->h_aliases = addresses + count;
    entry->h_addrtype = family;
    entry->h_length = (int)size;
    entry->h_addr_list = addresses;
    *result = entry;
    *error = NETDB_SUCCESS;
    return 0;
}

int gethostbyname_r(const char* name, struct hostent* entry, char* buffer, size_t capacity,
                    struct hostent** result, int* error) {
    return gethostbyname2_r(name, AF_INET, entry, buffer, capacity, result, error);
}

// The two without a buffer keep one answer per thread, as bionic does: an engine
// looks names up from several threads at once.
struct armbat_host {
    struct hostent entry;
    char buffer[1024];
};

static pthread_key_t g_host_key;
static pthread_once_t g_host_once = PTHREAD_ONCE_INIT;

static void armbat_host_key(void) {
    pthread_key_create(&g_host_key, free);
}

struct hostent* gethostbyname2(const char* name, int family) {
    pthread_once(&g_host_once, armbat_host_key);
    struct armbat_host* host = (struct armbat_host*)pthread_getspecific(g_host_key);
    if (host == NULL) {
        host = (struct armbat_host*)malloc(sizeof(*host));
        if (host == NULL) {
            h_errno = NETDB_INTERNAL;
            return NULL;
        }
        pthread_setspecific(g_host_key, host);
    }
    struct hostent* result = NULL;
    int error = NETDB_SUCCESS;
    gethostbyname2_r(name, family, &host->entry, host->buffer, sizeof(host->buffer), &result,
                     &error);
    if (result == NULL) {
        h_errno = error;
    }
    return result;
}

struct hostent* gethostbyname(const char* name) {
    return gethostbyname2(name, AF_INET);
}
