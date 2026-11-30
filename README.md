# prefork-shm-ringbuffer

학부 시스템프로그래밍 과제(2023-1, 과제 3-2/3-3)에서 실패했던
**"여러 자식 프로세스가 공유 메모리에 접속 기록을 남기고 부모가 읽는 구조"** 를
**공유 메모리 원형 큐 + process-shared mutex**로 다시 설계·구현하는 저장소입니다.

## 진행 단계
| 단계 | 내용 | 상태 |
|---|---|---|
| 1 | [실패 원인 검증](docs/01-root-cause.md) — 실험 코드: [`experiments/`](experiments/) | ✅ |
| 2 | [공유 메모리 구조체 설계](docs/02-shm-layout.md) | ✅ |
| 3 | [원형 큐 삽입/조회 로직](docs/03-ring-buffer.md) | ✅ |
| 4 | [동기화 방식 선택](docs/04-sync-choice.md) | ✅ |
| 5 | 코드 구현 (단계별) | ⏳ |
| 6 | 검증: 동시 접속 시 No. 연속성, MaxHistory 덮어쓰기 | ⏳ |
| 7 | 동기화 제거 시 경쟁 상태 재현 | ⏳ |
| + | 면접 정리 | ⏳ |

## 실험 실행
```bash
cd experiments
make
./exp1_pointer_in_shm        # 공유 메모리에 넣은 힙 포인터가 부모에서 엉뚱한 값을 가리킴
./exp2_mutex_scope 0         # 락 없음
./exp2_mutex_scope 1         # 전역 pthread_mutex (2023년 방식) → 여전히 lost update
./exp2_mutex_scope 2         # 공유 메모리 안 + PTHREAD_PROCESS_SHARED → 정확
make cast-error              # (Node*)shm_addr = head; 가 컴파일 에러임을 확인
```
환경: Ubuntu 24.04, gcc 13.3 (`-Wall -Wextra -Wpedantic` 경고 없음)
