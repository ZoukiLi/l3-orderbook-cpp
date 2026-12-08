"""同口径比较旧 v3、新 v3、v2 和 itch5。例子见实验报告。"""
import argparse
import csv
import os
from pathlib import Path
import subprocess

from compare_books import COLUMNS


def main():
    args = argparse.ArgumentParser(description=__doc__)
    for key in ("file", "build", "old_binary", "output"):
        args.add_argument(key, type=Path)
    args.add_argument("--cpu", type=int, required=True)
    opt = args.parse_args()
    os.sched_setaffinity(0, {opt.cpu})
    opt.output.mkdir(parents=True, exist_ok=True)
    builds = {
        "old-v3": (opt.old_binary, "linked"),
        "new-v3": (opt.build / "common_replay", "linked"),
        "v2": (opt.build / "common_replay", "v2"),
        "itch5": (opt.build / "upstream_replay", "itch5"),
    }
    digests = {}
    with (opt.output / "runs.csv").open("w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["round", "variant", "width", "mode", "scope", *COLUMNS])

        def run(rep, variant, mode, scope, width=1024):
            exe, book = builds[variant]
            result = subprocess.check_output(
                [exe.resolve(), opt.file.resolve(), book, str(width), mode, scope], text=True)
            values = result.strip().split(",")
            row = dict(zip(COLUMNS, values, strict=True))
            key = (mode, scope)
            digest = tuple(row[k] for k in ("frames","updates","books","live","hash","depth_hash","checkpoints"))
            if digests.setdefault(key, digest) != digest:
                raise ValueError(f"{variant}: inconsistent {key} {digest}")
            writer.writerow([rep, variant, width, mode, scope, *values])
            f.flush()
            return float(row["seconds"])

        for variant in builds:
            run(0, variant, "verify", "all")
        for book in ("small4", "links", "deque"):
            builds[book] = (opt.build / "common_replay", book)
            run(0, book, "verify", "all", 64)
        # 各实现每种口径在每个执行位置出现一次，轮换先做 apply 或 bbo。
        variants = ["old-v3", "new-v3", "itch5", "v2"]
        for i in range(4):
            for mode in (("apply","bbo") if i % 2 == 0 else ("bbo","apply")):
                order = variants[i:] + variants[:i]
                if mode == "bbo":
                    order = order[::-1]
                times = [run(i+1, v, mode, "all") for v in order]
                print(i+1, mode, dict(zip(order, times)), flush=True)
        for i in range(3):
            for variant in variants[i:] + variants[:i]:
                run(i+1, variant, "latency", "AAPL")
    for variant in ("v2", "new-v3"):
        exe, book = builds[variant]
        trace = opt.build / "perf" / f"storage-{variant}.data"
        trace.parent.mkdir(exist_ok=True)
        subprocess.run(["perf","record","-F","997","-e","cpu-clock:u","--call-graph","fp",
                        "-o", trace, "--", exe, opt.file, book, "1024", "bbo", "all"],check=True)
        with (opt.output/f"{variant}-self.txt").open("w") as report:
            subprocess.run(["perf","report","-i",trace,"--stdio","--no-children","-g","none",
                            "--percent-limit","0.5","-n","--sort","dso,symbol"],stdout=report,check=True)


if __name__ == "__main__":
    main()
