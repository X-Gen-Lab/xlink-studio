"""Check an output of the pinned SDK generator through installed Studio entry points."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

cli, source, *providers = sys.argv[1:]
root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "sdk/python"))
from xlink_host import Host, TransactionSession

def run(*args, status=0):
    result = subprocess.run([cli, *map(str, args)], text=True, capture_output=True, timeout=15)
    assert result.returncode == status, (args, result.stderr, result.stdout)
    return result.stdout

def wait(read, accept):
    until = time.monotonic() + 6
    while True:
        value = read()
        if accept(value):
            return value
        assert time.monotonic() < until, value
        time.sleep(.01)

with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    generated = work / "generated"
    subprocess.run([sys.executable, str(root / "tools/generate_deployment.py"),
                    str(root / "tests/fixtures/sdk3-generated-robot.json"),
                    "--sdk-source", source, "--output", str(generated)], check=True, timeout=45)
    manifest = generated / "manifest.json"
    report = json.loads(run("sdk-deployment", "--manifest", manifest))
    assert Host(Path(cli).resolve()).sdk_deployment(manifest) == report
    assert report["manifest"]["name"] == "generated_robot"
    assert report["resource_report"]["bounds_us"]["display_speed"] == 920
    assert [f["name"] for f in report["manifest"]["flows"]] == [
        "local_speed", "display_speed", "set_limit", "set_limit_reply"]
    checked = json.loads(run("validate", "--project", manifest))
    assert checked["manifest_sha256"] == report["manifest_sha256"]
    assert checked["flows"] == 1 and checked["services"] == 1
    assert checked["omitted_flows"] == ["local_speed"]
    capture = work / "reference.xcap"
    records = run("simulate", "--project", manifest, "--count", 2, "--capture", capture)
    assert records == run("replay", "--session", capture)
    frame = json.loads(records.splitlines()[0])
    assert frame["data"] == "0403020185ff2d00" and frame["state"] == "decoded"
    header = json.loads((capture / "manifest.json").read_text(encoding="utf-8"))
    assert header["sdk_version"] == "3.0.0"
    assert header["deployment"]["sdk_deployment"]["manifest_sha256"] == checked["manifest_sha256"]

    if providers:
        host = Host(Path(cli))
        def participant(name, node, **kwargs):
            ports = work / f"{name}.json"
            ports.write_text(json.dumps([dict(interface=2, role="participant",
                                              source=providers[0], local_node=node)]))
            return TransactionSession(host, manifest, ports, work / "generations.db",
                                      "dedicated test CAN", **kwargs)

        with participant("server", [1, 513, 11], echo_service=70003) as server:
            with participant("client", [1, 257, 7]) as client:
                for side in (server, client):
                    wait(side.services, lambda rows: rows and rows[0]["active"])
                assert any(c["kind"] == "rpc_call" and c["binding"] == 70003
                           and c["availability"] == "authorized" for c in client.capabilities())
                assert all(c["availability"] == "unavailable" for c in server.capabilities()
                           if c["kind"] == "rpc_call")
                operation = client.submit(70003, {"limit": 1200}, 80000)
                outcome = wait(lambda: client.inspect(operation), lambda row: row["state"] == "settled")
                assert outcome["remote"] == "reported_success" and outcome["response"] == "b004", outcome
                assert server.services()[0]["adoptions"] == 1
                rows = client.operation_history()
                assert len(rows) == 1 and rows[0]["id"] == operation and rows[0]["kind"] == "RPC"
                assert rows[0]["remote"] == "reported_success"
                assert rows[0]["evidence_origins"] == ["local_runtime", "peer_reported"]

    projection = generated / "studio.json"
    original = projection.read_text(encoding="utf-8")
    mismatched = json.loads(original)
    mismatched["services"][0]["feedback_can"] += 1
    projection.write_text(json.dumps(mismatched), encoding="utf-8")
    run("validate", "--project", manifest, status=2)
    projection.write_text(original, encoding="utf-8")
    budget = generated / "resource_report.json"
    mismatched = json.loads(budget.read_text(encoding="utf-8"))
    mismatched["bounds_us"]["display_speed"] -= 1
    budget.write_text(json.dumps(mismatched), encoding="utf-8")
    run("validate", "--project", manifest, status=2)
