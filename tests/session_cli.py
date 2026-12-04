"""Exercise two persistent CLI sessions on the installed virtual CAN driver."""
import json
from contextlib import ExitStack
from pathlib import Path
import subprocess
import sys
import tempfile
import time

cli, source, example = sys.argv[1:]
project = json.loads(Path(example).read_text(encoding="utf-8"))
base = project["flows"][0]
base["mode"] = "classic"
reverse = dict(base, id=base["id"] + 1, can_id=base["can_id"] + 1,
               source=base["destination"], destination=base["source"])
project["flows"].append(reverse)


def read(process):
    line = process.stdout.readline()
    assert line, process.stderr.read()
    return json.loads(line)


def send(process, command, **values):
    process.stdin.write(json.dumps(dict(command=command, **values)) + "\n")
    process.stdin.flush()
    return read(process)


def close(process):
    process.stdin.close()
    try:
        assert process.wait(timeout=5) == 0, process.stderr.read()
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        process.stdout.close()
        process.stderr.close()


with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
    path = Path(tmp) / "project.json"
    path.write_text(json.dumps(project), encoding="utf-8")
    peers = []
    for flow in (base, reverse):
        ports = Path(tmp) / f"ports-{flow['id']}.json"
        node, _, generation = flow["source"]
        ports.write_text(json.dumps([dict(interface=1, source=source, role="participant",
                                          local_node=[1, node, generation])]), encoding="utf-8")
        process = subprocess.Popen([cli, "session", "--project", path, "--participant", "--ports", ports],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, encoding="utf-8")
        stack.callback(close, process)
        ready = read(process)
        assert ready["state"] == "running" and ready["received"] == 0, ready
        peers.append(process)
    for index, sender in enumerate(peers):
        flow = (base, reverse)[index]["id"]
        receiver = peers[1-index]
        cmd = dict(interface=1, flow=flow, data="85ff2d00", residence_us=100000)
        assert "error" in send(receiver, "publish", **cmd), "sender identity not enforced"
        for sequence in (1, 3):
            queued = send(sender, "publish", **cmd, sequence=sequence, count=2)
            settled = send(sender, "wait", publication=queued["queued"])
            assert settled == dict(error=None, driver_accepted=26, locally_released=2), settled
        deadline = time.monotonic() + 3
        while send(receiver, "inspect")["received"] < 52:
            assert time.monotonic() < deadline, "idle CLI failed to receive"
            time.sleep(.01)
        events = send(receiver, "events", limit=256)
        frames = [e for e in events if e["type"] == "rx"]
        assert len(frames) == 52 and [e["record"] for e in frames] == list(range(1, 53)), frames
    for p in reversed(peers):
        final = send(p, "stop")
        assert final["state"] == "closed" and final["event_drops"] == 0, final
        assert "error" in send(p, "publish", **cmd), "closed session admitted a new producer"
