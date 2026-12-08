"""Collect software qualification results or compare an independent CAN analyzer trace."""
import argparse
import hashlib
import itertools
import json
import os
import platform
from pathlib import Path
import subprocess
import sys
import tempfile
from datetime import datetime, timezone


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest() if hasattr(hashlib, "file_digest") else hash_stream(stream)


def hash_stream(stream):
    result = hashlib.sha256()
    for block in iter(lambda: stream.read(1 << 20), b""):
        result.update(block)
    return result.hexdigest()


def save(path, value):
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    os.replace(temp, path)


def software(args, out, report):
    if not 1 <= args.seconds <= 7 * 24 * 3600:
        raise ValueError("wall duration outside the 1 s to 7 day profile")
    suffix = ".exe" if os.name == "nt" else ""
    cli, soak = [args.bin_dir / (name + suffix) for name in ("xlink-cli", "studio_soak")]
    report.update(cli_sha256=digest(cli), soak_sha256=digest(soak),
                  project_sha256=digest(args.project), requested_wall_s=args.seconds,
                  physical_qualification=None)
    gui = args.bin_dir / ("xlink-studio" + suffix)
    if gui.exists():
        report["gui_sha256"] = digest(gui)
        subprocess.run([gui, "--interaction-profile", args.project, out / "interaction.json"],
                       check=True, timeout=90)
        measurement = json.loads((out / "interaction.json").read_text(encoding="utf-8"))
        if not measurement["p95_within_target"] or measurement["samples"] < 100:
            raise ValueError("interaction profile missed its reference target")
        report["interaction"] = measurement
    save(out / "report.json", report)
    with (out / "soak.jsonl").open("w", encoding="utf-8", buffering=1) as log:
        subprocess.run([soak, args.project, str(args.seconds)], stdout=log, check=True,
                       timeout=args.seconds + 90)
    with (out / "soak.jsonl").open(encoding="utf-8") as stream:
        final = None
        for line in stream:
            final = json.loads(line)
    if not final or final["state"] != "passed" or final["target_wall_s"] != args.seconds or (
            final["elapsed_wall_s"] < args.seconds or final["event_drops"] or
            final["received"] != final["driver_accepted"] or not final["received"]):
        raise ValueError("soak did not provide the required terminal evidence")
    report.update(virtual_can=final, wall_72h_observed=final["elapsed_wall_s"] >= 72 * 3600)


def can_frame(row):
    values = tuple(row[name] for name in ("interface", "can_id", "flags", "dlc"))
    if any(type(value) is not int for value in values):
        raise ValueError("expected integer CAN fields")
    payload = bytes.fromhex(row["data"])
    return (*values, payload)


def trace(args, out, report):
    manifest = json.loads((args.capture / "manifest.json").read_text(encoding="utf-8"))
    report.update(cli_sha256=digest(args.cli), reference_sha256=digest(args.reference),
                  capture_session=manifest.get("session_id"), source=manifest["source"],
                  deployment_digest=manifest.get("deploy_sha256"), physical_qualification=None)
    count = 0
    with tempfile.TemporaryFile(mode="w+", encoding="utf-8") as errors, args.reference.open(encoding="utf-8") as source:
        with subprocess.Popen([args.cli, "can-trace", "--session", args.capture],
                              stdout=subprocess.PIPE, stderr=errors, text=True, encoding="utf-8") as proc:
            try:
                for i, (actual, reference) in enumerate(itertools.zip_longest(proc.stdout, source), 1):
                    if actual is None or reference is None or can_frame(json.loads(actual)) != can_frame(json.loads(reference)):
                        raise ValueError(f"first unmatched frame at position {i}")
                    count += 1
            finally:
                if sys.exc_info()[0] and proc.poll() is None:
                    proc.terminate()
                proc.stdout.close()
            if proc.wait():
                errors.seek(0)
                raise ValueError(errors.read(4096))
    if not count:
        raise ValueError("empty trace")
    report.update(matched_ordered_frames=count, reference_name=args.reference.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    sw = commands.add_parser("software")
    sw.add_argument("--bin-dir", type=Path, required=True)
    sw.add_argument("--project", type=Path, required=True, help="two-domain.json reference deployment")
    sw.add_argument("--seconds", type=int, required=True)
    ref = commands.add_parser("compare-trace")
    ref.add_argument("--cli", type=Path, required=True)
    ref.add_argument("--capture", type=Path, required=True)
    ref.add_argument("--reference", type=Path, required=True, help="independent analyzer JSONL")
    for subparser in (sw, ref):
        subparser.add_argument("--output", required=True, type=Path, help="new evidence directory")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    report = dict(format=1, check=args.command, state="running", platform=platform.platform(),
                  started_utc=datetime.now(timezone.utc).isoformat())
    save(args.output / "report.json", report)
    try:
        (software if args.command == "software" else trace)(args, args.output, report)
        report["state"] = "passed"
    except Exception as error:
        report.update(state="failed", error=str(error))
    report["finished_utc"] = datetime.now(timezone.utc).isoformat()
    save(args.output / "report.json", report)
    print(json.dumps(report))
    return 0 if report["state"] == "passed" else 1


if __name__ == "__main__":
    sys.exit(main())
