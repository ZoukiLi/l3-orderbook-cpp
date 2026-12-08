"""Measure user-mode hardware events only while the replay runs, per Linux PMU."""
import argparse
import csv
import os
from pathlib import Path
import subprocess
import sys
import tempfile

p=argparse.ArgumentParser(description=__doc__)
for key in ("perf","binary","pins","input","out"):
    p.add_argument("--"+key,type=Path,required=True)
p.add_argument("--parser-cpu",default="2")
p.add_argument("--worker-cpus",default="3,6,0,8,9,10,11,12")
p.add_argument("--pmus",default="cpu_core,cpu_atom")
a=p.parse_args()
events=["cycles","instructions","branches","branch-misses","cache-references","cache-misses"]
groups=[]
for pmu in a.pmus.split(","):
    groups+=["-e","{"+",".join(f"{pmu}/{event}/u" for event in events)+"}"]
with a.out.open("w") as f, tempfile.TemporaryDirectory() as temp:
    out=csv.writer(f)
    out.writerow(["round","pmu","event","raw_count","running_ns","running_pct"])
    for r in range(1,4):
        dest=Path(temp)/"counts.csv"
        proc=subprocess.run([sys.executable,Path(__file__).with_name("perf_region.py"),a.perf,"stat",
            "-x,","--no-scale","--no-big-num","-o",dest,*groups,"--","taskset","-c",a.parser_cpu,
            "env","LD_PRELOAD="+str(a.pins.resolve()),"REPLAY_WORKER_CPUS="+a.worker_cpus,
            a.binary.resolve(),a.input,"striped",str(len(a.worker_cpus.split(","))),"4096"],
            text=True,capture_output=True,env=dict(os.environ,LC_ALL="C"),timeout=90)
        if proc.returncode or proc.stdout.strip().split(",")[1:6]!=["29156757","26748132","7380","0","12087623262215339621"]:
            raise RuntimeError((proc.stderr,proc.stdout))
        seen=set()
        for fields in csv.reader(dest.read_text().splitlines()):
            if len(fields)<5 or "/" not in fields[2]: continue
            pmu,event,_=fields[2].split("/")
            if not fields[0].isdigit(): raise RuntimeError((pmu,event,fields[0]))
            out.writerow([r,pmu,event,fields[0],fields[3],fields[4]])
            seen.add((pmu,event))
        if seen!={(pmu,e) for pmu in a.pmus.split(",") for e in events}: raise RuntimeError(seen)
