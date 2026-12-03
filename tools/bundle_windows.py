"""Bundle the Qt Windows/offscreen platform plugins and non-system PE dependencies."""
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path
out=Path(sys.argv[1]).resolve()
prefix=Path(sys.executable).resolve().parent.parent
platforms=next((p for p in (prefix/"share/qt6/plugins/platforms",prefix/"lib/qt6/plugins/platforms",
    prefix/"plugins/platforms") if (p/"qwindows.dll").exists()),None)
if platforms is None:
    platforms=next(prefix.glob("**/platforms/qwindows.dll")).parent
(out/"platforms").mkdir(exist_ok=True)
source_files=[prefix/"include/nlohmann/json.hpp"]
for plugin in ["qwindows.dll","qoffscreen.dll"]:
    source_files.append(platforms/plugin)
    shutil.copy2(platforms/plugin,out/"platforms"/plugin)
canbus = platforms.parent/"canbus"
if canbus.is_dir():
    source_files.extend(canbus.glob("*.dll"))
    shutil.copytree(canbus, out/"canbus", dirs_exist_ok=True)
pending=list(out.glob("*.exe"))+list(out.glob("*/*.dll"))
seen=set()
while pending:
    binary=pending.pop()
    if binary.name.lower() in seen:
        continue
    seen.add(binary.name.lower())
    desc=subprocess.check_output(["objdump","-p",str(binary)],text=True,errors="replace")
    for name in re.findall(r"DLL Name:\s*(\S+)",desc,re.I):
        src=prefix/"bin"/name
        if src.is_file() and not (out/name).exists():
            source_files.append(src)
            shutil.copy2(src,out/name)
            pending.append(out/name)

# Preserve the package provenance and notices belonging to the shipped binaries.
root = prefix.parent
posix_names = ["/" + f.relative_to(root).as_posix() for f in source_files]
owners = subprocess.check_output(["pacman","-Qoq",*posix_names],text=True).splitlines()
notices = out.parent/"share/licenses/xlink-studio/msys2"
notices.mkdir(parents=True,exist_ok=True)
packages = []
for package in sorted(set(owners)):
    name,version = subprocess.check_output(["pacman","-Q",package],text=True).strip().split()
    packages.append({"name":name,"version":version,"package_url":"https://packages.msys2.org/package/"+name})
    listing = subprocess.check_output(["pacman","-Qlq",package],text=True)
    for line in listing.splitlines():
        if "/share/licenses/" not in line:
            continue
        original = root/line.lstrip("/")
        if original.is_file():
            target = notices/name/line.split("/share/licenses/",1)[1]
            target.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(original,target)
(notices/"packages.json").write_text(json.dumps(packages,indent=2),encoding="utf-8")
