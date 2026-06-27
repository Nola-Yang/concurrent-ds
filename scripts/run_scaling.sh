#!/usr/bin/env bash
#
# Run the throughput sweeps and write tidy CSVs into results/.
#
#   ./scripts/run_scaling.sh [millis] [trials]
#
# Defaults: 2000 ms per run, 3 trials (median reported). Thread counts are
# derived from the machine's core count. Re-runnable: it rebuilds in Release and
# overwrites the CSVs.

set -euo pipefail
cd "$(dirname "$0")/.."

MILLIS="${1:-2000}"
TRIALS="${2:-3}"

# Thread sweep: powers of two up to the core count, plus the core count itself.
CORES="$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu)"
THREADS=()
t=1
while [ "$t" -lt "$CORES" ]; do THREADS+=("$t"); t=$((t * 2)); done
THREADS+=("$CORES")

echo ">> building (Release)…"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j >/dev/null

mkdir -p results

# median of N runs of a command that prints one CSV row; echoes the throughput
# (last field) of the median run, and appends that median row to $OUT.
median_run() {
  local out="$1"; shift
  local rows=() tputs=()
  for _ in $(seq 1 "$TRIALS"); do
    local row; row="$("$@")"
    rows+=("$row")
    tputs+=("${row##*,}")
  done
  # index of the median throughput
  local sorted; sorted="$(printf '%s\n' "${!tputs[@]}" | \
    while read -r i; do echo "${tputs[$i]} $i"; done | sort -n | awk '{print $2}')"
  local mid=$(( (TRIALS - 1) / 2 ))
  local pick; pick="$(echo "$sorted" | sed -n "$((mid + 1))p")"
  echo "${rows[$pick]}" >> "$out"
  echo "    median: ${rows[$pick]}"
}

# ---- counters: scaling across thread counts -------------------------------
CO=results/counters.csv
echo "type,threads,millis,increments,throughput" > "$CO"
echo ">> counters (millis=$MILLIS, trials=$TRIALS)"
for type in mutex atomic sharded approx; do
  for n in "${THREADS[@]}"; do
    echo "  $type x$n"
    median_run "$CO" ./build/counter_bench "$type" "$n" "$MILLIS"
  done
done

# ---- hash sets: scaling across thread counts (low contention) -------------
HS=results/hashset_scaling.csv
echo "type,threads,keyRange,tableSize,millis,ops,throughput" > "$HS"
echo ">> hash sets, scaling (range=1M, table=1000, millis=$MILLIS)"
for type in finegrained lockfree resizable; do
  for n in "${THREADS[@]}"; do
    echo "  $type x$n"
    median_run "$HS" ./build/hashset_bench "$type" "$n" "$MILLIS" 1000 1000000
  done
done

# ---- hash sets: contention sweep (fixed threads, vary key range) ----------
HC=results/hashset_contention.csv
echo "type,threads,keyRange,tableSize,millis,ops,throughput" > "$HC"
echo ">> hash sets, contention (threads=$CORES, table=1000, millis=$MILLIS)"
for type in finegrained lockfree resizable; do
  for range in 1000 10000 100000 1000000; do
    echo "  $type range=$range"
    median_run "$HC" ./build/hashset_bench "$type" "$CORES" "$MILLIS" 1000 "$range"
  done
done

echo ">> done. wrote:"
echo "   $CO"
echo "   $HS"
echo "   $HC"
