"""同机单核、逐轮打乱顺序。先选窗口，再以相同窗口对照队列。输出每一次原始读数。"""
import argparse
import csv
import os
from pathlib import Path
import random
import statistics
import subprocess

COLUMNS = ("seconds frames updates books live hash depth_hash checkpoints recenters "
           "rss_kib p50_ns p99_ns p999_ns").split()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("build", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cpu", type=int, required=True)
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--symbol", default="AAPL")
    args = parser.parse_args()
    if args.rounds < 3:
        parser.error("use at least three independent rounds")
    os.sched_setaffinity(0, {args.cpu})
    args.output.mkdir(parents=True, exist_ok=True)
    rng = random.Random(20191230)
    widths = [64, 256, 1024, 4096]
    linked = [("linked", w) for w in widths]
    baselines = [("itch5", 1024), ("v2", 1024)]
    seen = {}
    with (args.output / "runs.csv").open("w", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["phase", "round", "book", "width", "mode", "scope", *COLUMNS])
        def run(phase, rep, book, width, mode, scope):
            binary = "upstream_replay" if book == "itch5" else "common_replay"
            cmd = [str(args.build.resolve()/binary), str(args.file), book, str(width), mode, scope]
            fields = subprocess.check_output(cmd, text=True).strip().split(",")
            if len(fields) != len(COLUMNS):
                raise ValueError(f"unexpected output: {fields}")
            row = dict(zip(COLUMNS,fields))
            key = (mode if mode != "latency" else "bbo",scope)
            signature = tuple(row[k] for k in ("frames","updates","books","live","hash","depth_hash","checkpoints"))
            if signature != seen.setdefault(key,signature):
                raise ValueError(f"{cmd}: disagreement {signature} vs {seen[key]}")
            writer.writerow([phase, rep, book, width, mode, scope, *fields])
            stream.flush()
            return float(row["seconds"])
        def series(phase, variants, mode="bbo", scope="all", rounds=None):
            times = {v: [] for v in variants}
            for rep in range(1,(args.rounds if rounds is None else rounds)+1):
                order = list(variants)
                rng.shuffle(order)
                for book,width in order:
                    times[(book,width)].append(run(phase,rep,book,width,mode,scope))
                print(f"{phase} {rep} complete", flush=True)
            return times

        # v1 提供独立数据结构作为参考。校验场次与速度测量分开。
        series("verify-window", [("v1",1024), *baselines, *linked], "verify", rounds=1)
        stage = series("window", [*baselines,*linked])
        winner = min(widths, key=lambda w: statistics.median(stage[("linked",w)]))
        print(f"selected width={winner} by median full-market apply+BBO", flush=True)
        (args.output/"width.txt").write_text(f"{winner}\n")
        fifos = [(name,winner) for name in ("linked","small4","deque","links")]
        series("verify-fifo",fifos[1:],"verify",rounds=1)
        series("fifo",fifos)
        finalists = [*baselines,*fifos]
        series("apply",finalists,"apply",rounds=3)
        series("single",finalists,"latency",args.symbol,rounds=3)
        series("decode",[("itch5",1024),("native-parser",1024)],"parse",rounds=3)
        print("all comparisons and checksums passed", flush=True)

if __name__ == "__main__":
    main()
