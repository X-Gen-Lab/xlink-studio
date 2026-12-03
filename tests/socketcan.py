"""Linux integration with a preconfigured FD-capable vcan, including raw frames."""
import json
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
cli, iface = sys.argv[1:3]
with tempfile.TemporaryDirectory() as tmp:
    capture = str(Path(tmp)/"bus.xcap")
    child = subprocess.Popen([cli,"listen","--interface",iface,"--seconds","3","--capture",capture,
        "--project",sys.argv[3]],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    with socket.socket(socket.PF_CAN,socket.SOCK_RAW,socket.CAN_RAW) as bus:
        bus.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FD_FRAMES, 1)
        bus.bind((iface,))
        time.sleep(0.4)
        for i in range(3):
            bus.send(struct.pack("=IB3x8s",0x123,1,b"\xaa"))
            subprocess.run([cli,"send","--participant","--interface",iface,"--can-id","0x08000123","--data","0403020185ff2d00"],check=True)
            bus.send(struct.pack("=IBB2x64s",0x800001ab,12,1,b"\x5a"*12))
            time.sleep(.1)
    stdout,stderr=child.communicate(timeout=10)
    assert child.returncode==0, stderr
    rows=[json.loads(line) for line in stdout.splitlines()]
    assert any(r["state"]=="raw" and r["can_id"]==0x123 for r in rows)
    assert any(r["state"]=="decoded" and r["detail"]["fields"][0]["raw"]==-123 for r in rows)
    assert any(r["flags"]&2 and len(r["data"])==24 for r in rows)
    replay=subprocess.check_output([cli,"replay","--session",capture],text=True)
    assert replay==stdout
