"""Check per-symbol order, parser failure and worker failure through the executable."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

def frame(kind,loc,ref,extra=b""):
    body=kind.encode()+struct.pack(">HH",loc,0)+bytes(6)+struct.pack(">Q",ref)+extra
    return struct.pack(">H",len(body))+body

def main():
    exe=sys.argv[1]
    add=b"B"+struct.pack(">I",10)+b"EXAMPLE "+struct.pack(">I",100000)
    feed=b"".join(frame("A",1+i%4,10000+i,add) for i in range(300))
    feed+=b"".join(frame("D",1+i%4,10000+i) for i in range(0,300,2))
    with tempfile.TemporaryDirectory() as temp:
        path=Path(temp)/"input.itch"
        expected=None
        for case,data in [("live",feed),("truncated",feed+b"\x00\x24A"),("unknown",feed+frame("D",1,999999))]:
            path.write_bytes(data)
            for mode,n,batch in [("direct",0,1),("fifo",2,1),("striped",2,1),("striped",4,17),
                                 ("fixed-fifo",2,1),("fixed-slot",2,1),("fixed-slot",4,17)]:
                r=subprocess.run([exe,path,mode,str(n),str(batch)],text=True,capture_output=True,timeout=8)
                if case=="live":
                    values=r.stdout.strip().split(",")[1:6]
                    if r.returncode or values[:4]!=["450","450","4","150"]:
                        raise RuntimeError((mode,r.stderr,values))
                    if expected is None: expected=values
                    if values!=expected: raise RuntimeError((mode,expected,values))
                elif r.returncode!=1 or not r.stderr:
                    raise RuntimeError((mode,case,r.returncode))
if __name__=="__main__":
    main()
