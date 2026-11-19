// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The platform ICU, used the way Viber's libsqliteX.so uses it: dlopen
// /system/lib/libicuuc.so and libicui18n.so by path, find the version suffix
// of the exported names, then open a collator, a word break iterator and a
// regular expression and check what they answer. The names with an older
// version's suffix ("ucnv_open_70", which MX Player's libmxvp.so probes first)
// have to reach the same functions. Prints "ICU <step> PASS|FAIL" lines and
// "ICU DONE fails=N". Runs headless under throwback32-run (bench/tb32-icu.apk).

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint16_t UChar;
typedef void* (*ucol_open_t)(const char*, int*);
typedef int (*ucol_strcoll_t)(void*, const UChar*, int, const UChar*, int);
typedef void (*ucol_close_t)(void*);
typedef void* (*ubrk_open_t)(int, const char*, const UChar*, int, int*);
typedef int (*ubrk_next_t)(void*);
typedef void (*ubrk_close_t)(void*);
typedef void* (*uregex_open_t)(const UChar*, int, unsigned, void*, int*);
typedef void (*uregex_setText_t)(void*, const UChar*, int, int*);
typedef int (*uregex_matches_t)(void*, int, int*);
typedef void (*uregex_close_t)(void*);
typedef const char* (*u_errorName_t)(int);

static int fails;
static char suffix[8];

static void check(const char* step, int ok) {
    printf("ICU %s %s\n", step, ok ? "PASS" : "FAIL");
    if (!ok) {
        fails++;
    }
}

// The exported name with the library's version suffix ("ucol_open_76").
static void* find(void* library, const char* name) {
    char full[64];
    snprintf(full, sizeof(full), "%s%s", name, suffix);
    return dlsym(library, full);
}

int main(void) {
    void* uc = dlopen("/system/lib/libicuuc.so", RTLD_NOW);
    if (uc == NULL) {
        printf("ICU load libicuuc: %s\n", dlerror());
    }
    void* i18n = dlopen("/system/lib/libicui18n.so", RTLD_NOW);
    if (i18n == NULL) {
        printf("ICU load libicui18n: %s\n", dlerror());
    }
    check("load", uc != NULL && i18n != NULL);
    if (uc == NULL || i18n == NULL) {
        printf("ICU DONE fails=%d\n", fails);
        return 1;
    }
    // Newest first, as apps probe: the libraries answer to older suffixes too.
    if (dlsym(i18n, "ucol_open") == NULL) {
        for (int version = 99; version >= 44; version--) {
            snprintf(suffix, sizeof(suffix), "_%d", version);
            if (find(i18n, "ucol_open") != NULL) {
                break;
            }
            suffix[0] = 0;
        }
    }
    printf("ICU suffix \"%s\"\n", suffix);
    check("older suffix", find(uc, "ucnv_open") != NULL &&
                              dlsym(uc, "ucnv_open_70") == find(uc, "ucnv_open") &&
                              dlsym(i18n, "ucol_open_70") == find(i18n, "ucol_open"));

    u_errorName_t error_name = (u_errorName_t)find(uc, "u_errorName");
    ucol_open_t col_open = (ucol_open_t)find(i18n, "ucol_open");
    ucol_strcoll_t col_compare = (ucol_strcoll_t)find(i18n, "ucol_strcoll");
    ucol_close_t col_close = (ucol_close_t)find(i18n, "ucol_close");
    ubrk_open_t brk_open = (ubrk_open_t)find(uc, "ubrk_open");
    ubrk_next_t brk_next = (ubrk_next_t)find(uc, "ubrk_next");
    ubrk_close_t brk_close = (ubrk_close_t)find(uc, "ubrk_close");
    uregex_open_t re_open = (uregex_open_t)find(i18n, "uregex_open");
    uregex_setText_t re_text = (uregex_setText_t)find(i18n, "uregex_setText");
    uregex_matches_t re_matches = (uregex_matches_t)find(i18n, "uregex_matches");
    uregex_close_t re_close = (uregex_close_t)find(i18n, "uregex_close");
    const int symbols = error_name && col_open && col_compare && col_close && brk_open &&
                        brk_next && brk_close && re_open && re_text && re_matches && re_close;
    check("symbols", symbols);
    if (!symbols) {
        printf("ICU DONE fails=%d\n", fails);
        return 1;
    }

    // A collator needs the data file: this is the call Viber died in.
    int status = 0;
    void* collator = col_open("en_US", &status);
    printf("ICU ucol_open status %s\n", error_name(status));
    check("collator", collator != NULL && status <= 0);
    if (collator != NULL) {
        const UChar a[] = {'a'};
        const UChar b[] = {'B'};
        // Case-insensitive at the primary level: "a" sorts before "B", where a
        // plain code-unit compare puts it after.
        check("strcoll", col_compare(collator, a, 1, b, 1) == -1);
        col_close(collator);
    }

    status = 0;
    const UChar text[] = {'h', 'i', ' ', 't', 'h', 'e', 'r', 'e'};
    void* words = brk_open(1 /* UBRK_WORD */, "en_US", text, 8, &status);
    printf("ICU ubrk_open status %s\n", error_name(status));
    check("break", words != NULL && status <= 0 && brk_next(words) == 2);
    if (words != NULL) {
        brk_close(words);
    }

    status = 0;
    const UChar pattern[] = {'a', '+'};
    void* regex = re_open(pattern, 2, 0, NULL, &status);
    printf("ICU uregex_open status %s\n", error_name(status));
    int matched = 0;
    if (regex != NULL && status <= 0) {
        const UChar aaa[] = {'a', 'a', 'a'};
        re_text(regex, aaa, 3, &status);
        matched = re_matches(regex, 0, &status) == 1;
        re_close(regex);
    }
    check("regex", matched);

    printf("ICU DONE fails=%d\n", fails);
    return fails == 0 ? 0 : 1;
}
