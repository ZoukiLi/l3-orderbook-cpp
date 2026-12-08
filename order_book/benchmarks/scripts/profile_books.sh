#!/usr/bin/env bash
# 用法：bash profile_books.sh 行情文件 构建目录 输出目录 绑核编号 胜出窗口 [FIFO名称 ...]
set -euo pipefail
export LC_ALL=C
data=$(realpath "$1")
build=$(realpath "$2")
out=$3
cpu=$4
width=$5
shift 5
mkdir -p "$out" "$build/perf"
{
    uname -srmo
    perf version
    lscpu
    cat /proc/sys/kernel/perf_event_paranoid
    ls /sys/bus/event_source/devices
} > "$out/environment.txt"
# 是否真能计数必须看输出；有的内核会返回 0，同时报告 <not supported>。
perf stat -o "$out/pmu-probe.txt" -e cycles:u,instructions:u,cache-misses:u -- true || true
if grep -Eq '<not (supported|counted)>|[Pp]ermission|[Ee]rror' "$out/pmu-probe.txt"; then
    events=task-clock,context-switches,cpu-migrations,page-faults
else
    events=task-clock,context-switches,cpu-migrations,page-faults,cycles:u,instructions:u,cache-misses:u
fi
for name in "$@"; do
    exe="$build/common_replay"
    w=$width
    book=$name
    if [[ $name == linked-* ]]; then w=${name#linked-}; book=linked; fi
    if [[ $name == itch5 ]]; then exe="$build/upstream_replay"; w=1024; fi
    if [[ $name == v2 ]]; then w=1024; fi
    cmd=("$exe" "$data" "$book" "$w" bbo all)
    # stat 计整个进程。进程内的纯回放秒数独立写到 CSV。
    taskset -c "$cpu" perf stat -r 3 -o "$out/$name-stat.txt" -e "$events" -- \
        "${cmd[@]}" > "$out/$name-stat-runs.csv"
    # 用户态 CPU 时钟采样；保留帧指针可回溯调用栈。二进制样本留在构建目录。
    taskset -c "$cpu" perf record -F 997 -e cpu-clock:u --call-graph fp \
        -o "$build/perf/$name.data" -- "${cmd[@]}" > "$out/$name-record-run.csv"
    perf report -i "$build/perf/$name.data" --stdio --no-children -g none \
        --percent-limit 0.5 -n --sort dso,symbol > "$out/$name-self.txt"
    perf report -i "$build/perf/$name.data" --stdio --children -g none \
        --percent-limit 3 -n --sort dso,symbol > "$out/$name-children.txt"
    if [[ $name == linked ]] && grep -Fq 'OrderBook<itch::book::v3::Intrusive>::best() const' "$out/$name-self.txt"; then
        perf annotate --stdio -i "$build/perf/$name.data" \
            -s 'itch::book::v3::OrderBook<itch::book::v3::Intrusive>::best() const' \
            > "$out/linked-best-annotate.txt"
    fi
done
