"""Export a Studio Flow's dense payload through the pinned upstream C/Python IDL generator."""
import argparse
import json
from pathlib import Path
import runpy
import subprocess
import tempfile

def main():
    p=argparse.ArgumentParser()
    p.add_argument("--cli",type=Path,required=True)
    p.add_argument("--project",type=Path,required=True)
    p.add_argument("--flow",type=int,required=True)
    p.add_argument("--name",required=True)
    p.add_argument("--sdk-source",type=Path,default=Path("build-sdk/src"))
    p.add_argument("--out",type=Path,required=True)
    a=p.parse_args()
    src=a.sdk_source.resolve()
    lock=Path(__file__).resolve().parents[1]/"dependencies"/"xlink.json"
    generator=json.loads(lock.read_text(encoding="utf-8"))["payload_generator"]
    script=generator["path"]
    pin=generator["commit"]
    # Read the generator directly from the pinned Git object. Its public generate()
    # function validates identifiers, field types and complete schema before output.
    archived=f"{pin}:{script}"
    if subprocess.run(["git", "-C", str(src), "cat-file", "-e", archived],
                      stderr=subprocess.DEVNULL).returncode:
        repository=json.loads(lock.read_text(encoding="utf-8"))["repository"]
        subprocess.run(["git", "-C", str(src), "fetch", "--no-tags", "--depth=1", repository,
                        f"{pin}:refs/studio-tools/payload-idl"], check=True)
    content=subprocess.check_output(["git","-C",str(src),"show",f"{pin}:{script}"])
    command=[str(a.cli.resolve()),"idl","--project",str(a.project),"--flow",str(a.flow),"--name",a.name]
    schema=json.loads(subprocess.check_output(command,text=True))
    with tempfile.TemporaryDirectory() as td:
        temp=Path(td)
        (temp/"idl.py").write_bytes(content)
        (temp/"schema.json").write_text(json.dumps(schema),encoding="utf-8")
        runpy.run_path(str(temp/"idl.py"))["generate"](temp/"schema.json",a.out)
if __name__=="__main__":
    main()
