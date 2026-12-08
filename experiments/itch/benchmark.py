"""随机交错实验顺序，每个配置用新进程。JSONL 留下每次原始结果，TSV 汇总各轮中位数。"""
import argparse
import hashlib
import json
import random
import statistics
import subprocess
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("corpus", type=Path)
    parser.add_argument("output", type=Path, help="输出 JSONL，同时生成同名 TSV")
    parser.add_argument("--symbol", default="AAPL")
    parser.add_argument("--writer", type=int, default=2)
    parser.add_argument("--reader", type=int, default=4)
    parser.add_argument("--rounds", type=int, default=7)
    parser.add_argument("--passes", type=int, default=1)
    parser.add_argument("--sample", type=int, default=8)
    args = parser.parse_args()
    if min(args.rounds, args.passes, args.sample) < 1:
        parser.error("rounds, passes and sample must be positive")

    variants = {"reference": ["--reference"], "scalar": [], "simd": ["--simd"],
                "hints": ["--hints"], "simd_hints": ["--simd", "--hints"],
                "scalar_inline": ["--inline"]}
    rng = random.Random(42165)
    rows = []
    expected = None
    sha = hashlib.sha256(args.corpus.read_bytes()).hexdigest()
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w") as raw:
        for rep in range(args.rounds):
            cases = [(v, s) for v in variants for s in (0, args.sample)]
            rng.shuffle(cases)
            for variant, stride in cases:
                cmd = [str(args.binary.resolve()), str(args.corpus), args.symbol,
                       "--writer", str(args.writer), "--reader", str(args.reader),
                       "--sample", str(stride), "--sample-phase", str(rep),
                       "--passes", str(args.passes), *variants[variant]]
                out = json.loads(subprocess.check_output(cmd, text=True))
                state = (out["updates"], out["digest"], out["bid"], out["ask"])
                if expected is not None and expected != state:
                    raise RuntimeError(f"mismatched downstream state: {variant}")
                expected = state
                row = dict(round=rep + 1, variant=variant, stride=stride, writer=args.writer,
                           reader=args.reader, corpus=args.corpus.name, sha256=sha, **out)
                raw.write(json.dumps(row, separators=(",", ":")) + "\n")
                raw.flush()
                rows.append(row)
            print(f"{args.corpus.name}: round {rep+1}/{args.rounds}", flush=True)

    def med(items):
        return statistics.median(items)

    with args.output.with_suffix(".tsv").open("w") as summary:
        print("variant", "writer_M_updates/s", "drained_M_updates/s", "M_frames/s", "pub_p50_ns", "pub_p99_ns", "pub_p999_ns",
              "observed_p50_ns", "observed_p99_ns", "min_rate", "max_rate", sep="\t", file=summary)
        for variant in variants:
            batch = [r for r in rows if r["variant"] == variant and not r["stride"]]
            timed = [r for r in rows if r["variant"] == variant and r["stride"]]
            rates = [1000*r["updates"]*r["passes"]/r["writer_ns"] for r in batch]
            drained = [1000*r["updates"]*r["passes"]/r["drained_ns"] for r in batch]
            frames = [1000*r["frames"]*r["passes"]/r["writer_ns"] for r in batch]
            q = [med(r[field][pct] for r in timed) for field, pct in
                 (("publish_ns","p50"),("publish_ns","p99"),("publish_ns","p999"),
                  ("observe_ns","p50"),("observe_ns","p99"))]
            print(variant, f"{med(rates):.3f}", f"{med(drained):.3f}", f"{med(frames):.3f}",
                  *q, f"{min(rates):.3f}", f"{max(rates):.3f}",
                  sep="\t", file=summary)


if __name__ == "__main__":
    main()
