import json
import sys
import tempfile
from pathlib import Path

root = Path(sys.argv[2])
sys.path.insert(0, str(root / "sdk/python"))
from xlink_host import Host

host = Host(sys.argv[1])
project = root / "examples/routed-robot.json"
plan = root / "examples/routed-rpc-test.json"
with tempfile.TemporaryDirectory() as temp:
    base = Path(temp)
    good = host.run_lab(project, plan, base / "good")
    assert good["passed"] and all(c["passed"] for c in good["trials"][0]["checks"])
    capture = base / "good" / good["trials"][0]["archive"]
    event = json.loads((capture / "events.xevt").read_text())
    assert event["origin"] == "simulation" and event["session"] == good["trials"][0]["capture_session"]
    assert any(host.replay(capture))
    first = host.query(capture, "record >= 1", limit=1)
    second = host.query(capture, "record >= 1", after=first["after"], limit=1)
    assert first["more"] and second["rows"][0]["record"] > first["rows"][0]["record"]
    assert first["archive_session"] == event["session"]
    bad = json.loads(plan.read_text())
    bad["steps"][-1]["expect"]["/missing"] = None
    candidate = base / "plan.json"
    candidate.write_text(json.dumps(bad))
    assert not host.run_lab(project, candidate, base / "bad")["passed"]
    bad["environment"] = "physical"
    candidate.write_text(json.dumps(bad))
    try:
        host.run_lab(project, candidate, base / "denied")
    except RuntimeError:
        assert not (base / "denied").exists()
    else:
        raise AssertionError("physical target accepted")
