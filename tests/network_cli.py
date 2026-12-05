"""Routed RPC, capture evidence and three independent kernel CAN interfaces."""
import json
import subprocess
import sys
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "sdk/python"))
from xlink_host import Host, RoutedSession

cli = str(Path(sys.argv[1]).resolve())
fixture = ROOT / "examples/routed-robot.json"
deployment = json.loads(fixture.read_text(encoding="utf-8"))

def query(*args):
    return json.loads(subprocess.check_output([cli, *map(str, args)], text=True, encoding="utf-8"))

def wait(read, match):
    deadline = time.monotonic() + 6
    while True:
        state = read()
        if match(state):
            return state
        assert time.monotonic() < deadline, state
        time.sleep(.01)

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    route = query("topology", "--project", fixture, "--service", 1)
    assert [h["interface"] for h in route["forward"]["hops"]] == [1, 2, 3]
    assert [h["interface"] for h in route["feedback"]["hops"]] == [3, 2, 1]
    assert route["total_us"] == route["handler_us"] + route["forward"]["bound_us"] + route["feedback"]["bound_us"]

    capture = work / "capture"
    run = query("network-lab", "--project", fixture, "--service", 2, "--data", "01020304",
                "--authorization", "lab-read-motor", "--capture", capture)
    assert run["completed"] and run["response_hex"] == "01020304", run
    assert len(run["associations"]) == 1
    observation = query("topology", "--session", capture)
    assert observation["origin"] == "simulation" and observation["verified_topology"] is None
    assert observation["capture_complete"] and observation["capture_gap_frames"] == 0
    assert sum(r["frames"] for r in observation["channel_activity"]) == run["frames"]
    assert {r["channel"] for r in observation["channel_activity"]} == {1, 2, 3, 4}
    manifest = json.loads((capture / "manifest.json").read_text())
    assert manifest["clock"] == "virtual-us"
    revised = json.loads(fixture.read_text())
    revised["devices"][0]["runtimes"][0]["nodes"][0]["generation"] += 1
    project = work / "candidate.json"
    project.write_text(json.dumps(revised))
    diff = query("topology", "--project", fixture, "--compare", project)
    assert any(x["path"].endswith("/generation") for x in diff["changes"])
    if len(sys.argv) == 2:
        sys.exit(0)

    # The upstream endpoint of service 1 and both transit routers are separate
    # OS processes. Omit the second domain for this same-domain RPC contract.
    names = sys.argv[2:]
    assert len(names) == 3 and len(set(names)) == 3
    net = deployment["network"]
    net["rpc"] = net["rpc"][:1]
    net["gateways"] = []
    net["channels"] = net["channels"][:3]
    project.write_text(json.dumps(deployment))
    host = Host(cli)
    with ExitStack() as stack:
        peers = {}
        for device in deployment["devices"]:
            ports = []
            for runtime in device["runtimes"]:
                node = runtime["nodes"][0]
                if node["domain"] != 1:
                    continue
                for interface in runtime["interfaces"]:
                    ports.append(dict(interface=interface, role="participant", source=names[interface-1],
                                      local_node=[1, node["id"], node["generation"]]))
            if not ports:
                continue
            doc = work / (device["uid"] + ".json")
            doc.write_text(json.dumps(ports))
            s = RoutedSession(host, project, doc, work / "generations.db", "isolated vcan fixture",
                              echo=1 if device["uid"] == "Bridge" else None)
            peers[device["uid"]] = stack.enter_context(s)
        for session in peers.values():
            wait(session.network, lambda v: v["active"])
        tx = peers["Host"].submit_routed(1, bytes.fromhex("fedc1234"))
        assert tx["generation"] == 7
        def done(snapshot):
            return any(r["service"] == 1 and r["completions"] for r in snapshot["rpc"])
        source = wait(peers["Host"].network, done)
        row = next(r for r in source["rpc"] if r["service"] == 1)
        assert row["response_hex"] == "fedc1234" and row["remote_outcome"] == "reported_success", row
        for name in ("Relay A", "Relay B"):
            router = peers[name].network()["stations"][0]
            assert len(router["channels"]) == 2 and all(c["frames_received"] and c["frames_accepted"] for c in router["channels"])

