#!/usr/bin/env bash
set -euo pipefail

if ! command -v perf >/dev/null 2>&1; then
  echo "[perf] 'perf' not found. Install linux-tools or perf package." >&2
  exit 1
fi

if [ "$#" -lt 1 ]; then
  echo "Usage: $0 <command> [args...]" >&2
  exit 2
fi

echo "[perf] stat:"
perf stat -d -- "$@"

echo ""
echo "[perf] record:"
perf record -F 99 -g -- "$@"
echo "[perf] recorded. Run: perf report"
