/*
 * shm_history 단위/스트레스 테스트 (네트워크 없이 공유 메모리만 검증)
 *   T1. capacity=4 에 6건 → 문서 3단계 예시와 같은 결과인지
 *   T2. 자식 NPROC 개가 동시에 LOOPS 번씩 insert → 반환된 No. 중복/누락 0건인지
 *       (각 자식이 받은 No. 를 공유 메모리의 비트맵에 기록해서 검사)
 *   T3. 자식이 락을 쥔 채로 죽어도(robust) 부모가 복구하고 계속 쓸 수 있는지
 */
#define _GNU_SOURCE
#include "../src/shm_history.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures = 0;
#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        if (!(cond)) { printf("  FAIL: " __VA_ARGS__); printf("\n"); failures++; } \
    } while (0)

static void t1_ring_example(void)
{
    printf("[T1] capacity=4, insert No.1..6 -> expect newest-first 6,5,4,3\n");
    SharedHistory *sh = history_create(4, NULL);
    for (int i = 0; i < 6; i++)
        history_insert(sh, "127.0.0.1", 1000 + i, getpid(), 0);

    HistoryRecord out[4];
    unsigned long total;
    int n = history_snapshot(sh, out, &total);
    printf("  head=%d count=%d total=%lu snapshot:", sh->head, n, total);
    for (int i = 0; i < n; i++)
        printf(" %lu", out[i].no);
    printf("\n");
    CHECK(n == 4 && total == 6 && sh->head == 2, "head/count/total");
    for (int i = 0; i < n; i++)
        CHECK(out[i].no == (unsigned long)(6 - i), "order at %d", i);
    history_destroy(sh);
}

static void t2_concurrent(int nproc, int loops, int cap)
{
    long total = (long)nproc * loops;
    printf("[T2] %d processes x %d inserts = %ld, MaxHistory=%d\n",
           nproc, loops, total, cap);
    SharedHistory *sh = history_create(cap, NULL);
    /* seen[no] = 그 번호를 받은 횟수 (공유 메모리, 각 번호는 정확히 1회여야 함) */
    unsigned char *seen = mmap(NULL, (size_t)total + 2, PROT_READ | PROT_WRITE,
                               MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    for (int p = 0; p < nproc; p++) {
        if (fork() == 0) {
            for (int k = 0; k < loops; k++) {
                unsigned long no = history_insert(sh, "10.0.0.1", 0, getpid(), 0);
                if (no >= 1 && no <= (unsigned long)total)
                    __atomic_fetch_add(&seen[no], 1, __ATOMIC_RELAXED);
                else
                    __atomic_fetch_add(&seen[total + 1], 1, __ATOMIC_RELAXED); /* 범위 밖 */
            }
            _exit(0);
        }
    }
    while (wait(NULL) > 0) {}

    long dup = 0, missing = 0;
    for (long i = 1; i <= total; i++) {
        if (seen[i] == 0) missing++;
        else if (seen[i] > 1) dup += seen[i] - 1;
    }
    HistoryRecord *out = malloc(sizeof *out * (size_t)cap);
    unsigned long issued;
    int n = history_snapshot(sh, out, &issued);
    int seq_ok = 1;
    for (int i = 0; i < n; i++)
        if (out[i].no != issued - (unsigned long)i) seq_ok = 0;

    printf("  issued=%lu duplicates=%ld missing=%ld out_of_range=%d\n",
           issued, dup, missing, seen[total + 1]);
    printf("  queue: count=%d, newest=%lu oldest=%lu, contiguous newest-first=%s\n",
           n, n ? out[0].no : 0, n ? out[n - 1].no : 0, seq_ok ? "yes" : "NO");
    CHECK(issued == (unsigned long)total, "issued != total");
    CHECK(dup == 0 && missing == 0 && seen[total + 1] == 0, "dup/missing");
    CHECK(n == (total < cap ? total : cap), "count");
    CHECK(seq_ok, "queue holds the latest MaxHistory records in order");
    free(out);
    munmap(seen, (size_t)total + 2);
    history_destroy(sh);
}

#ifndef NO_SYNC
static void t3_owner_died(void)
{
    printf("[T3] child dies while holding the lock (robust mutex)\n");
    SharedHistory *sh = history_create(4, NULL);
    pid_t pid = fork();
    if (pid == 0) {
        pthread_mutex_lock(&sh->lock);   /* 잠근 채로 */
        _exit(0);                        /* 죽는다 */
    }
    waitpid(pid, NULL, 0);
    unsigned long no = history_insert(sh, "127.0.0.1", 1, getpid(), 0);
    unsigned long no2 = history_insert(sh, "127.0.0.1", 2, getpid(), 0);
    printf("  after owner death: insert returned No.%lu, No.%lu (no deadlock)\n", no, no2);
    CHECK(no == 1 && no2 == 2, "recover");
    history_destroy(sh);
}
#endif

int main(int argc, char **argv)
{
    int nproc = argc > 1 ? atoi(argv[1]) : 8;
    int loops = argc > 2 ? atoi(argv[2]) : 100000;
    int cap   = argc > 3 ? atoi(argv[3]) : 10;

    setvbuf(stdout, NULL, _IONBF, 0);
    t1_ring_example();
    t2_concurrent(nproc, loops, cap);
#ifndef NO_SYNC
    t3_owner_died();
#endif
    printf(failures ? "RESULT: %d FAILURE(S)\n" : "RESULT: ALL PASSED\n", failures);
    return failures ? 1 : 0;
}
