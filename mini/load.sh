#!/usr/bin/env bash
# [직접 측정용] 동시 요청 실험
#   개선 전(legacy) / 개선 후 서버에 각각 동시 요청 N건을 보내고
#   응답으로 받은 No. 의 "중복 건수"와 "누락 건수"만 출력한다.
#
# usage: mini/load.sh [요청 수=1000] [동시 접속 수=50]
#   먼저 make 로 build/server, build/legacy_server 를 만들어 두어야 한다.
set -u
cd "$(dirname "$0")/.."

N=${1:-1000}
C=${2:-50}
TMP=$(mktemp -d)                      # 설정 파일·로그·응답을 담을 임시 폴더
trap 'rm -rf "$TMP"' EXIT

for bin in build/legacy_server build/server; do
    [ -x "$bin" ] || { echo "$bin 이 없습니다. 먼저 make 를 실행하세요."; exit 1; }
done

measure() {   # $1 = 이름  $2 = 서버 실행 파일  $3 = 포트
    local name=$1 bin=$2 port=$3
    printf 'Port %s\nStartProcess 5\nMaxHistory 10\nHistoryInterval 3600\n' "$port" > "$TMP/$name.conf"

    "$bin" "$TMP/$name.conf" > "$TMP/$name.log" 2>&1 &   # 서버를 백그라운드로 실행
    local spid=$!
    for _ in $(seq 50); do                               # 준비될 때까지 최대 5초 대기
        grep -q "server ready" "$TMP/$name.log" && break
        sleep 0.1
    done
    grep -q "server ready" "$TMP/$name.log" || { echo "$name: 서버 시작 실패"; cat "$TMP/$name.log"; return; }

    # 1..N 을 만들어 C 개씩 동시에 curl 실행 → 응답 "No=123 PID=456" 을 파일에 모음
    seq "$N" | xargs -P "$C" -I{} curl -s --max-time 10 "http://127.0.0.1:$port/" > "$TMP/$name.resp"

    kill -INT "$spid"; wait "$spid" 2>/dev/null           # 서버 정상 종료

    # 응답에서 번호만 뽑아 중복/누락 계산
    #   중복 = 받은 응답 수 - 서로 다른 번호 수
    #   누락 = 1..N 중 한 번도 나오지 않은 번호 수
    sed -n 's/^No=\([0-9]*\).*/\1/p' "$TMP/$name.resp" | awk -v n="$N" -v name="$name" '
        { total++; if (seen[$1]++ == 0) uniq++ }
        END {
            missing = 0
            for (i = 1; i <= n; i++) if (!(i in seen)) missing++
            printf "%-9s duplicates=%d  missing=%d   (responses=%d)\n", name, total - uniq, missing, total
        }'
}

echo "requests=$N, concurrency=$C"
measure legacy   build/legacy_server 18081
measure improved build/server        18082
