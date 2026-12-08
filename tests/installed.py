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
    share = prefix / "share/xlink-studio"
    assert json.loads((share / "dependencies/xlink.json").read_text())["sdk"] == sdk
    assert (share / "tools/generate_deployment.py").is_file()
    reference = share / "examples/sdk3-generated-robot.json"
    assert reference.is_file()
    if len(sys.argv) > 2:
        generated = Path(work) / "generated"
        subprocess.run([sys.executable, share / "tools/generate_deployment.py", reference,
                        "--sdk-source", sys.argv[2], "--output", generated], check=True)
        validated = json.loads(subprocess.check_output([cli, "validate", "--project", generated / "manifest.json"]))
        assert validated["services"] == 1 and validated["omitted_flows"] == ["local_speed"]
    capture = Path(work) / "run"
    subprocess.run([cli, "simulate", "--capture", capture, "--summary"], check=True)
    manifest = json.loads((capture / "manifest.json").read_text())
    for field in ("studio_version", "sdk_version", "sdk_commit"):
        assert manifest[field] == info[field], field
