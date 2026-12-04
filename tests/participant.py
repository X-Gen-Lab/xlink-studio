"""Send over one native CAN session with a separately owned observer."""
import json
from pathlib import Path
from queue import Queue
import subprocess
import sys
import tempfile
from threading import Thread

cli, source = sys.argv[1:3]
example = json.loads((Path(sys.argv[3]) / "velocity.json").read_text())
base = example["flows"][0]
modes = [("compact", 3), ("classic", 39), ("fd", 3)]
example["flows"] = [dict(base, id=base["id"] + i, can_id=base["can_id"] + i, mode=mode)
                    for i, (mode, _) in enumerate(modes)]
with tempfile.TemporaryDirectory() as tmp:
    project = Path(tmp) / "participant.json"
    project.write_text(json.dumps(example), encoding="utf-8")
    observer = subprocess.Popen(
        [cli, "listen", "--interface", source, "--project", project, "--seconds", "6", "--ready"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    start = Queue()

    def wait_for_ready():
        for line in observer.stderr:
            if line.strip() == '{"ready":true}':
                start.put(True)
                return
        start.put(False)

    reader = Thread(target=wait_for_ready, daemon=True)
    reader.start()
    try:
        assert start.get(timeout=7), "observer closed before the CAN input was active"
        reader.join(timeout=1)
        for flow, (mode, frames) in zip(example["flows"], modes):
            publication = subprocess.run(
                [cli, "publish-sample", "--participant", "--interface", source, "--project", project,
                 "--flow", str(flow["id"]), "--data", "85ff2d00", "--count", "3",
                 "--residence-us", "100000"],
                capture_output=True, text=True, timeout=6)
            assert publication.returncode == 0, (mode, publication.stderr)
            info = json.loads(publication.stderr.splitlines()[-1])
            assert info == {"locally_released": 3, "driver_accepted": frames, "error": None}, info
        output, errors = observer.communicate(timeout=8)
        assert observer.returncode == 0, errors
        rows = [json.loads(line) for line in output.splitlines()]
        decoded = [row["detail"] for row in rows if row["state"] == "decoded"]
        assert [(r["flow"], r["sequence"]) for r in decoded] == [
            (f["id"], sequence) for f in example["flows"] for sequence in (1, 2, 3)
        ], (output, errors)
        assert [[f["raw"] for f in row["fields"]] for row in decoded] == [[-123, 45]] * 9
    finally:
        if observer.poll() is None:
            observer.kill()
            observer.wait()
