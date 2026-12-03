"""Bundle the Qt Windows/offscreen platform plugins and non-system PE dependencies."""
import re
import shutil
import subprocess
import sys
from pathlib import Path
out=Path(sys.argv[1]).resolve()
prefix=Path(sys.executable).resolve().parent.parent
platforms=next((p for p in (prefix/"share/qt6/plugins/platforms",prefix/"lib/qt6/plugins/platforms",
    prefix/"lib/qt6/plugins/platforms",prefix/"plugins/platforms") if (p/"qwindows.dll").exists()),None)
if platforms is None:
    platforms=next(prefix.glob("**/platforms/qwindows.dll")).parent
(out/"platforms").mkdir(exist_ok=True)
for plugin in ["qwindows.dll","qoffscreen.dll"]:
    shutil.copy2(platforms/plugin,out/"platforms"/plugin)
canbus = platforms.parent/"canbus"
if canbus.is_dir():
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
            shutil.copy2(src,out/name)
            pending.append(out/name)
