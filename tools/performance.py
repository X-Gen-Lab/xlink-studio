"""Measure capture and replay separately with the reference velocity deployment."""
import argparse
import json
import platform
import subprocess
import tempfile
import time
from pathlib import Path
p=argparse.ArgumentParser()
p.add_argument("cli",type=Path)
p.add_argument("--count",type=int,default=100000)
args=p.parse_args()
exe=str(args.cli.resolve())
report={"machine":platform.machine(),"system":platform.platform(),"samples":args.count,
        "profile":"virtual Compact CAN, two i16 fields, JSON output disabled, no GUI"}
with tempfile.TemporaryDirectory() as td:
    folder=Path(td)/"bench.xcap"
    for name,command in [("decode",["simulate","--count",str(args.count)]),
                         ("capture_decode",["simulate","--count",str(args.count),"--capture",str(folder)]),
                         ("replay_decode",["replay","--session",str(folder)])]:
        start=time.perf_counter()
        run=subprocess.run([exe,*command,"--summary"],check=True,capture_output=True,text=True)
        elapsed=time.perf_counter()-start
        details=json.loads(run.stderr.strip().splitlines()[-1])
        if details["states"]!={"decoded":args.count}:
            raise RuntimeError(details)
        report[name]={"seconds":round(elapsed,3),"samples_per_second":round(args.count/elapsed),
                      "signals_per_second":round(2*args.count/elapsed)}
    report["capture_bytes_including_index"]=sum(p.stat().st_size for p in folder.iterdir())
print(json.dumps(report,indent=2))
