#!/usr/bin/env bash
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
buildroot=${ITCH_PROFILE_DIR:-/tmp/itch-tuning}
binary=${ITCH_BINARY:-"$buildroot/build/itch_fast_replay"}
cpu=${ITCH_PROFILE_CPU:-10}
out=${ITCH_RESULTS:-"$here/../../.cache/itch/profile"}
mkdir -p "$buildroot" "$out"
python3 "$here/workload.py" generate "$buildroot/profile-input.itch" \
    --events 20000 --live 256 --seed 7 --other-every 5
# 已安装 Valgrind 时可以使用系统头文件；也支持从官方 deb 解到用户临时目录。
flags=()
if [[ -d "$buildroot/profile-tools/usr/include/valgrind" ]]; then
    flags+=("-I$buildroot/profile-tools/usr/include")
    export VALGRIND_LIB="$buildroot/profile-tools/usr/libexec/valgrind"
    valgrind="$buildroot/profile-tools/usr/bin/valgrind"
else
    valgrind=valgrind
fi
"${CXX:-g++-14}" -std=c++20 -O3 -DNDEBUG -g -march=x86-64-v3 -pthread -DITCH_CACHEGRIND \
    "${flags[@]}" "$here/fast_replay.cpp" -o "$buildroot/profile-replay"
python3 "$here/profile.py" "$binary" "$buildroot/profile-input.itch" "$out" \
    --model-binary "$buildroot/profile-replay" --valgrind "$valgrind" --cpu "$cpu"
