// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// What a thread leaves behind when it exits. churn_work() is what a Java
// thread's native call does on its first visit: it fills a __thread block
// (emutls: allocated on first use, freed by a key destructor at thread exit),
// sets a pthread key whose destructor frees an 8 KiB buffer, and fills the
// allocator's thread cache with small blocks it frees again. A thread that
// exits without its destructors running leaks all three.
//
// tb32-thread-churn (tests/runtime/thread_churn.cpp) calls churn_work from
// thousands of short-lived platform threads and reads churn_live() and
// churn_heap_kb() between them. Built as a guest library and, with main(), as
// an ARMv7 executable that does the same with its own threads, the reference.
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TLS_BYTES 16384
#define KEY_BYTES 8192
#define CACHE_BLOCKS 64

static __thread unsigned char tls_block[TLS_BYTES];
static pthread_key_t key;
static pthread_once_t key_once = PTHREAD_ONCE_INIT;
// Key buffers whose destructor has not run yet.
static int live;

static void release_buffer(void *buffer) {
    free(buffer);
    __atomic_sub_fetch(&live, 1, __ATOMIC_ACQ_REL);
}

static void make_key(void) {
    pthread_key_create(&key, release_buffer);
}

int churn_work(int seed) {
    pthread_once(&key_once, make_key);
    if (pthread_getspecific(key) == NULL) {
        void *buffer = malloc(KEY_BYTES);
        if (buffer == NULL) {
            return -1;
        }
        memset(buffer, seed, KEY_BYTES);
        __atomic_add_fetch(&live, 1, __ATOMIC_ACQ_REL);
        pthread_setspecific(key, buffer);
    }
    memset(tls_block, seed, TLS_BYTES);
    void *blocks[CACHE_BLOCKS];
    for (int i = 0; i < CACHE_BLOCKS; ++i) {
        blocks[i] = malloc(16 + 16 * (size_t)(i % 32));
    }
    for (int i = 0; i < CACHE_BLOCKS; ++i) {
        free(blocks[i]);
    }
    return tls_block[(unsigned)seed % TLS_BYTES];
}

int churn_live(void) {
    return __atomic_load_n(&live, __ATOMIC_ACQUIRE);
}

// The allocator's bytes in use, in KiB.
int churn_heap_kb(void) {
    struct mallinfo info = mallinfo();
    return (int)(info.uordblks / 1024);
}

static void *native_thread(void *argument) {
    churn_work((int)(intptr_t)argument);
    return NULL;
}

// The reference: the same churn on real ARMv7 threads.
int main(int argc, char **argv) {
    int threads = argc > 1 ? atoi(argv[1]) : 2000;
    int before = churn_heap_kb();
    for (int i = 0; i < threads; ++i) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, native_thread, (void *)(intptr_t)i) != 0) {
            printf("CHURN create FAIL at %d\n", i);
            return 1;
        }
        pthread_join(thread, NULL);
    }
    printf("CHURN native threads=%d live=%d heap_kb=%d->%d\n", threads, churn_live(), before,
           churn_heap_kb());
    return churn_live() == 0 ? 0 : 1;
}
