/*
 * 추정 2 검증: 4개 자식이 공유 메모리의 카운터를 각 1,000,000번 ++.
 *   mode 0: 락 없음
 *   mode 1: 전역 변수 pthread_mutex (보고서 방식)
 *   mode 2: 공유 메모리 안 + PTHREAD_PROCESS_SHARED
 * 기대값 = 4,000,000
 */
#define _DEFAULT_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define NPROC 4
#define LOOPS 1000000

typedef struct { pthread_mutex_t lock; long counter; } Shared;

static pthread_mutex_t global_mutex = PTHREAD_MUTEX_INITIALIZER; /* 일반 전역 */

int main(int argc, char **argv) {
    int mode = argc > 1 ? atoi(argv[1]) : 2;
    Shared *s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    s->counter = 0;
    if (mode == 2) {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
        pthread_mutex_init(&s->lock, &a);
        pthread_mutexattr_destroy(&a);
    }
    for (int i = 0; i < NPROC; i++) {
        if (fork() == 0) {
            pthread_mutex_t *m = (mode == 1) ? &global_mutex : &s->lock;
            for (int k = 0; k < LOOPS; k++) {
                if (mode) pthread_mutex_lock(m);
                s->counter++;               /* load -> add -> store */
                if (mode) pthread_mutex_unlock(m);
            }
            _exit(0);
        }
    }
    while (wait(NULL) > 0) {}
    const char *name[] = {"no lock", "global mutex", "shm + PROCESS_SHARED"};
    printf("%-22s counter=%ld (expected %d) %s\n", name[mode], s->counter,
           NPROC * LOOPS, s->counter == NPROC * LOOPS ? "OK" : "LOST UPDATES");
    return 0;
}
