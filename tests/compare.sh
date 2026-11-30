#!/usr/bin/env bash
# 개선 전(legacy_server) / 개선 후(server) 를 같은 조건에서 비교한다.
#
#   A. 순차 요청 MaxHistory+5 건  → 가장 오래된 기록이 정확히 교체되는지
#   B. 동시 요청 N 건 (curl, 동시성 C) × REPEAT 회 → No. 중복/누락, 부모가 보는 기록의 정확성
#   C. 정상 종료(SIGINT) 후 공유 메모리 잔존 여부 (ipcs -m)
#   D. 비정상 종료(부모 SIGKILL) 후 공유 메모리 / 고아 자식 잔존 여부
#
# usage: tests/compare.sh [N] [C] [REPEAT]      (기본 2000 50 5)
#        BIN_DIR=build-nosync tests/compare.sh   (7단계: 락 제거 빌드)
set -u
cd "$(dirname "$0")/.."

N=${1:-2000}
C=${2:-50}
REPEAT=${3:-5}
BIN_DIR=${BIN_DIR:-build}
START_PROCESS=5
MAX_HISTORY=10
OUT=${OUT:-results}
RAW=$OUT/raw
mkdir -p "$RAW"
REPORT=$OUT/RESULTS${SUFFIX:-}.md

port=19000
next_port() { port=$((port + 1)); }

write_conf() {   # $1 = port
    cat > "$RAW/conf.$1" <<EOF
Port            $1
StartProcess    $START_PROCESS
MaxHistory      $MAX_HISTORY
HistoryInterval 3600
EOF
}

start_server() {   # $1 = binary $2 = port $3 = log  → sets SPID
    write_conf "$2"
    "$1" "$RAW/conf.$2" > "$3" 2>&1 &
    SPID=$!
    for _ in $(seq 50); do
        grep -q "server ready" "$3" 2>/dev/null && return 0
        sleep 0.1
    done
    echo "server failed to start: $(cat "$3")" >&2
    return 1
}

shmid_of()   { sed -n 's/^shm id=\([0-9]*\).*/\1/p' "$1" | head -1; }
shm_exists() { ipcs -m | awk -v id="$1" '$2 == id { found = 1 } END { exit !found }'; }
children_of_log() { sed -n 's/^\[\([0-9]*\)\] child process forked\./\1/p' "$1"; }

dump_history() {   # $1 = pid $2 = log : SIGUSR1 → 출력 블록이 생길 때까지 대기
    local before
    before=$(grep -c "Connection History" "$2")
    kill -USR1 "$1"
    for _ in $(seq 50); do
        [ "$(grep -c '^=====*$' "$2")" -gt "$before" ] && return 0
        sleep 0.1
    done
}

load() {   # $1 = port $2 = count $3 = concurrency $4 = out file
    seq "$2" | xargs -P "$3" -I{} curl -s --max-time 10 "http://127.0.0.1:$1/" > "$4"
}

kv() { grep "^$2=" "$1" | cut -d= -f2-; }

declare -A R   # 결과 저장: R[name,metric]

run_suite() {   # $1 = label $2 = binary
    local name=$1 bin=$2 log res

    # ---------- A. 순차 MaxHistory+5 건 ----------
    next_port; log=$RAW/$name.A.log
    start_server "$bin" "$port" "$log" || return
    load "$port" $((MAX_HISTORY + 5)) 1 "$RAW/$name.A.resp"
    dump_history "$SPID" "$log"
    python3 tests/analyze.py "$RAW/$name.A.resp" "$log" $((MAX_HISTORY + 5)) "$MAX_HISTORY" > "$RAW/$name.A.kv"
    R[$name,A_rows]=$(kv "$RAW/$name.A.kv" history_rows)
    R[$name,A_head]=$(kv "$RAW/$name.A.kv" history_head)
    R[$name,A_exact]=$(kv "$RAW/$name.A.kv" history_exact_latest)
    R[$name,A_evicted]=$(kv "$RAW/$name.A.kv" history_old_evicted)
    R[$name,A_dup]=$(kv "$RAW/$name.A.kv" duplicates)
    kill -INT "$SPID"; wait "$SPID" 2>/dev/null

    # ---------- B. 동시 N 건 × REPEAT ----------
    local dup_total=0 miss_total=0 exact_ok=0 malformed_total=0 resp_total=0 t_total=0
    for r in $(seq "$REPEAT"); do
        next_port; log=$RAW/$name.B$r.log
        start_server "$bin" "$port" "$log" || return
        local t0 t1
        t0=$(date +%s.%N)
        load "$port" "$N" "$C" "$RAW/$name.B$r.resp"
        t1=$(date +%s.%N)
        dump_history "$SPID" "$log"
        res=$RAW/$name.B$r.kv
        python3 tests/analyze.py "$RAW/$name.B$r.resp" "$log" "$N" "$MAX_HISTORY" > "$res"
        dup_total=$((dup_total + $(kv "$res" duplicates)))
        miss_total=$((miss_total + $(kv "$res" missing)))
        resp_total=$((resp_total + $(kv "$res" responses)))
        malformed_total=$((malformed_total + $(kv "$res" history_malformed_lines)))
        [ "$(kv "$res" history_exact_latest)" = yes ] && exact_ok=$((exact_ok + 1))
        t_total=$(echo "$t_total + $t1 - $t0" | bc -l)

        # ---------- C. 정상 종료 후 누수 (마지막 회차 기준이 아니라 매 회차 검사) ----------
        local id; id=$(shmid_of "$log")
        kill -INT "$SPID"; wait "$SPID" 2>/dev/null; sleep 0.2
        if shm_exists "$id"; then
            R[$name,C_leak]=$(( ${R[$name,C_leak]:-0} + 1 )); ipcrm -m "$id" 2>/dev/null
        else
            R[$name,C_leak]=${R[$name,C_leak]:-0}
        fi
    done
    R[$name,B_req]=$((N * REPEAT))
    R[$name,B_resp]=$resp_total
    R[$name,B_dup]=$dup_total
    R[$name,B_miss]=$miss_total
    R[$name,B_exact]="$exact_ok/$REPEAT"
    R[$name,B_malformed]=$malformed_total
    R[$name,B_rps]=$(printf "%.0f" "$(echo "$N * $REPEAT / $t_total" | bc -l)")
    R[$name,B_sample]=$(kv "$RAW/$name.B1.kv" history_head)

    # ---------- D. 부모 SIGKILL ----------
    next_port; log=$RAW/$name.D.log
    start_server "$bin" "$port" "$log" || return
    load "$port" 20 5 /dev/null
    local id kids; id=$(shmid_of "$log"); kids=$(children_of_log "$log")
    kill -KILL "$SPID"; wait "$SPID" 2>/dev/null; sleep 1
    local alive=0
    # kill -0 은 좀비(Z)도 "존재"로 본다. 컨테이너처럼 PID 1 이 회수를 안 하면
    # 이미 죽은 자식이 좀비로 남으므로, /proc 상태가 Z 가 아닌 것만 센다.
    for k in $kids; do
        st=$(awk '{print $3}' "/proc/$k/stat" 2>/dev/null)
        [ -n "$st" ] && [ "$st" != Z ] && alive=$((alive + 1))
    done
    R[$name,D_orphans]=$alive
    for k in $kids; do kill -KILL "$k" 2>/dev/null; done; sleep 0.3
    if shm_exists "$id"; then
        R[$name,D_leak]="잔존 (shmid $id)"; ipcrm -m "$id" 2>/dev/null
    else
        R[$name,D_leak]="없음"
    fi
}

echo "running legacy ..."; run_suite legacy "$BIN_DIR/legacy_server"
echo "running improved ..."; run_suite improved "$BIN_DIR/server"

L=legacy; I=improved
{
echo "# 개선 전/후 비교 결과${TITLE_SUFFIX:-}"
echo
echo "- 실행: \`tests/compare.sh $N $C $REPEAT\` (빌드: \`$BIN_DIR\`)"
echo "- 환경: $(. /etc/os-release; echo "$PRETTY_NAME"), $(gcc --version | head -1), $(nproc) vCPU"
echo "- 공통 조건: StartProcess=$START_PROCESS, MaxHistory=$MAX_HISTORY, 클라이언트 curl (동시 $C개)"
echo "- 개선 전 = \`legacy/legacy_server.c\` (2023년 보고서 서술을 재구성), 개선 후 = \`src/server.c\`"
echo
echo "## A. MaxHistory 초과 시 교체 (순차 $((MAX_HISTORY + 5))건)"
echo "| 지표 | 개선 전 | 개선 후 | 기대값 |"
echo "|---|---|---|---|"
echo "| 부모가 본 기록 수 | ${R[$L,A_rows]} | ${R[$I,A_rows]} | $MAX_HISTORY |"
echo "| 최신순 앞 5개 No. | ${R[$L,A_head]} | ${R[$I,A_head]} | 15,14,13,12,11 |"
echo "| 정확히 최근 $MAX_HISTORY건(No.$((MAX_HISTORY + 5))~6)인가 | ${R[$L,A_exact]} | ${R[$I,A_exact]} | yes |"
echo "| No.1~5가 제거되었나 | ${R[$L,A_evicted]} | ${R[$I,A_evicted]} | yes |"
echo "| 응답 No. 중복 | ${R[$L,A_dup]} | ${R[$I,A_dup]} | 0 |"
echo
echo "## B. 동시 요청 ($N건 × $REPEAT회 = ${R[$I,B_req]}건)"
echo "| 지표 | 개선 전 | 개선 후 | 기대값 |"
echo "|---|---|---|---|"
echo "| 성공 응답 | ${R[$L,B_resp]} | ${R[$I,B_resp]} | ${R[$I,B_req]} |"
echo "| No. 중복 (건) | ${R[$L,B_dup]} | ${R[$I,B_dup]} | 0 |"
echo "| No. 누락 (1..N 중 없는 번호) | ${R[$L,B_miss]} | ${R[$I,B_miss]} | 0 |"
echo "| 부모가 본 기록 = 정확히 최근 $MAX_HISTORY건 | ${R[$L,B_exact]} | ${R[$I,B_exact]} | $REPEAT/$REPEAT |"
echo "| 깨진(형식 불일치) 기록 줄 | ${R[$L,B_malformed]} | ${R[$I,B_malformed]} | 0 |"
echo "| 1회차 부모 출력 앞 5개 No. | ${R[$L,B_sample]} | ${R[$I,B_sample]} | $N,$((N-1)),... |"
echo "| 처리량 (req/s, curl 포함) | ${R[$L,B_rps]} | ${R[$I,B_rps]} | - |"
echo
echo "## C/D. 종료 후 공유 메모리 누수 (\`ipcs -m\`)"
echo "| 지표 | 개선 전 | 개선 후 |"
echo "|---|---|---|"
echo "| 정상 종료(SIGINT) 후 남은 세그먼트 ($REPEAT회 중) | ${R[$L,C_leak]} | ${R[$I,C_leak]} |"
echo "| 부모 SIGKILL 1초 후 살아 있는 고아 자식 ($START_PROCESS개 중) | ${R[$L,D_orphans]} | ${R[$I,D_orphans]} |"
echo "| 부모 SIGKILL 후 공유 메모리 | ${R[$L,D_leak]} | ${R[$I,D_leak]} |"
} > "$REPORT"
cat "$REPORT"
