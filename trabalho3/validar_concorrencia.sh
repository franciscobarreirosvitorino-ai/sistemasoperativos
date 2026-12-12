#!/usr/bin/env bash
# Executar: bash validar_concorrencia.sh
# Verifica as 15 combinacoes e mais dois testes com 1 e 3 cores.
set -Eeuo pipefail
cd "$(dirname "$0")"
show_failure() {
    local status=$?
    echo 'O teste falhou. Registo do teste:' >&2
    if [[ -n "${log:-}" && -f "$log" ]]; then cat "$log" >&2; fi
    exit "$status"
}
trap show_failure ERR
check_case() {
    local sched="$1" vm="$2" cores="$3"
    local log="logs/teste-$sched-$vm-$cores.log"
    mkdir -p logs
    printf 'A testar %s %s com %s cores...\n' "$sched" "$vm" "$cores"
    timeout 25s bash run_concorrente.sh "$sched" "$vm" "$cores" > "$log" 2>&1
    if grep -Eq 'ERROR|Invalid|malformed|Sanitizer' "$log"; then cat "$log"; return 1; fi
    grep -q 'All worker threads joined' "$log"
    [[ $(grep -c 'BLOCK_DONE' "$log") == 3 ]]
    [[ $(grep -c 'STOP_RUNNING' "$log") == 6 ]]
    [[ $(grep -c 'core_worker .* started' "$log") == "$cores" ]]
    grep 'stats:' "$log" | tail -1 | grep -q 'accesses=24 '
    if [[ "$sched" == FIFO ]]; then
        if grep -q 'PREEMPTED' "$log"; then return 1; fi
    else
        grep -q 'PREEMPTED' "$log"
    fi
    if [[ "$sched" == MLFQ ]]; then
        grep -q 'level=1' "$log"
        grep -q 'level=2' "$log"
    fi
    # Cada processo ocupa no maximo um core. Cada core executa um processo.
    awk -v expected="$cores" '
        /^\[core [0-9]+\] t=/ {
            core=$2; sub(/\]/, "", core)
            split($4, field, "="); pid=field[2]
            if ($5 == "START_RUNNING") {
                if ((core in active) || (pid in running)) exit 1
                active[core]=pid; running[pid]=1; count++
                if (count > maximum) maximum=count
            } else if ($5 == "STOP_RUNNING" || $5 == "PREEMPTED") {
                if (!(core in active) || active[core] != pid) exit 1
                delete active[core]; delete running[pid]; count--
            }
        }
        END { if (count != 0 || maximum != expected) exit 1 }
    ' "$log"
    printf 'PASS %s %s cores=%s\n' "$sched" "$vm" "$cores"
}
for sched in FIFO RR MLFQ; do
    for vm in FIFO RANDOM LRU NRU CLOCK; do
        check_case "$sched" "$vm" 2
    done
done
check_case RR LRU 1
check_case MLFQ CLOCK 3
echo 'Todos os 17 testes de concorrencia passaram.'
