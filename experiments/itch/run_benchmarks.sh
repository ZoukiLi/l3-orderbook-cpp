#!/usr/bin/env bash
set -euo pipefail
# 从任意目录执行。构建、验证不计入计时；三个输入顺序运行以免相互争抢两个核。
here=$(cd "$(dirname "$0")" && pwd)
project=$(cd "$here/../.." && pwd)
data=${ITCH_DATA:-"$project/../.local/market-data/nasdaq-itch-20190130"}
build=${ITCH_BUILD:-/tmp/itch-tuning/build}
out=${ITCH_RESULTS:-"$project/.cache/itch/results"}
writer=${ITCH_WRITER:-2}
reader=${ITCH_READER:-4}
cmake -S "$project" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_COMPILER="${CXX:-g++-14}" '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -DNDEBUG -march=native -g'
cmake --build "$build" --target itch_fast_replay itch_fast_test itch_downstream_demo -j3
ctest --test-dir "$build" -R itch_fast_l1_l2_l3 --output-on-failure
real="$data/AAPL-first-16777216-gzip-bytes.itch"
market="$data/all-first-16777216-gzip-bytes.itch"
mixed="$data/AAPL-synthetic-120000.itch"
"$build/itch_fast_test" "$real" AAPL
"$build/itch_fast_test" "$market" AAPL
"$build/itch_downstream_demo" "$data/AAPL-first-4000000-gzip-bytes.itch"
bench=(python3 "$here/benchmark.py" "$build/itch_fast_replay")
"${bench[@]}" "$real" "$out/replay-aapl.jsonl" --rounds 7 --passes 32 --sample 1 --writer "$writer" --reader "$reader"
"${bench[@]}" "$market" "$out/replay-market.jsonl" --rounds 7 --passes 3 --sample 1 --writer "$writer" --reader "$reader"
"${bench[@]}" "$mixed" "$out/replay-mixed.jsonl" --rounds 8 --passes 1 --sample 8 --writer "$writer" --reader "$reader"
