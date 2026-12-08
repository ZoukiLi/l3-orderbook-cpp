"""记录 perf 权限/实测计数，以及仅圈定回放热循环的 Cachegrind 模型计数。"""
import argparse
from pathlib import Path
import os
import subprocess
import tempfile


def capture(command, **kwargs):
    return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, **kwargs)


def profile_perf(args):
    command = ["perf", "stat", "-x", ";", "-e",
               "cycles,instructions,branches,branch-misses,cache-references,cache-misses,"
               "task-clock,context-switches,cpu-migrations,page-faults",
               "--", str(args.binary), str(args.corpus), "AAPL", "--writer", str(args.cpu),
               "--inline", "--sample", "0", "--passes", "9"]
    pieces = ["perf command: " + " ".join(command)]
    for probe in (["uname", "-a"], ["lscpu", "-C"], ["perf", "version"],
                  ["cat", "/proc/sys/kernel/perf_event_paranoid"], ["ls", "/sys/bus/event_source/devices"]):
        pieces.append("$ " + " ".join(probe) + "\n" + capture(probe).stdout)
    result = capture(command)
    pieces.append(f"perf exit={result.returncode}\n{result.stdout}")
    (args.output / "perf-stat.txt").write_text("\n".join(pieces))


def profile_model(args):
    rows, hot = [], []
    expected = None
    for name, flags in (("reference", ["--reference"]), ("scalar", []), ("hints", ["--hints"]),
                        ("simd", ["--simd"]), ("simd_hints", ["--simd", "--hints"])):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp) / "cachegrind.out"
            cmd = [args.valgrind, "--tool=cachegrind", "--instr-at-start=no", "--cache-sim=yes",
                   "--branch-sim=yes", f"--cachegrind-out-file={data}", str(args.model_binary),
                   str(args.corpus), "AAPL", "--writer", str(args.cpu), "--inline", "--sample", "0",
                   "--warmup", "0", "--passes", "1", *flags]
            result = capture(cmd, env=os.environ.copy())
            (args.output / f"cachegrind-{name}.txt").write_text(result.stdout)
            result.check_returncode()
            totals, functions = {}, {}
            origin = fn = ""
            for line in data.read_text().splitlines():
                if line.startswith("events: "):
                    keys = line.split()[1:]
                elif line.startswith("summary: "):
                    totals = dict(zip(keys, map(int, line.split()[1:])))
                elif line.startswith("fn="):
                    fn = line[3:]
                elif line.startswith("fl="):
                    origin = line[3:]
                elif line and line[0].isdigit():
                    site = (Path(origin).name, fn)
                    functions[site] = functions.get(site, 0) + int(line.split()[1])
            if not totals.get("Ir"):
                raise RuntimeError("no in-scope instructions: build with -DITCH_CACHEGRIND")
            if expected is not None and list(totals) != expected:
                raise RuntimeError("cachegrind events changed")
            expected = list(totals)
            rows.append([name, *totals.values()])
            for (file, symbol), instructions in sorted(functions.items(), key=lambda kv: -kv[1])[:8]:
                hot.append([name, str(instructions), file, symbol])
    (args.output / "cachegrind.tsv").write_text("\n".join("\t".join(map(str, row))
        for row in [["variant", *expected], *rows]) + "\n")
    (args.output / "hot-instructions.tsv").write_text("\n".join("\t".join(row)
        for row in [["variant", "Ir", "file", "function"], *hot]) + "\n")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("binary", type=Path)
    p.add_argument("corpus", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--model-binary", type=Path, help="用 -DITCH_CACHEGRIND 编译的程序")
    p.add_argument("--valgrind", default="valgrind")
    p.add_argument("--cpu", type=int, default=10)
    a = p.parse_args()
    a.output.mkdir(parents=True, exist_ok=True)
    profile_perf(a)
    if a.model_binary:
        profile_model(a)
