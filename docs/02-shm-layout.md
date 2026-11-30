# 2단계. 공유 메모리 구조체 설계

## 핵심 원칙: "공유 메모리 안에는 값만, 포인터는 금지"
Java로 치면 공유 메모리는 `byte[]` 한 덩어리입니다. 그 안에 객체 참조는 못 넣고,
**고정 크기 레코드를 배열로 쭉 깔고 인덱스로 찾아가는** 방식만 안전합니다
(DB 테이블의 고정 길이 row, 혹은 Java `ByteBuffer`에 struct를 직접 직렬화하는 것과 비슷합니다).

## 구조체 정의
```c
typedef struct {
    unsigned long  no;                    /* 서버 실행 후 전역 요청 번호 */
    char           ip[INET_ADDRSTRLEN];   /* "255.255.255.255\0" = 16바이트 */
    unsigned short port;
    pid_t          pid;
    time_t         time;                  /* 접속 시각 (출력 시 문자열로 변환) */
} HistoryRecord;

typedef struct {
    pthread_mutex_t lock;        /* PROCESS_SHARED + ROBUST */
    unsigned long   next_no;     /* 다음에 발급할 No. (1부터) */
    int             capacity;    /* = MaxHistory, 초기화 후 불변 */
    int             head;        /* 다음에 쓸 칸의 인덱스 */
    int             count;       /* 유효한 기록 수 (0..capacity) */
    int             idle_count;  /* (선택 과제) Idle 자식 수 */
    HistoryRecord   records[];   /* flexible array member, 길이 = capacity */
} SharedHistory;
```

**왜 `records[]`(flexible array)인가?** MaxHistory는 컴파일 때가 아니라 실행 중 `httpd.conf`에서 읽으므로
배열 길이를 런타임에 정해야 합니다. 그렇다고 `HistoryRecord *records`(포인터)를 두면 1단계의 함정에 그대로 빠지죠.
헤더 바로 뒤에 배열을 이어 붙이면 포인터 없이 가변 길이를 만들 수 있습니다.

**왜 시간은 문자열이 아니라 `time_t`인가?** 8바이트로 작고, 정렬·비교가 쉽고, 포맷은 출력하는 쪽(부모)이 정하면 됩니다.

## 메모리 레이아웃 (x86_64에서 실측, `offsetof`/`sizeof`)
```
offset  0 ┌──────────────────────────────┐ ─┐
          │ pthread_mutex_t lock   (40B) │  │
       40 ├──────────────────────────────┤  │
          │ next_no                 (8B) │  │ 헤더
       48 │ capacity (4B) │ head    (4B) │  │ sizeof(SharedHistory) = 64B
       56 │ count    (4B) │ idle_cnt(4B) │  │
       64 ├──────────────────────────────┤ ─┘
          │ records[0]             (40B) │  ← no(8) ip(16) port(2) pad(2) pid(4) time(8)
      104 ├──────────────────────────────┤
          │ records[1]                   │
          │   ...                        │
          │ records[capacity-1]          │
          └──────────────────────────────┘
```

| 항목 | 크기 |
|---|---|
| `sizeof(pthread_mutex_t)` | 40 B |
| `sizeof(HistoryRecord)` | 40 B (port 뒤 2B 패딩 포함) |
| `sizeof(SharedHistory)` (헤더) | 64 B |
| **전체** | `sizeof(SharedHistory) + MaxHistory * sizeof(HistoryRecord)` |
| 예: MaxHistory = 10 | 64 + 400 = **464 B** |
| 예: MaxHistory = 10,000 | 64 + 400,000 ≈ 391 KB |

> 숫자를 하드코딩하지 말고 항상 `sizeof`로 계산합니다. 32비트/ARM에서는 크기가 달라집니다.

## 생명주기: 언제 만들고, 언제 붙이고, 언제 지우나

```
 부모 프로세스                                          자식 프로세스들
 ────────────────────────────────────────────          ──────────────────────
 ① httpd.conf 읽기 (MaxHistory 등)
 ② shmget(IPC_PRIVATE, size)      세그먼트 생성
 ③ shmat()                        부모 주소 공간에 붙임
 ④ shmctl(IPC_RMID)               "삭제 예약" (아래 설명)
 ⑤ 헤더 초기화: mutex init, next_no=1, head=count=0
 ⑥ fork() × StartProcess  ─────────────────────────▶  attach가 그대로 상속됨
                                                        (같은 주소, 같은 물리 페이지)
 ⑦ 10초마다 lock → 복사 → unlock → 출력                 accept → lock → 기록 → unlock
 ⑧ SIGINT: 자식들 SIGTERM, waitpid                      종료 시 자동 detach
 ⑨ pthread_mutex_destroy, shmdt                        
    → 마지막 detach 순간 커널이 세그먼트 해제
```

### 왜 초기화를 반드시 fork **전**에 하나?
- **attach를 fork 전에** 해야 자식이 같은 세그먼트를 같은 주소에 물려받습니다.
  (fork 후 각자 `shmat`하면 주소가 달라질 수 있어 더 복잡해집니다.)
- **mutex 초기화를 fork 전에** 해야 "누가 초기화하나?" 경쟁이 없습니다. 자식이 초기화하면 다른 자식이
  이미 잠근 mutex를 다시 init해 버리는 사고가 납니다. 초기화는 정확히 **한 번, 한 프로세스(부모)** 가 합니다.
  - Java 비유: 싱글톤을 lazy init하면 double-checked locking 고민이 생기지만, 앱 시작 시 eager init하면 고민할 게 없는 것과 같습니다.

### 왜 `IPC_RMID`를 일찍 호출하나? (System V 공유 메모리의 함정)
System V 공유 메모리는 **프로세스가 죽어도 사라지지 않는 커널 객체**입니다. 서버가 크래시하면
`ipcs -m`에 세그먼트가 계속 남아 메모리가 샙니다 (과제 때 `ipcrm`을 수동으로 쳐 본 적이 있다면 이것 때문).
Linux에서는 attach 직후 `IPC_RMID`를 걸어 두면 "**마지막 프로세스가 detach할 때 자동 삭제**"됩니다.
Java의 try-with-resources처럼, 정리 시점을 생성 직후에 미리 예약해 두는 패턴입니다.
(이미 attach된 상태는 fork로 상속되므로 자식 동작에는 영향이 없습니다.)

> 대안: `mmap(MAP_SHARED | MAP_ANONYMOUS)`도 fork 기반 공유에 쓸 수 있고 더 간단합니다.
> 다만 과제가 `shmget/shmat`을 사용했으므로 원래 구조에 맞춰 System V를 씁니다. 차이는 면접 정리에서 다룹니다.
