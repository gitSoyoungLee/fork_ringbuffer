#ifndef SHM_HISTORY_H
#define SHM_HISTORY_H

#include <netinet/in.h>   /* INET_ADDRSTRLEN */
#include <pthread.h>
#include <sys/types.h>
#include <time.h>

/* 접속 기록 한 건. 포인터가 없는 "값"만으로 구성 → 공유 메모리에 안전 */
typedef struct {
    unsigned long  no;                   /* 서버 실행 후 전역 요청 번호 (1부터) */
    char           ip[INET_ADDRSTRLEN];
    unsigned short port;
    pid_t          pid;
    time_t         time;
} HistoryRecord;

/* 공유 메모리 세그먼트 전체 = 헤더 + records[capacity] */
typedef struct {
    pthread_mutex_t lock;        /* PTHREAD_PROCESS_SHARED + PTHREAD_MUTEX_ROBUST */
    unsigned long   next_no;     /* 다음에 발급할 No. */
    int             capacity;    /* MaxHistory (초기화 후 불변) */
    int             head;        /* 다음에 쓸 칸 */
    int             count;       /* 유효 기록 수 (0..capacity) */
    int             idle_count;  /* (선택 과제용 예약 필드) */
    HistoryRecord   records[];   /* flexible array member */
} SharedHistory;

/* 부모가 fork 전에 1회 호출. 실패 시 NULL. *shmid_out 에 세그먼트 id 저장 */
SharedHistory *history_create(int capacity, int *shmid_out);

/* 부모가 종료 직전에 1회 호출 (mutex 파괴 + detach) */
void history_destroy(SharedHistory *sh);

/* 자식(의 기록 스레드)이 호출. 발급된 No. 를 반환 */
unsigned long history_insert(SharedHistory *sh, const char *ip,
                             unsigned short port, pid_t pid, time_t t);

/* 최신순으로 out[] 에 복사 (out 은 capacity 이상). 복사한 개수 반환.
 * *total_out 이 NULL 이 아니면 지금까지 발급된 총 요청 수 저장 */
int history_snapshot(SharedHistory *sh, HistoryRecord *out,
                     unsigned long *total_out);

/* 공유 메모리에 필요한 전체 바이트 수 */
size_t history_size(int capacity);

#endif
