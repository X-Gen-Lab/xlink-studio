"""Exercise the native sender and Observer in independent processes."""
import json
from pathlib import Path
import subprocess
import sys
from queue import Queue
from threading import Thread

cli, source = sys.argv[1:3]
examples = Path(sys.argv[3])
for name, frames in (("velocity", 3), ("velocity-classic", 39), ("velocity-fd", 3)):
    project = str(examples / f"{name}.json")
    observer = subprocess.Popen(
        [cli, "listen", "--interface", source, "--project", project, "--seconds", "3", "--ready"],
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
        publication = subprocess.run(
            [cli, "publish-sample", "--participant", "--interface", source, "--project", project,
             "--flow", "70001", "--data", "85ff2d00", "--count", "3", "--residence-us", "100000"],
            capture_output=True, text=True, timeout=7)
        assert publication.returncode == 0, publication.stderr
        info = json.loads(publication.stderr.splitlines()[-1])
        assert info == {"locally_released": 3, "driver_accepted": frames, "error": None}, info
        output, errors = observer.communicate(timeout=7)
        assert observer.returncode == 0, errors
        rows = [json.loads(line) for line in output.splitlines()]
        decoded = [row["detail"] for row in rows if row["state"] == "decoded"]
        assert [row["sequence"] for row in decoded] == [1, 2, 3], (name, output, errors)
        assert [[f["raw"] for f in row["fields"]] for row in decoded] == [[-123, 45]] * 3
    finally:
        if observer.poll() is None:
            observer.kill()
            observer.wait()
