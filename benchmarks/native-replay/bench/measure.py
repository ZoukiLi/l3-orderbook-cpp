"""Replay the full Nasdaq BX 2019-12-30 file. Run from an otherwise idle machine."""
import argparse
import csv
import gzip
import hashlib
import math
import os
from pathlib import Path
import random
import shutil
from statistics import median
import subprocess
import tempfile

EXPECTED = {
    3000000: (2566480, 6694, 45706, 5705601574096701217),
    15000000: (13567246, 7072, 55784, 10001769770511079942),
    29156757: (26748132, 7380, 0, 12087623262215339621),
}
COLUMNS = "seconds frames updates books live digest cpu_s voluntary_csw involuntary_csw peak_rss_KiB".split()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("native", "reference", "latency", "pins", "input", "out"):
        p.add_argument("--" + key, type=Path, required=True)
    p.add_argument("--prefix", type=Path, action="append", default=[])
    p.add_argument("--parser-cpu", default="2")
    p.add_argument("--worker-cpus", default="3,6,0,8,9,10,11,12")
    p.add_argument("--rounds", type=int, default=9)
    a = p.parse_args()
    cores = a.worker_cpus.split(",")
    if len(set(cores+[a.parser_cpu])) != len(cores)+1 or a.rounds<1:
        p.error("choose distinct CPUs and at least one timed round")
    with a.input.open("rb") as f:
        if hashlib.file_digest(f,"sha256").hexdigest() != "65f68ea3b8a859c7ceeef81730b4d5ed3ee6d3b755b8df80c6573f56b7056a9a":
            p.error("input digest does not match the full reference session")
    a.out.mkdir(parents=True,exist_ok=True)
    def replay(file, case, **env):
        exe, mode, n = case
        batch = 1 if mode in ("fixed","direct") else 4096
        proc = subprocess.run(["taskset","-c",a.parser_cpu,"env","LD_PRELOAD="+str(a.pins.resolve()),
            "REPLAY_WORKER_CPUS="+",".join(cores[:n]),exe.resolve(),file,mode,str(n),str(batch)],
            text=True,capture_output=True,env=dict(os.environ,**env),timeout=60)
        if proc.returncode or f"pinned-workers={n}" not in proc.stderr:
            raise RuntimeError(proc.stderr)
        result=proc.stdout.strip().split(",")
        frames=int(result[1])
        if len(result)!=len(COLUMNS) or tuple(map(int,result[2:6]))!=EXPECTED[frames]:
            raise RuntimeError((case,result))
        return [mode,n,batch,*result]

    n=len(cores)
    cases=[(a.native,"direct",0), (a.native,"fifo",n), (a.reference,"fixed",n)]
    cases += [(a.native,"striped",k) for k in sorted({1,min(2,n),min(4,n),n})]
    rng=random.Random(12731)
    cols=["round","position","mode","workers","batch",*COLUMNS]
    with (a.out/"checks.csv").open("w") as f:
        w=csv.writer(f);w.writerow(["file",*cols[2:]])
        for file in a.prefix:
            for case in cases:
                w.writerow([file.name,*replay(file,case)])
    groups={}
    with (a.out/"wall.csv").open("w") as f:
        w=csv.writer(f);w.writerow(cols)
        for r in range(a.rounds+1):
            rng.shuffle(cases)
            for pos,case in enumerate(cases):
                row=replay(a.input,case); w.writerow([r,pos,*row]); f.flush()
                if r: groups.setdefault((case[1],case[2]),[]).append(row)
    with (a.out/"summary.csv").open("w") as f:
        w=csv.writer(f);w.writerow("mode workers runs min_s median_s max_s Mframes_s Mupdates_s median_cpu_s median_peak_RSS_MiB".split())
        for (mode,k),rows in sorted(groups.items()):
            wall=[float(r[3]) for r in rows]; t=median(wall)
            w.writerow([mode,k,len(rows),min(wall),t,max(wall),round(int(rows[0][4])/t/1e6,3),
                        round(int(rows[0][5])/t/1e6,3),round(median(float(r[9]) for r in rows),6),
                        round(median(int(r[12]) for r in rows)/1024,3)])
    with (a.out/"latency.csv").open("w") as f:
        w=csv.writer(f);w.writerow("seed workers metric samples p50_ns p95_ns p99_ns p99_9_ns".split())
        for seed in (11,29,47):
            with tempfile.TemporaryDirectory() as tmp:
                path=Path(tmp)/"samples.csv"
                replay(a.input,(a.latency,"striped",n),BENCH_SAMPLE_SEED=str(seed),BENCH_SAMPLE_FILE=str(path))
                with path.open() as raw:
                    rows=list(csv.reader(raw))
                with gzip.open(a.out/f"samples-{seed}.csv.gz","wt") as gz, path.open() as raw:
                    gz.write("byte_offset,message_type,service_ns,route_to_complete_ns\n");shutil.copyfileobj(raw,gz)
                for col,label in [(2,"service"),(3,"route_to_complete")]:
                    values=sorted(int(r[col]) for r in rows)
                    qs=[values[math.ceil(q*len(values))-1] for q in (.50,.95,.99,.999)]
                    w.writerow([seed,n,label,len(rows),*qs])

if __name__=="__main__":
    main()
