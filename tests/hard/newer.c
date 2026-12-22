// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// A library built for API 35 that imports calls newer than the guest's
// Android 7: it loads, libc's new calls work, the platform calls the container
// does not offer answer their errors for the strong imports below, while dlsym,
// dlopen and a weak import find none of them, and the application's own iconv
// (newer_own.c) wins over c.so's. Exit status: the failure count.
#define _GNU_SOURCE
#include <android/NeuralNetworks.h>
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/imagedecoder.h>
#include <android/log.h>
#include <android/surface_control.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <execinfo.h>
#include <glob.h>
#include <iconv.h>
#include <math.h>
#include <search.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <threads.h>
#include <time.h>
#include <unicode/ustring.h>
#include <unistd.h>
#include <OMXAL/OpenMAXAL.h>
#include <zlib.h>

// Strong: ASurfaceControl_create and the other refused calls in main. Weak: these.
extern __typeof__(ASurfaceTransaction_create) ASurfaceTransaction_create __attribute__((weak));
extern __typeof__(ANeuralNetworksEvent_free) ANeuralNetworksEvent_free __attribute__((weak));
extern __typeof__(__android_log_get_minimum_priority) __android_log_get_minimum_priority __attribute__((weak));

static int failures;
static int logged, logged_ok;

static void check(const char* name, int ok, const char* detail) {
    printf("%s %s %s\n", ok ? "PASS" : "FAIL", name, detail);
    if (!ok) failures++;
}

static void logger(const struct __android_log_message* m) {
    logged++;
    logged_ok = m->struct_size == sizeof(*m) && m->priority == ANDROID_LOG_WARN &&
                !strcmp(m->tag, "newer") && !strcmp(m->message, "line 7");
}

static int fake_next;
static void* fake_open(const char* p) { fake_next = 0; return strncmp(p, "/made/up", 8) ? NULL : &fake_next; }
static struct dirent* fake_read(void* p) {
    static const char* const names[] = {"b.txs", "a.txt", "c.png"};
    static struct dirent e;
    (void)p;
    if (fake_next == 3) return NULL;
    e.d_ino = 1;
    strcpy(e.d_name, names[fake_next++]);
    return &e;
}
static void fake_close(void* p) { (void)p; }
static int fake_stat(const char* p, struct stat* st) { (void)p; memset(st, 0, sizeof(*st)); st->st_mode = S_IFREG; return 0; }

static int thread_main(void* arg) { return *(int*)arg + 1; }

int main(void) {
    char d[300];
    setvbuf(stdout, NULL, _IONBF, 0);

    // The pattern code, over a folder made up here; then the real /dev. The
    // x86-64 test host cannot open a folder for the guest (O_DIRECTORY has
    // another value there), so /dev counts only where opendir works.
    glob_t g = {.gl_opendir = fake_open, .gl_readdir = fake_read, .gl_closedir = fake_close,
                .gl_stat = fake_stat, .gl_lstat = fake_stat};
    int rc = glob("/made/up/*.tx[st]", GLOB_ALTDIRFUNC, NULL, &g);
    snprintf(d, sizeof(d), "[rc=%d n=%zu %s]", rc, rc ? 0 : g.gl_pathc, rc ? "" : g.gl_pathv[0]);
    check("libc.glob_pattern", rc == 0 && g.gl_pathc == 2 && !strcmp(g.gl_pathv[0], "/made/up/a.txt"), d);
    DIR* dev = opendir("/dev");
    if (dev == NULL) {
        printf("SKIP libc.glob_dev [opendir errno=%d]\n", errno);
    } else {
        closedir(dev);
        rc = glob("/dev/nul*", 0, NULL, &g);
        check("libc.glob_dev", rc == 0 && g.gl_pathc == 1, "");
    }

    mtx_t m;
    thrd_t t;
    int in = 41, out = 0;
    rc = mtx_init(&m, mtx_plain) == thrd_success && mtx_lock(&m) == thrd_success &&
         mtx_unlock(&m) == thrd_success && thrd_create(&t, thread_main, &in) == thrd_success &&
         thrd_join(t, &out) == thrd_success;
    check("libc.threads", rc && out == 42, "");

    int fd = memfd_create("newer", MFD_CLOEXEC);
    snprintf(d, sizeof(d), "[fd=%d errno=%d]", fd, fd < 0 ? errno : 0);
    check("libc.memfd_create", fd >= 0 && write(fd, "abc", 3) == 3, d);
    void* frames[8];
    int depth = backtrace(frames, 8);
    snprintf(d, sizeof(d), "[%d frames]", depth);
    check("libc.backtrace", depth > 0, d);
    hcreate(16);
    ENTRY e = {(char*)"key", (void*)7}, *found;
    hsearch(e, ENTER);
    found = hsearch((ENTRY){(char*)"key", 0}, FIND);
    check("libc.hsearch", found && found->data == (void*)7, "");
    struct timespec ts = {0};
    check("libc.timespec_get", timespec_get(&ts, TIME_UTC) == TIME_UTC && ts.tv_sec > 1600000000, "");
    void* p = reallocarray(NULL, 4, 8);
    errno = 0;
    check("libc.reallocarray", p && !reallocarray(NULL, 0x40000000, 8) && errno == ENOMEM, "");

    iconv_t cd = iconv_open("UTF-16LE", "UTF-8");
    check("app.own_iconv_wins", cd == (iconv_t)0x1234, "");

    void* libc = dlopen("libc.so", RTLD_NOW);
    check("dlsym.libc_glob", libc && dlsym(libc, "glob") == (void*)glob, "");
    check("dlsym.default_wctrans", dlsym(RTLD_DEFAULT, "towctrans") != NULL, "");
    void* android = dlopen("libandroid.so", RTLD_NOW);
    check("dlsym.libandroid_refused_stays_absent",
          android && dlsym(android, "ASurfaceControl_create") == NULL, "");

    // The same calls, asked for by name.
    static const char* const names[] = {"ASurfaceControl_create", "AImageDecoder_createFromBuffer",
                                        "ANeuralNetworks_getDeviceCount", "AStatus_newOk",
                                        "xaCreateEngine", "XA_IID_ENGINE", "android_res_nsend"};
    int found_names = 0;
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); i++) {
        found_names += dlsym(RTLD_DEFAULT, names[i]) != NULL;
    }
    snprintf(d, sizeof(d), "[%d found]", found_names);
    check("dlsym.default_refused_stays_absent", found_names == 0, d);
    dlerror();
    check("dlsym.refused_has_dlerror",
          dlsym(android, "AImageDecoder_createFromFd") == NULL && dlerror() != NULL, "");
    static const char* const libraries[] = {"libneuralnetworks.so", "libbinder_ndk.so",
                                            "libamidi.so", "libOpenMAXAL.so"};
    for (unsigned i = 0; i < sizeof(libraries) / sizeof(*libraries); i++) {
        dlerror();
        void* handle = dlopen(libraries[i], RTLD_NOW);
        const char* error = dlerror();
        snprintf(d, sizeof(d), "[%s: %s]", libraries[i], error ? error : "no error");
        check("dlopen.refused_library_is_missing", handle == NULL && error != NULL, d);
    }
    check("weak.refused_is_null", !ASurfaceTransaction_create && !ANeuralNetworksEvent_free, "");
    check("weak.implemented_is_there", __android_log_get_minimum_priority != NULL, "");

    // Platform calls the container refuses.
    check("refused.surface_control", ASurfaceControl_create(NULL, "x") == NULL, "");
    AImageDecoder* decoder = (AImageDecoder*)1;
    rc = AImageDecoder_createFromBuffer("x", 1, &decoder);
    snprintf(d, sizeof(d), "[rc=%d decoder=%p]", rc, (void*)decoder);
    check("refused.image_decoder", rc < 0 && decoder == NULL, d);
    uint32_t devices = 9;
    rc = ANeuralNetworks_getDeviceCount(&devices);
    ANeuralNetworksModel* model = (ANeuralNetworksModel*)1;
    int rc2 = ANeuralNetworksModel_create(&model);
    snprintf(d, sizeof(d), "[count rc=%d n=%u, create rc=%d level=%lld]", rc, devices, rc2,
             (long long)ANeuralNetworks_getRuntimeFeatureLevel());
    check("refused.nnapi", rc == 0 && devices == 0 && rc2 != 0 && model == NULL, d);
    AStatus* ok = AStatus_newOk();
    AStatus* bad = AStatus_fromExceptionCode(EX_ILLEGAL_STATE);
    check("refused.binder", AStatus_isOk(ok) && !AStatus_isOk(bad) &&
          AStatus_getStatus(bad) != STATUS_OK && AIBinder_ping(NULL) != STATUS_OK, "");
    AStatus_delete(ok);
    AStatus_delete(bad);
    XAObjectItf engine = (XAObjectItf)1;
    XAresult xr = xaCreateEngine(&engine, 0, NULL, 0, NULL, NULL);
    snprintf(d, sizeof(d), "[rc=%u]", (unsigned)xr);
    check("refused.openmaxal", xr == XA_RESULT_FEATURE_UNSUPPORTED && engine == NULL, d);

    // liblog, API 30.
    __android_log_set_logger(logger);
    __android_log_print(ANDROID_LOG_WARN, "newer", "line %d", 7);
    int32_t old = __android_log_set_minimum_priority(ANDROID_LOG_ERROR);
    __android_log_print(ANDROID_LOG_WARN, "newer", "hidden");
    snprintf(d, sizeof(d), "[calls=%d ok=%d old=%d now=%d]", logged, logged_ok, old,
             __android_log_get_minimum_priority());
    check("liblog.logger", logged == 1 && logged_ok &&
          __android_log_get_minimum_priority() == ANDROID_LOG_ERROR, d);
    __android_log_set_minimum_priority(old);
    __android_log_set_logger(__android_log_logd_logger);
    __android_log_print(ANDROID_LOG_INFO, "newer", "through logd_logger");

    UChar text[8];
    UErrorCode error = U_ZERO_ERROR;
    int32_t length = 0;
    u_strFromUTF8(text, 8, &length, "abc", 3, &error);
    snprintf(d, sizeof(d), "[len=%d error=%d]", length, error);
    check("libicu.u_strFromUTF8", U_SUCCESS(error) && length == 3 && u_strlen(text) == 3, d);

    printf("NEWER DONE (%d failure(s))\n", failures);
    return failures;
}
