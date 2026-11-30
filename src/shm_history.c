#define _GNU_SOURCE
#include "shm_history.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>

/* 7단계 실험용: make NO_SYNC=1 로 빌드하면 락을 전혀 잡지 않는다 */
#ifdef NO_SYNC
#define LOCK(sh)   ((void)(sh))
#define UNLOCK(sh) ((void)(sh))
#else
#define LOCK(sh)   history_lock(sh)
#define UNLOCK(sh) pthread_mutex_unlock(&(sh)->lock)
#endif

size_t history_size(int capacity)
{
    return sizeof(SharedHistory) + (size_t)capacity * sizeof(HistoryRecord);
}

SharedHistory *history_create(int capacity, int *shmid_out)
{
    if (capacity <= 0)
        return NULL;

    int shmid = shmget(IPC_PRIVATE, history_size(capacity), IPC_CREAT | 0600);
    if (shmid == -1) {
        perror("shmget");
        return NULL;
    }
    void *addr = shmat(shmid, NULL, 0);
    if (addr == (void *)-1) {
        perror("shmat");
        shmctl(shmid, IPC_RMID, NULL);
        return NULL;
    }
    /* 삭제 예약: 마지막 프로세스가 detach 하는 순간 커널이 해제한다.
     * 서버가 SIGKILL 로 죽어도 세그먼트가 남지 않는다. */
    shmctl(shmid, IPC_RMID, NULL);

    SharedHistory *sh = addr;
    memset(sh, 0, history_size(capacity));

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    int rc = pthread_mutex_init(&sh->lock, &attr);
    pthread_mutexattr_destroy(&attr);
    if (rc != 0) {
        fprintf(stderr, "pthread_mutex_init: %s\n", strerror(rc));
        shmdt(addr);
        return NULL;
    }

    sh->next_no  = 1;
    sh->capacity = capacity;
    sh->head     = 0;
    sh->count    = 0;
    if (shmid_out)
        *shmid_out = shmid;
    return sh;
}

void history_destroy(SharedHistory *sh)
{
    if (!sh)
        return;
    pthread_mutex_destroy(&sh->lock);
    shmdt(sh);
}

#ifndef NO_SYNC
/* robust mutex 잠금. 락을 쥔 프로세스가 죽었으면 EOWNERDEAD 를 받는다.
 * 그 프로세스가 갱신 도중 죽었을 수 있으므로 헤더를 점검(수리)하고
 * consistent 로 표시한 뒤 계속 사용한다. */
static void history_lock(SharedHistory *sh)
{
    int rc = pthread_mutex_lock(&sh->lock);
    if (rc == EOWNERDEAD) {
        if (sh->head < 0 || sh->head >= sh->capacity)
            sh->head = 0;
        if (sh->count < 0)
            sh->count = 0;
        if (sh->count > sh->capacity)
            sh->count = sh->capacity;
        pthread_mutex_consistent(&sh->lock);
    } else if (rc != 0) {
        fprintf(stderr, "pthread_mutex_lock: %s\n", strerror(rc));
    }
}
#endif

unsigned long history_insert(SharedHistory *sh, const char *ip,
                             unsigned short port, pid_t pid, time_t t)
{
    LOCK(sh);
    /* ---------- 임계 구역 시작: 번호 발급과 삽입을 한 덩어리로 ---------- */
    unsigned long no = sh->next_no;

    HistoryRecord *slot = &sh->records[sh->head];   /* 꽉 찼으면 = 가장 오래된 칸 */
    slot->no   = no;
    snprintf(slot->ip, sizeof slot->ip, "%s", ip);
    slot->port = port;
    slot->pid  = pid;
    slot->time = t;

    sh->head = (sh->head + 1) % sh->capacity;
    if (sh->count < sh->capacity)
        sh->count++;
    sh->next_no = no + 1;
    /* ---------- 임계 구역 끝 ---------- */
    UNLOCK(sh);
    return no;
}

int history_snapshot(SharedHistory *sh, HistoryRecord *out,
                     unsigned long *total_out)
{
    LOCK(sh);
    int cap   = sh->capacity;
    int head  = sh->head;
    int count = sh->count;
    for (int i = 0; i < count; i++)
        out[i] = sh->records[(head - 1 - i + cap) % cap];   /* 최신 → 과거 */
    if (total_out)
        *total_out = sh->next_no - 1;
    UNLOCK(sh);
    return count;            /* 출력(I/O)은 호출자가 락 밖에서 한다 */
}
