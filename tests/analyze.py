#!/usr/bin/env python3
"""
compare.sh 가 남긴 원시 데이터(raw/)를 읽어 지표를 계산한다.

usage: analyze.py responses.txt server.log N MaxHistory
  responses.txt : 클라이언트가 받은 응답 본문 ("No=123 PID=456") 한 줄씩
  server.log    : 서버 stdout. 마지막 Connection History 블록을 '서버가 보는 기록'으로 사용
출력: key=value 한 줄씩 (compare.sh 가 표로 만든다)
"""
import re
import sys

resp_path, log_path, n, cap = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])

# ---- 1) 클라이언트가 받은 No. : 전체 N건의 중복/누락 ----
nos = []
with open(resp_path, errors="replace") as f:
    for line in f:
        m = re.match(r"No=(\d+)", line.strip())
        if m:
            nos.append(int(m.group(1)))
uniq = set(nos)
print(f"responses={len(nos)}")
print(f"duplicates={len(nos) - len(uniq)}")
print(f"missing={sum(1 for i in range(1, n + 1) if i not in uniq)}")
print(f"max_no={max(nos) if nos else 0}")

# ---- 2) 부모가 공유 메모리에서 읽은 기록 (SIGUSR1 로 출력한 마지막 블록) ----
with open(log_path, errors="replace") as f:
    text = f.read()
blocks = text.split("Connection History")
last = blocks[-1] if len(blocks) > 1 else ""
body = last.split("\n", 2)[2] if last.count("\n") >= 2 else ""   # 제목/헤더 줄 제외
body = body.split("=====")[0]
rows, malformed = [], 0
for line in body.splitlines():
    if not line.strip():
        continue
    parts = line.split("\t")
    if len(parts) == 5 and parts[0].isdigit() and parts[2].isdigit() and parts[3].isdigit():
        rows.append(int(parts[0]))
    else:
        malformed += 1
expected = list(range(n, max(n - cap, 0), -1))           # 최신순 N, N-1, ..., N-cap+1
print(f"history_rows={len(rows)}")
print(f"history_expected_rows={len(expected)}")
print(f"history_malformed_lines={malformed}")
print(f"history_exact_latest={'yes' if rows == expected else 'no'}")
print(f"history_head={','.join(map(str, rows[:5]))}")
oldest_gone = all(i not in rows for i in range(1, n - cap + 1))
print(f"history_old_evicted={'yes' if oldest_gone else 'no'}")
