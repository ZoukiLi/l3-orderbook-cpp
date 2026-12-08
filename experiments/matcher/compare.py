"""在 Linux 上绑核、交错运行各个撮合版本，保存每轮原始计时。"""

import argparse
import csv
from pathlib import Path
import subprocess


def run(*args):
    return subprocess.check_output(args, text=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cpu", required=True, type=int)
    parser.add_argument("--rounds", default=5, type=int)
    args = parser.parse_args()
    command = ["taskset", "-c", str(args.cpu), str(args.binary.resolve())]
    variants = ["v1", "reuse", "linked", "hash", "v2"]
    args.output.mkdir(parents=True, exist_ok=True)
    with (args.output / "timings.csv").open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow(["scenario", "round", "variant", "path", "count", "ns_per_request", "p50_ns", "p99_ns"])
        for scenario in ["mixed", "deep"]:
            print(scenario, run(*command, "verify", "v2", scenario).strip(), flush=True)
            for n in range(args.rounds):
                # 每轮轮换首个运行版本，避免总让某一版遇上刚提频的 CPU。
                offset = n % len(variants)
                for variant in variants[offset:] + variants[:offset]:
                    fields = dict(x.split("=") for x in run(*command, "throughput", variant, scenario).split())
                    writer.writerow([scenario, n + 1, variant, "all", fields["requests"], fields["ns/request"], "", ""])
                    for line in run(*command, "latency", variant, scenario).splitlines():
                        path, *items = line.split()
                        fields = dict(x.split("=") for x in items)
                        writer.writerow([scenario, n + 1, variant, path, fields["n"], "", fields["p50_ns"], fields["p99_ns"]])
                out.flush()
                print(scenario, "round", n + 1, flush=True)


if __name__ == "__main__":
    main()
