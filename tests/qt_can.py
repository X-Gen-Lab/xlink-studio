"""Use the Qt virtual CAN plugin's own client/server transport across two processes."""
import json
import subprocess
import sys
import time
exe,project=sys.argv[1:]
uri="qtcan://virtualcan/can0"
devices=json.loads(subprocess.check_output([exe,"can-devices","--plugin","virtualcan"],text=True))
assert any(d["virtual"] for d in devices[0]["devices"])
listener=subprocess.Popen([exe,"listen","--interface",uri,"--project",project,"--seconds","4"],
        stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
try:
    time.sleep(.65)
    for _ in range(2):
        result=subprocess.run([exe,"send","--participant","--interface",uri,"--can-id","0x08000123",
            "--data","0403020185ff2d00"],capture_output=True,text=True,timeout=8)
        assert result.returncode==0,result.stderr
        time.sleep(.1)
    out,err=listener.communicate(timeout=12)
    assert listener.returncode==0,err
    rows=[json.loads(line) for line in out.splitlines()]
    assert any(row["state"]=="decoded" and row["detail"]["fields"][0]["raw"]==-123 for row in rows),(out,err)
finally:
    if listener.poll() is None:
        listener.kill()
        listener.wait()
