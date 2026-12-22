// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The application's own iconv for tests/hard/newer.c.
#include <stddef.h>

void* iconv_open(const char* to, const char* from) {
    (void)to;
    (void)from;
    return (void*)0x1234;
}
