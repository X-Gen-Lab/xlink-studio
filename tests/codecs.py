"""Generate both payload bindings and compare each with the fixed XLink velocity sample."""
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
root=Path(__file__).resolve().parents[1]
cli, sdk_src=sys.argv[1:3]
with tempfile.TemporaryDirectory() as tmp:
    out=Path(tmp)
    subprocess.run([sys.executable,str(root/"tools/generate_codecs.py"),"--cli",cli,"--sdk-source",sdk_src,
                    "--project",str(root/"examples/chassis/chassis.xlink.json"),"--flow","70001",
                    "--name","Velocity","--out",tmp],check=True)
    codec=runpy.run_path(str(out/"velocity.py"))["Velocity"]
    payload=bytes.fromhex("85ff2d00")
    assert codec(-123,45).encode()==payload and codec.decode(payload)==codec(-123,45)
    source=out/"check.c"
    source.write_text('''#include "velocity.h"
#include <string.h>
int main(void) {
    velocity_t v = {.linear_velocity=-123,.angular_velocity=45}, decoded = {0};
    uint8_t buf[4], known[4] = {0x85,0xff,0x2d,0};
    return !(velocity_encode(buf,sizeof buf,&v) && !memcmp(buf,known,4)
          && velocity_decode(&decoded,buf,sizeof buf) && decoded.linear_velocity==-123
          && decoded.angular_velocity==45);
}
''',encoding="utf-8")
    exe=out/("check.exe" if os.name=="nt" else "check")
    subprocess.run([os.environ.get("CC","cc"),"-std=c11",str(source),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
