"""Measure both the lane construction and replay region with one allocator changed."""
import argparse
import csv
import os
from pathlib import Path
import random
import re
import subprocess

p=argparse.ArgumentParser(description=__doc__)
for flag in ("own","boost","input","pins","out"):
    p.add_argument("--"+flag,type=Path,required=True)
p.add_argument("--parser-cpu",default="2")
p.add_argument("--worker-cpus",default="3,6,0,8,9,10,11,12")
a=p.parse_args()
rng=random.Random(881)
with a.out.open("w") as f:
    writer=csv.writer(f)
    writer.writerow("round position allocator setup_ms replay_ms setup_plus_replay_ms frames updates books live digest".split())
    for r in range(10):
        cases=[("own",a.own),("boost",a.boost)]
        rng.shuffle(cases)
        for position,(name,exe) in enumerate(cases):
            proc=subprocess.run(["taskset","-c",a.parser_cpu,"env","LD_PRELOAD="+str(a.pins.resolve()),
                "REPLAY_WORKER_CPUS="+a.worker_cpus,exe,a.input,"striped",str(len(a.worker_cpus.split(","))),"4096"],
                capture_output=True,text=True,check=True,timeout=60)
            setup_ms=int(re.search(r"setup_ns=(\d+)",proc.stderr)[1])/1e6
            values=proc.stdout.strip().split(",")
            if values[1:6]!=["29156757","26748132","7380","0","12087623262215339621"]:
                raise RuntimeError(values)
            replay_ms=float(values[0])*1000
            writer.writerow([r,position,name,setup_ms,replay_ms,round(setup_ms+replay_ms,6),*values[1:6]])
