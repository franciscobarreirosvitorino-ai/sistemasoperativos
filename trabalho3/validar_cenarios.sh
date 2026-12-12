#!/usr/bin/env bash
# Executar: bash validar_cenarios.sh
# Testa os novos cenarios com as ferramentas normais do DOLOS.
set -Eeuo pipefail
cd "$(dirname "$0")"
show_failure() {
    local status=$?
    echo 'O teste falhou. Registo do teste:' >&2
    if [[ -n "${log:-}" && -f "$log" ]]; then cat "$log" >&2; fi
    exit "$status"
}
trap show_failure ERR
mkdir -p logs
check_run() {
    local scenario="$1" sched="$2" vm="$3" cores="$4" accesses="$5"
    log="logs/validacao-$scenario-$sched-$vm-$cores.log"
    printf 'A testar %s %s %s com %s cores...\n' "$scenario" "$sched" "$vm" "$cores"
    timeout 20s bash run_cenario.sh "$scenario" "$sched" "$vm" "$cores" > "$log" 2>&1
    if grep -Eq 'ERROR|Invalid|malformed|Sanitizer' "$log"; then cat "$log"; return 1; fi
    grep -q 'All worker threads joined' "$log"
    grep 'stats:' "$log" | tail -1 | grep -q "accesses=$accesses "
}
for sched in FIFO RR MLFQ; do
    for vm in FIFO RANDOM LRU NRU CLOCK; do
        check_run memoria "$sched" "$vm" 1 13
        victim=$(grep '^VM .* evict ' "$log" | head -1)
        case "$vm" in
            FIFO|NRU|CLOCK) [[ "$victim" == *'vpn=1 '* ]] ;;
            LRU) [[ "$victim" == *'vpn=2 '* ]] ;;
            RANDOM) [[ "$victim" =~ vpn=[1-4][[:space:]] ]] ;;
        esac
        echo "PASS memoria $sched $vm"
    done
done
for cores in 1 2; do
    check_run bloqueio FIFO FIFO "$cores" 4
    [[ $(grep -c 'START_RUNNING' "$log") == 2 ]]
    [[ $(grep -c 'BLOCK_DONE' "$log") == 1 ]]
    # O primeiro burst termina, os cores esperam durante o bloqueio e retomam.
    awk '
        /STOP_RUNNING/ { stopped=1 }
        /WAIT_READY/ && stopped && !done { waited=1 }
        /BLOCK_DONE/ { done=1 }
        /START_RUNNING/ && done { resumed=1 }
        END { if (!waited || !resumed) exit 1 }
    ' "$log"
    echo "PASS bloqueio cores=$cores"
done
check_run mlfq MLFQ FIFO 1 4
grep -q 'PREEMPTED level=1' "$log"
grep -q 'PREEMPTED level=2' "$log"
[[ $(grep -c 'STOP_RUNNING' "$log") == 2 ]]
awk '
    /MLFQ_BOOST/ { boosted=1 }
    /START_RUNNING level=0/ && boosted { promoted=1 }
    END { if (!promoted) exit 1 }
' "$log"
echo 'PASS MLFQ com promocao apos 5 segundos'
echo 'Todos os 18 testes dos novos cenarios passaram.'
