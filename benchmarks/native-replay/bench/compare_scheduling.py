"""Paired full-day comparisons of queue ownership using the same native replay."""
import argparse
import csv
import hashlib
from pathlib import Path
import random
import subprocess

from measure import COLUMNS, EXPECTED

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for key in ("binary","pins","input","out"):
        parser.add_argument("--"+key,type=Path,required=True)
    parser.add_argument("--prefix",type=Path)
    parser.add_argument("--worker-cpus",default="3,6,0,8,9,10,11,12")
    parser.add_argument("--parser-cpu",default="2")
    args=parser.parse_args()
    cores=args.worker_cpus.split(",")
    if len(set(cores+[args.parser_cpu]))!=len(cores)+1:
        parser.error("select distinct worker and parser CPUs")
    with args.input.open("rb") as data:
        if hashlib.file_digest(data,"sha256").hexdigest()!="65f68ea3b8a859c7ceeef81730b4d5ed3ee6d3b755b8df80c6573f56b7056a9a":
            parser.error("expected the full 2019-12-30 Nasdaq BX file")
    modes=["fifo","fixed-fifo","fixed-slot","striped"]
    rng=random.Random(29156757)
    # Balance run positions: each mode appears three times at every position.
    trials=[]
    for _ in range(3):
        order=rng.sample(modes,len(modes))
        rotations=[order[k:]+order[:k] for k in range(len(order))]
        rng.shuffle(rotations)
        trials.extend(rotations)

    def replay(file,frames,mode):
        # Apply the preload only to the replay so its affinity audit covers precisely N workers.
        command=["taskset","-c",args.parser_cpu,"env","LD_PRELOAD="+str(args.pins.resolve()),
                 "REPLAY_WORKER_CPUS="+args.worker_cpus,args.binary.resolve(),file,mode,str(len(cores)),"4096"]
        proc=subprocess.run(command,text=True,capture_output=True,timeout=60)
        v=proc.stdout.strip().split(",")
        if proc.returncode or f"pinned-workers={len(cores)}" not in proc.stderr or len(v)!=len(COLUMNS):
            raise RuntimeError((mode,proc.stderr,v))
        if tuple(map(int,v[1:6]))!=(frames,*EXPECTED[frames]):
            raise RuntimeError((mode,file,v))
        return v

    with args.out.open("w",newline="") as f:
        w=csv.writer(f)
        w.writerow(["round","position","mode","workers","batch",*COLUMNS])
        if args.prefix:
            for pos,mode in enumerate(modes):
                w.writerow([-1,pos,mode,len(cores),4096,*replay(args.prefix,15000000,mode)])
        for r,order in enumerate([modes,*trials]):
            for pos,mode in enumerate(order):
                w.writerow([r,pos,mode,len(cores),4096,*replay(args.input,29156757,mode)])
                f.flush()

if __name__=="__main__":
    main()
