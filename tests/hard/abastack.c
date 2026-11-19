// Throwback32 file, GPL-3.0-or-later; see LICENSE.
// abastack: a tagless lock-free free list, the shape of Unity's block allocator
// (libunity's pop is ldrex head; ldr next,[head]; strex next), hammered by
// several threads. On hardware it never hands out a node twice: a STREX fails
// after any other thread's store to the head, even one that put the same value
// back. A translator whose STREX only compares values lets the ABA case
// through (A reads head X and next Y; B pops X and Y and pushes X; A's STREX
// sets the head to Y, which B still holds), and a pop then finds a node that
// is owned already. throwback32-run calls main(0, NULL), so it runs the
// default counts. Prints "HARD aba_stack PASS|FAIL detail".
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define THREADS 8
#define NODES (2 * THREADS)  // a thread holds two at most, so nobody starves

struct node {
  uintptr_t next;
  volatile int owner;
};

static uintptr_t head;
static struct node nodes[NODES];
static int rounds = 100000;
static volatile int lost, stalled;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static struct node *pop(int tag) {
  for (long empty = 0;;) {
    uintptr_t h = __builtin_arm_ldrex(&head);
    if (h == 0) {
      __builtin_arm_clrex();
      if (++empty > 50000000) {  // nodes were lost: give up instead of hanging
        stalled = 1;
        return NULL;
      }
      continue;
    }
    uintptr_t next = ((struct node *)h)->next;
    // The time an allocator spends between reading next and the STREX: a
    // counted loop, in registers only (the asm keeps it from folding away).
    for (int i = 0; i < 8; i++) __asm__ volatile("" : "+r"(i));
    if (__builtin_arm_strex(next, &head) == 0) {
      __sync_synchronize();
      struct node *n = (struct node *)h;
      if (n->owner != 0) __atomic_fetch_add(&lost, 1, __ATOMIC_RELAXED);
      n->owner = tag;
      return n;
    }
  }
}

static void push(struct node *n) {
  n->owner = 0;
  __sync_synchronize();
  for (;;) {
    uintptr_t h = __builtin_arm_ldrex(&head);
    n->next = h;
    if (__builtin_arm_strex((uintptr_t)n, &head) == 0) return;
  }
}

static void *worker(void *arg) {
  int tag = (int)(intptr_t)arg;
  for (int r = 0; r < rounds && !stalled; r++) {
    struct node *a = pop(tag);
    if (a == NULL) break;
    struct node *b = pop(tag);
    if (b == NULL) break;
    push(a);
    push(b);
  }
  return NULL;
}

int main(int argc, char **argv) {
  if (argc > 1) rounds = atoi(argv[1]);
  for (int i = 0; i < NODES; i++) nodes[i].next = i + 1 < NODES ? (uintptr_t)&nodes[i + 1] : 0;
  head = (uintptr_t)&nodes[0];
  pthread_t t[THREADS];
  double t0 = now();
  for (int i = 0; i < THREADS; i++) pthread_create(&t[i], NULL, worker, (void *)(intptr_t)(i + 1));
  for (int i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
  double ms = (now() - t0) * 1e3;
  // What is left must be every node once, all free.
  int left = 0, held = 0, broken = 0;
  for (uintptr_t at = head; at != 0; at = ((struct node *)at)->next) {
    if (at < (uintptr_t)&nodes[0] || at > (uintptr_t)&nodes[NODES - 1] || ++left > NODES) {
      broken = 1;
      break;
    }
    held += ((struct node *)at)->owner != 0;
  }
  int ok = !lost && !stalled && !broken && left == NODES && !held;
  printf("HARD aba_stack %s %d threads x %d rounds of pop/pop/push/push: lost updates %d, nodes left %d/%d%s%s, %.0f ms\n",
         ok ? "PASS" : "FAIL", THREADS, rounds, lost, left, NODES, broken ? ", list broken" : "",
         stalled ? ", stalled" : "", ms);
  return !ok;
}
