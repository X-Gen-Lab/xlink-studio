"""Check provenance in both the installed release and a fresh CLI capture."""
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
prefix = Path(sys.argv[1]).resolve()
cli = prefix / "bin" / ("xlink-cli.exe" if os.name == "nt" else "xlink-cli")
sdk = json.loads((root / "dependencies/xlink.json").read_text())["sdk"]
info = json.loads((prefix / "share/xlink-studio/build-info.json").read_text())
assert info["openssl_version"].split(".")[0] == "3"
assert info["sdk_version"] == sdk["version"]
assert info["sdk_commit"] == info["sdk_expected_commit"] == sdk["commit"]
if os.name == "nt":
    for program in (cli, prefix / "bin/xlink-studio.exe"):
        imports = subprocess.check_output(["objdump", "-p", program], text=True, errors="replace")
        crypto = re.findall(r"DLL Name:\s*(libcrypto[^\s]*)", imports, re.IGNORECASE)
        assert all(name.lower().startswith("libcrypto-3-") for name in crypto), crypto

with tempfile.TemporaryDirectory() as work:
    capture = Path(work) / "run"
    subprocess.run([cli, "simulate", "--capture", capture, "--summary"], check=True)
    manifest = json.loads((capture / "manifest.json").read_text())
    for field in ("studio_version", "sdk_version", "sdk_commit"):
        assert manifest[field] == info[field], field
