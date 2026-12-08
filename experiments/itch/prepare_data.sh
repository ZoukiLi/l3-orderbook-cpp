#!/usr/bin/env bash
set -euo pipefail

# 默认下载官方归档的前 16 MiB；离线时可传入已下载的同一段压缩字节。
here=$(cd "$(dirname "$0")" && pwd)
project=$(cd "$here/../.." && pwd)
data=${ITCH_DATA:-"$project/../.local/market-data/nasdaq-itch-20190130"}
mkdir -p "$data"
check_inputs() (
    cd "$data"
    sha256sum -c <<'HASHES'
e9fefbc6fb53c431dd8765fd2e4cace972b3d82aa3aa03980d1a061b59fbc846  AAPL-first-4000000-gzip-bytes.itch
dfdf8e1c581b5ab7c9f9db0dd9928a6174ec0a6f321f002081e14ef81293289f  AAPL-first-16777216-gzip-bytes.itch
85f8d54e59d9c5f2a2c10611378539d27be51ba50a825b76f7e98f65024507e4  all-first-16777216-gzip-bytes.itch
5eff9b859baed6b94812d6562b76f65fe006736a433d112f4388880a641a3877  AAPL-synthetic-120000.itch
HASHES
)
if check_inputs >/dev/null 2>&1; then
    echo "Verified all four ITCH inputs in $data"
    exit 0
fi
tmpdir=$(mktemp -d)
trap 'rm -f -- "$tmpdir/prefix.gz.part" "$tmpdir/first4M.gz.part"; rmdir -- "$tmpdir"' EXIT
prefix=${1:-"$tmpdir/prefix.gz.part"}
if (( $# == 0 )); then
    curl -fL --retry 3 --range 0-16777215 --max-filesize 16777216 \
        https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz -o "$prefix"
fi
printf '%s  %s\n' fed811b6e4ec65a92dc3cc83e0a128bc090f4368715a0a10e7e91189a289ebbe "$prefix" | sha256sum -c
head -c 4000000 "$prefix" > "$tmpdir/first4M.gz.part"
python3 "$here/workload.py" extract "$data/AAPL-first-4000000-gzip-bytes.itch" "$tmpdir/first4M.gz.part"
python3 "$here/workload.py" extract "$data/AAPL-first-16777216-gzip-bytes.itch" "$prefix"
python3 "$here/workload.py" extract "$data/all-first-16777216-gzip-bytes.itch" "$prefix" --all-symbols
python3 "$here/workload.py" generate "$data/AAPL-synthetic-120000.itch" --events 120000 --live 2048 --seed 7 --other-every 5
check_inputs
