/*
 * [직접 측정용] 카운터 실험
 *   자식 4개가 공유 카운터를 각각 10,000번 ++ → 기대값 40,000
 *   세 가지 방식을 차례로 실행하고 한 줄씩 출력한다.
 *     1) 락 없음
 *     2) 전역 mutex (2023년 방식: 일반 전역 변수 → fork 후 프로세스마다 사본)
 *     3) 공유 메모리 안 mutex + PTHREAD_PROCESS_SHARED
 *
 * usage: ./build/counter [프로세스 수=4] [반복 횟수=10000]
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    pthread_mutex_t lock;     /* 방식 3에서 사용 (공유 메모리 안) */
    volatile long   counter;  /* volatile: 컴파일러가 루프를 "+= 10000" 한 번으로 줄이지 못하게 */
    volatile int    ready;    /* 출발선에 도착한 자식 수 */
    volatile int    go;       /* 부모의 "출발" 신호 */
} Shared;

static pthread_mutex_t global_mutex = PTHREAD_MUTEX_INITIALIZER; /* 방식 2: 일반 전역 */

static long run(int mode, int nproc, int loops)
{
    /* 부모·자식이 함께 보는 공유 메모리 (fork 전에 생성) */
    Shared *s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (s == MAP_FAILED) {
        perror("mmap");
        exit(1);
    }
    s->counter = 0;
    s->ready = 0;
    s->go = 0;

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(&s->lock, &attr);
    pthread_mutexattr_destroy(&attr);

    for (int i = 0; i < nproc; i++) {
        if (fork() == 0) {
            pthread_mutex_t *m = (mode == 2) ? &global_mutex : &s->lock;

            /* 출발선: 모든 자식이 준비될 때까지 기다렸다가 동시에 출발.
             * 이게 없으면 1만 번은 너무 빨리 끝나서 자식들이 순서대로 실행되고,
             * 락이 없어도 우연히 40,000 이 나올 수 있다. */
            __atomic_fetch_add(&s->ready, 1, __ATOMIC_SEQ_CST);
            while (!__atomic_load_n(&s->go, __ATOMIC_SEQ_CST)) {}

            for (int k = 0; k < loops; k++) {
                if (mode != 1) pthread_mutex_lock(m);
                s->counter++;            /* 읽기 → 1 더하기 → 쓰기 (3단계) */
                if (mode != 1) pthread_mutex_unlock(m);
            }
            _exit(0);
        }
    }
    while (__atomic_load_n(&s->ready, __ATOMIC_SEQ_CST) < nproc) {}
    __atomic_store_n(&s->go, 1, __ATOMIC_SEQ_CST);   /* 출발! */
    while (wait(NULL) > 0) {}

    long result = s->counter;
    pthread_mutex_destroy(&s->lock);
    munmap(s, sizeof *s);
    return result;
}

int main(int argc, char **argv)
{
    int nproc = argc > 1 ? atoi(argv[1]) : 4;
    int loops = argc > 2 ? atoi(argv[2]) : 10000;
    long expected = (long)nproc * loops;
    const char *name[] = { "", "1) no lock          ", "2) global mutex     ",
                               "3) shm + PSHARED    " };

    printf("processes=%d, loops=%d, expected=%ld\n", nproc, loops, expected);
    for (int mode = 1; mode <= 3; mode++) {
        long got = run(mode, nproc, loops);
        printf("%s result=%6ld  lost=%6ld  %s\n", name[mode], got, expected - got,
               got == expected ? "OK" : "LOST UPDATES");
    }
    return 0;
}
