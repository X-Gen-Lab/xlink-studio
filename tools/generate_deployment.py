"""Generate an XLink deployment with the exact SDK pinned by Studio."""
import argparse
import json
from pathlib import Path
import subprocess
import sys


def main():
    root = Path(__file__).resolve().parents[1]
    lock = json.loads((root / "dependencies/xlink.json").read_text(encoding="utf-8"))["sdk"]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("deployment", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--sdk-source", type=Path, default=Path("build-sdk/src"))
    args = parser.parse_args()
    source = args.sdk_source.resolve()
    head = subprocess.check_output(["git", "-C", str(source), "rev-parse", "HEAD"], text=True).strip()
    edits = subprocess.check_output(
        ["git", "-C", str(source), "status", "--porcelain", "--untracked-files=no"], text=True
    )
    if head != lock["commit"] or edits:
        raise SystemExit(f"Select a clean XLink {lock['version']} checkout at {lock['commit']}.")
    subprocess.run(
        [sys.executable, str(source / "tools/config/xlink_config.py"),
         str(args.deployment.resolve()), "--output", str(args.output.resolve())],
        check=True,
    )


if __name__ == "__main__":
    main()
