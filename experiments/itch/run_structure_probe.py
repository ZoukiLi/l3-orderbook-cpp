"""WSL/Linux：固定 CPU，轮换结构消融的运行顺序，保存每次原始计时。"""

import argparse
import csv
import hashlib
import os
import platform
import random
import statistics
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpu", type=int, required=True)
    parser.add_argument("--repeats", type=int, default=7)
    parser.add_argument("--cxx", default="g++-14")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("--repeats must be positive")
    here = Path(__file__).resolve().parent
    output = args.output or (here / "results")
    output.mkdir(exist_ok=True, parents=True)
    os.sched_setaffinity(0, {args.cpu})

    # 两个可执行文件的编译命令只相差线性扫描开关；哈希表测试使用默认版。
    flags = ["-std=c++20", "-O3", "-DNDEBUG", "-march=native", "-Wall", "-Wextra"]
    env = [
        platform.platform(),
        subprocess.check_output([args.cxx, "--version"], text=True).splitlines()[0],
        f"flags={' '.join(flags)} cpu={args.cpu} repeats={args.repeats} order_seed=26011",
        next((s for s in Path("/proc/cpuinfo").read_text().splitlines() if s.startswith("model name")), ""),
    ]
    for name in ("fast_book.hpp", "book_index.hpp", "structure_probe.cpp", "run_structure_probe.py"):
        env.append(f"sha256 {name} {hashlib.sha256((here / name).read_bytes()).hexdigest()}")
    (output / "structure_env.txt").write_text("\n".join(env) + "\n")
    variants = [
        (impl, "ladder", str(gap)) for impl in ("bitmap", "linear") for gap in (1, 256, 4096)
    ] + [("bitmap", impl, pattern) for impl, pattern in (
        ("flat", "lookup"), ("std", "lookup"), ("flat", "churn"), ("std", "churn"), ("node", "churn"),
    )]
    results = {variant: [] for variant in variants}
    order = random.Random(26011)
    with tempfile.TemporaryDirectory(prefix="itch-structure-") as temp:
        binaries = {}
        for impl in ("bitmap", "linear"):
            binaries[impl] = Path(temp) / impl
            switch = ["-DITCH_BOOK_LINEAR_BEST=1"] if impl == "linear" else []
            subprocess.run([args.cxx, *flags, *switch, here / "structure_probe.cpp", "-o", binaries[impl]], check=True)

        with (output / "structure_samples.csv").open("w", newline="") as f:
            writer = csv.writer(f)
            writer.writerow(["round", "position", "binary", "probe", "workload", "operations", "total_ns",
                             "ns_per_operation", "checksum"])
            for repeat in range(args.repeats):
                order.shuffle(variants)
                for position, key in enumerate(variants):
                    impl, probe, workload = key
                    raw = subprocess.check_output([binaries[impl], probe, workload], text=True).strip()
                    operations, total_ns, checksum = map(int, raw.split(","))
                    timing = total_ns / operations
                    results[key].append(timing)
                    writer.writerow([repeat + 1, position + 1, *key, operations, total_ns, f"{timing:.5f}", checksum])
                f.flush()
    for key, samples in results.items():
        print(f"{'/'.join(key):25s} median {statistics.median(samples):8.2f}  "
              f"range [{min(samples):.2f}, {max(samples):.2f}] ns/op")


if __name__ == "__main__":
    main()
