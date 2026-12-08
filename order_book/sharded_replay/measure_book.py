"""Each measurement gets a new process; all variants replay identical raw ITCH bodies."""
import argparse
import csv
import json
import os
from pathlib import Path
import statistics
import subprocess
import time

p = argparse.ArgumentParser()
for name in ("binary", "day", "output"):
    p.add_argument(name, type=Path)
p.add_argument("--cpus", default="2,4,6,8")
p.add_argument("--runs", type=int, default=5)
p.add_argument("--audits", type=int, default=3)
p.add_argument("--modes", nargs="+", default=["new", "private", "pmr", "shared", "google",
                                              "uniform", "node-libc", "node-google"])
args = p.parse_args()
binary = args.binary.resolve(strict=True)
day = args.day.resolve(strict=True)
google_modes = {"google", "node-libc", "node-google"}
if google_modes.intersection(args.modes):
    if "GOOGLE_POOL_LIB" not in os.environ:
        p.error("set GOOGLE_POOL_LIB when measuring Google allocator modes")
    google_lib = Path(os.environ["GOOGLE_POOL_LIB"]).resolve(strict=True)
out = args.output
out.mkdir(parents=True, exist_ok=True)
(out / "meta.txt").write_bytes((day / "meta.txt").read_bytes())
modes = args.modes

# 把磁盘输入预热到 Linux 页缓存。子进程流式读取，文件页不会计入进程 RSS。
for path in sorted(day.glob("shard-*.bin")):
    with path.open("rb") as f:
        while f.read(2**20):
            pass

rows = []
for stage, count in [("time", args.runs), ("audit", args.audits)]:
    for trial in range(count):
        # 八个配置跑满八轮，每个配置在每个顺序位置各出现一次。
        indices = [0] + [((j+1)//2 if j%2 else -j//2) for j in range(1, len(modes))]
        order = [modes[(i+trial) % len(modes)] for i in indices]
        for mode in order:
            env = os.environ.copy()
            env["GLIBC_TUNABLES"] = "glibc.pthread.rseq=0"
            env.pop("LD_PRELOAD", None)
            if mode in google_modes:
                env["LD_PRELOAD"] = str(google_lib)
            command = ["taskset", "-c", args.cpus, str(binary), "run", str(day), mode, stage]
            proc = subprocess.Popen(command, env=env, stdout=subprocess.PIPE, text=True)
            anon = 0
            status = Path(f"/proc/{proc.pid}/status")
            while proc.poll() is None:
                try:
                    lines = status.read_text().splitlines()
                    if lines[0].split()[-1] == binary.name[:15]:
                        for line in lines:
                            if line.startswith("RssAnon:"):
                                anon = max(anon, int(line.split()[1]))
                                break
                except (FileNotFoundError, ProcessLookupError):
                    pass
                time.sleep(0.02)
            stdout, _ = proc.communicate()
            if proc.returncode: raise subprocess.CalledProcessError(proc.returncode, command)
            row = dict(stage=stage, trial=trial+1, anon_peak_kib=anon, **json.loads(stdout))
            if not row["verified"] or not anon: raise RuntimeError(row)
            rows.append(row)
        with (out / "runs.csv").open("w", newline="") as f:
            writer = csv.DictWriter(f, rows[0].keys())
            writer.writeheader()
            writer.writerows(rows)
        print(f"{stage} {trial+1}/{count} complete", flush=True)

with (out / "summary.csv").open("w", newline="") as f:
    w = csv.writer(f)
    w.writerow(["mode","median_s","min_s","max_s","M_updates_s","cpu_ns_per_update","peak_rss_MiB","peak_anon_MiB",
                "reserved_slots","carved_slots","pmr_upstream_MiB","upstream_calls","add_p99_ns","delete_p99_ns"])
    for mode in modes:
        timed = [r for r in rows if r["mode"] == mode and r["stage"] == "time"]
        audits = [r for r in rows if r["mode"] == mode and r["stage"] == "audit"]
        def med(name, data=timed):
            return statistics.median(r[name] for r in data)
        times = [r["seconds"] for r in timed]
        w.writerow([mode,med("seconds"),min(times),max(times),round(timed[0]["updates"]/med("seconds")/1e6,3),
                    med("worker_cpu_ns_per_update"),
                    round(med("rss_kib")/1024,3),round(med("anon_peak_kib")/1024,3),
                    med("reserved"),med("carved"),round(med("pmr_peak_bytes_sum")/2**20,3),
                    med("pmr_chunk_calls"),med("add_p99_ns",audits),med("del_p99_ns",audits)])
