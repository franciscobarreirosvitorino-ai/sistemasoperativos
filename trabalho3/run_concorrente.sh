#!/usr/bin/env bash
# Comando original preservado: bash run_concorrente.sh RR LRU 2
# Usa os tres cenarios concorrente_a, concorrente_b e concorrente_c.
set -euo pipefail
cd "$(dirname "$0")"
exec bash run_cenario.sh concorrente "${1:-RR}" "${2:-LRU}" "${3:-2}"
