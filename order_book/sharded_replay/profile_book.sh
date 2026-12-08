#!/usr/bin/env bash
set -eu
exe=$(realpath "${1:?book_pool_replay}")
day=${2:?prepared shards}
out=${3:?output directory}
mkdir -p "$out"
data=$(mktemp)
trap 'rm -f "$data"' EXIT
for mode in new private pmr shared google; do
    command=(taskset -c "${POOL_CPUS:-2,4,6,8}" "$exe" run "$day" "$mode" time)
    if [[ $mode == google ]]; then
        command=(env GLIBC_TUNABLES=glibc.pthread.rseq=0 LD_PRELOAD="${GOOGLE_POOL_LIB:?}" "${command[@]}")
    fi
    perf record -q -F 499 -e cpu-clock:u -g --call-graph fp -o "$data" -- "${command[@]}" >/dev/null
    perf report --stdio --no-children -g none --percent-limit 1 -i "$data" > "$out/$mode.txt"
    rm -f "$data"
done
