#!/usr/bin/env bash
# 在含 matcher_bench 的构建目录运行：bash ../../experiments/matcher/profile.sh 10 profile
set -eu
cpu=${1:?logical CPU}
out=${2:-profile}
mkdir -p "$out"

# 堆检查与 CPU 计时分开。两次均预热 200 块，用总分配数之差扣除相同的启动和预热。
if [[ ${3:-cpu} == heap ]]; then
    for version in v1 reuse linked hash v2; do
        for blocks in 200 400; do
            "${VALGRIND:-valgrind}" --tool=dhat --num-callers=16 --dhat-out-file="$out/$version-$blocks.heap.json" \
                ./matcher_bench throughput "$version" mixed "$blocks"
        done
    done
    exit 0
fi

# 延长同一进程中的正式回放，减少预热和进程启动在采样中的占比。
for scene in mixed deep; do
    blocks=160000
    if [[ $scene == deep ]]; then blocks=22000; fi
    for version in v1 v2; do
        prefix="$out/$scene-$version"
        taskset -c "$cpu" perf record --no-buildid-cache -F 997 -e cpu-clock:u --call-graph fp \
            -o "$prefix.data" -- ./matcher_bench throughput "$version" "$scene" "$blocks"
        perf report --stdio --no-children -g none --percent-limit 0.5 -i "$prefix.data" > "$prefix.perf.txt"
    done
done

for version in v1 v2; do
    taskset -c "$cpu" perf stat -r 3 -e task-clock:u,context-switches,cpu-migrations,page-faults,cycles:u,instructions:u,cache-misses:u \
        -o "$out/$version.stat.txt" -- ./matcher_bench throughput "$version" mixed 60000
done
