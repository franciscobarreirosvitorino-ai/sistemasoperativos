#!/usr/bin/env bash
# Uso: bash run_cenario.sh CENARIO [ESCALONADOR] [MEMORIA] [CORES]
# Cenarios: concorrente, memoria, bloqueio, mlfq.
set -euo pipefail
cd "$(dirname "$0")"
scenario="${1:-concorrente}"
case "$scenario" in
    concorrente)
        files=(cenarios/concorrente_{a,b,c}.csv)
        default_sched=RR
        default_cores=2
        ;;
    memoria)
        files=(cenarios/memoria.csv)
        default_sched=FIFO
        default_cores=1
        ;;
    bloqueio)
        files=(cenarios/bloqueio.csv)
        default_sched=FIFO
        default_cores=2
        ;;
    mlfq)
        files=(cenarios/mlfq_{a,b}.csv)
        default_sched=MLFQ
        default_cores=1
        ;;
    *)
        echo 'Uso: bash run_cenario.sh concorrente|memoria|bloqueio|mlfq [FIFO|RR|MLFQ] [FIFO|RANDOM|LRU|NRU|CLOCK] [cores]' >&2
        exit 1
        ;;
esac
sched="${2:-$default_sched}"
vm="${3:-FIFO}"
cores="${4:-$default_cores}"
case "$sched" in FIFO|RR|MLFQ) ;; *) echo 'Escalonador invalido.' >&2; exit 1 ;; esac
case "$vm" in FIFO|RANDOM|LRU|NRU|CLOCK) ;; *) echo 'Algoritmo de memoria invalido.' >&2; exit 1 ;; esac
if [[ ! "$cores" =~ ^[1-9][0-9]*$ ]]; then echo 'Numero de cores invalido.' >&2; exit 1; fi
for program in ossim application; do
    if [[ ! -x "./build/$program" ]]; then
        echo "Falta compilar build/$program. Executa: cmake -S . -B build && cmake --build build" >&2
        exit 1
    fi
done
for file in "${files[@]}"; do
    if [[ ! -f "$file" ]]; then echo "Falta o cenario $file" >&2; exit 1; fi
done

# Cada teste tem a sua pasta para preservar os registos anteriores.
mkdir -p logs
log_dir=$(mktemp -d "logs/$scenario-$sched-$vm-$cores-XXXXXX")
clients=()
server_pid=''
cleanup() {
    for pid in "${clients[@]}"; do kill "$pid" 2>/dev/null || true; done
    for pid in "${clients[@]}"; do wait "$pid" 2>/dev/null || true; done
    if [[ -n "$server_pid" ]]; then
        kill -TERM "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
./build/ossim --cores "$cores" --sched "$sched" --vm "$vm" \
    --vpages 5 --pframes 4 --threshold 1 > "$log_dir/ossim.log" 2>&1 &
server_pid=$!
ready=0
for ((attempt=0; attempt<100; attempt++)); do
    if ! kill -0 "$server_pid" 2>/dev/null; then
        cat "$log_dir/ossim.log"
        exit 1
    fi
    if grep -q 'server listening' "$log_dir/ossim.log"; then ready=1; break; fi
    sleep 0.05
done
if (( ! ready )); then echo 'O simulador nao ficou pronto.' >&2; exit 1; fi
for file in "${files[@]}"; do
    name=$(basename "$file" .csv)
    ./build/application "$file" > "$log_dir/$name.log" 2>&1 &
    clients+=("$!")
done
status=0
for pid in "${clients[@]}"; do
    if ! wait "$pid"; then status=1; fi
done
clients=()
sleep 0.1
kill -TERM "$server_pid" 2>/dev/null || true
wait "$server_pid" || status=1
server_pid=''
cat "$log_dir/ossim.log"
if (( status != 0 )); then
    for file in "${files[@]}"; do
        name=$(basename "$file" .csv)
        cat "$log_dir/$name.log"
    done
fi
echo "Registos deste teste em $log_dir/"
exit "$status"
