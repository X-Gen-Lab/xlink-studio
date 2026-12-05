"""Run one real server and client on the selected CAN provider, through the public Python API."""
import json
import sys
import tempfile
import time
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "sdk/python"))
from xlink_host import Host, TransactionSession

host = Host(Path(sys.argv[1]).resolve())
provider = sys.argv[2]
project = root / "examples/reliable-services.json"

def wait(read, accept):
    end = time.monotonic() + 7
    while True:
        value = read()
        if accept(value):
            return value
        assert time.monotonic() < end, value
        time.sleep(.01)

def refused(fn):
    try:
        fn()
    except RuntimeError:
        return
    raise AssertionError("expected refusal")

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    def participant(name, node, **handlers):
        ports = work / (name + ".json")
        ports.write_text(json.dumps([dict(interface=10, role="participant", source=provider, local_node=node)]))
        return TransactionSession(host, project, ports, work / "identities.db", "dedicated test CAN", **handlers)

    fields = dict(linear_velocity=-123, angular_velocity=45)
    with participant("server", [1,258,9], echo_service=100, accept_event=101) as server:
        with participant("client", [1,257,7]) as client:
            for peer in (server, client):
                wait(peer.services, lambda states: len(states)==2 and all(s["active"] for s in states))
            refused(lambda: client.submit(100, dict(fields, linear_velocity=32768), 1000000))
            rpc = client.submit(100, fields, 2400000, operation_key="test-velocity")
            result = wait(lambda: client.inspect(rpc), lambda r: r["state"]=="settled")
            assert result["remote"]=="reported_success" and result["request"]==result["response"]=="85ff2d00", result
            assert result["transaction"] is not None and result["operation_key"]=="test-velocity" and result["feedback_record"], result
            event = client.submit(101, fields, 2400000)
            receipt = wait(lambda: client.inspect(event), lambda r: r["state"]=="settled")
            assert receipt["completion"]=="peer_delivered" and receipt["remote"]=="unknown", receipt
            assert receipt["message"]!=result["message"] and receipt["transaction"] is None
            assert [s["adoptions"] for s in server.services()]==[1,1]
            assert len(client.operations())==2
            changes = client.changes()
            assert not changes["gap"] and any(c["operation"]==rpc and c["state"]=="settled" for c in changes["entries"])
            client.forget(rpc)
            assert client.changes(changes["cursor"])["entries"][0]["forgotten"]
            refused(lambda: client.inspect(rpc))
