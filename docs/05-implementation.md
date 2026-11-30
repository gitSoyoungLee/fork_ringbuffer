# 5단계. 구현

| 단계 | 파일 | 역할 |
|---|---|---|
| 5-1 | `src/shm_history.{h,c}`, `tests/test_shm.c` | 공유 메모리 원형 큐 + process-shared robust mutex |
| 5-2 | `src/config.{h,c}`, `httpd.conf`, `src/server.c` (부모 쪽) | 설정 로드, fork 전 shm 생성, pre-fork, SIGCHLD 회수, SIGINT 종료 |
| 5-3 | `src/server.c` (자식 쪽) | accept → **기록 스레드**에서 `history_insert` → join → 응답 |
| 5-4 | `Makefile`, `legacy/legacy_server.c` | 빌드, 비교용 2023년 방식 재구성 |

```bash
make            # build/server, build/legacy_server, build/test_shm  (-Wall -Wextra -Wpedantic 경고 0)
make test       # 공유 메모리 단위/스트레스 테스트
./build/server httpd.conf
curl localhost:8080/          # → "No=1 PID=1234"
kill -USR1 <부모 PID>          # 10초 기다리지 않고 바로 출력
```

## 코드 읽는 순서와 포인트

### 5-1. `shm_history.c`
- `history_create`: `shmget(IPC_PRIVATE)` → `shmat` → **바로 `IPC_RMID`** → mutex를 `PROCESS_SHARED + ROBUST`로 초기화.
  부모가 fork 전에 한 번만 호출합니다.
- `history_insert`: 락 안에서 **번호 발급, head 칸에 쓰기, head 전진, count 증가**를 한 번에 처리합니다.
- `history_snapshot`: 락 안에서는 최신순으로 **복사만** 하고, 출력은 호출한 쪽이 락 밖에서 합니다.
- `history_lock`: `EOWNERDEAD`를 받으면 head/count 범위를 점검하고 `pthread_mutex_consistent`로 복구합니다.

### 5-2. 부모 (`server.c` `main`)
- 시그널 핸들러는 **플래그만** 세웁니다. 실제 처리는 메인 루프에서 합니다.
- `sigprocmask`로 시그널을 막아 둔 상태에서 **`sigsuspend`로만 받습니다.** 그래서 "플래그를 검사하고
  잠들려는 사이에 시그널이 와서 놓치는" 경쟁이 생기지 않아요. `pause()`를 쓰면 이 틈이 생깁니다.
- SIGCHLD가 오면 `waitpid(-1, NULL, WNOHANG)`를 루프로 돌려 좀비를 회수합니다. 종료 중이 아닌데 자식이 죽었다면 새로 채워 넣습니다.
- SIGINT를 받으면 자식에게 SIGTERM을 보내고, `wait`로 전부 회수하고, 마지막 기록을 출력한 다음 `history_destroy` 합니다.

### 5-3. 자식 (`child_main`, `handle_client`)
- 부모에게서 물려받은 핸들러와 시그널 마스크를 원래대로 돌려놓습니다. SIGINT는 무시합니다. Ctrl+C를 누르면 프로세스 그룹 전체가 시그널을 받는데, 종료는 부모가 순서대로 진행해야 하기 때문입니다.
- `prctl(PR_SET_PDEATHSIG, SIGTERM)`: 부모가 SIGKILL로 갑자기 죽으면 커널이 자식에게 SIGTERM을 보냅니다.
  이게 없으면 고아 자식이 포트와 공유 메모리를 계속 붙잡고 있게 됩니다 (6단계 D 항목).
- 공유 메모리 접근은 **과제 요구대로 스레드에서** 합니다. 같은 프로세스의 스레드끼리는 주소 공간을 공유하므로
  `RecordJob`을 포인터로 넘겨도 안전합니다. 프로세스 사이와 달리 스레드 사이에서는 포인터가 통한다는 점이 1단계의 대비예요.
- 응답 본문에 발급된 No.를 담아 보냅니다. 그래서 테스트가 클라이언트 쪽에서 **모든** 번호를 모아 중복과 누락을 검사할 수 있어요.

## 범위에서 뺀 것
- HTML 디렉터리 목록, MIME, 404, 접근 제어 (2-x 과제): 핵심 주제와 관계없어서 응답을 텍스트 한 줄로 단순화했습니다.
- `server_log.txt` 세마포어 기록 (3-3): 같은 원리로 System V 세마포어 + `SEM_UNDO`를 쓰면 됩니다 (4단계 문서 참고).
- Idle 수 관리 (선택 과제): `idle_count` 필드만 예약해 두었습니다.
