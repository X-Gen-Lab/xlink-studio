"""Object transfer and restart over two independent native CLI processes."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "sdk/python"))
from xlink_host import Host, StreamSession

host = Host(Path(sys.argv[1]).resolve())
provider = sys.argv[2]

def wait(read, accept):
    end = time.monotonic() + 12
    while True:
        row = read()
        if accept(row):
            return row
        assert row["state"] not in ("failed", "stopped") and time.monotonic() < end, row
        time.sleep(.01)

with tempfile.TemporaryDirectory() as tmp:
    work = Path(tmp)
    project = work / "project.json"
    cfg = json.loads((root / "examples/object-stream.json").read_text())
    profile = cfg["services"][0]
    profile["initial_credit"] = 0
    src = work / "log.bin"
    payload = bytes(range(256)) * 12 + b"end"
    src.write_bytes(payload)
    descriptor = json.loads(subprocess.check_output([host.executable,"object-describe","--file",src,"--type","log"]))
    assert descriptor == dict(type="log",size=len(payload),sha256=hashlib.sha256(payload).hexdigest())
    sender_db, receiver_db = work/"sender.db", work/"receiver.db"

    def peer(side):
        addr = profile["source" if side=="sender" else "target"]
        ports=work/(side+".json")
        ports.write_text(json.dumps([dict(interface=10,role="participant",source=provider,local_node=[addr[0],addr[1],addr[3]])]))
        return StreamSession(host,project,ports,work/"generations.db","isolated test network")

    for restart in (False,True):
        if restart:
            profile["source"][3]+=1
            profile["target"][3]+=1
            profile["mapping_generation"]+=1
        project.write_text(json.dumps(cfg))
        with peer("sender") as sender, peer("receiver") as receiver:
            recovery = receiver_db if restart else None
            first=sender.start_transfer(200,descriptor,sender_db,"test-log",source_file=src,receiver_checkpoint=recovery)
            if restart:
                assert first["protocol_stream_id"] != old_stream
            old_stream=first["protocol_stream_id"]
            second=receiver.start_transfer(200,descriptor,receiver_db,"test-log",incoming_stream=old_stream,
                                           receiver_checkpoint=recovery,auto_credit=restart)
            send=lambda: sender.transfer(first["transfer_id"])
            recv=lambda: receiver.transfer(second["transfer_id"])
            if not restart:
                wait(recv,lambda s:s["state"]=="active")
                wait(send,lambda s:s["state"]=="active")
                assert send()["peer_confirmed"]==0 and recv()["durable_offset"]==0
                sender.pause_transfer(first["transfer_id"])
                for _ in range(2):
                    receiver.grant_credit(second["transfer_id"],256)
                assert send()["locally_queued"]==0
                sender.resume_transfer(first["transfer_id"])
                done=wait(send,lambda s:s["peer_confirmed"]==256)
                wait(recv,lambda s:s["durable_offset"]==256)
                assert done["credit_limit"]==256 and done["durable_offset"] is None
                sender.cancel_transfer(first["transfer_id"])
            else:
                done=wait(send,lambda s:s["state"]=="finished")
                stored=wait(recv,lambda s:s["verified_local"] and s["state"]=="finished")
                assert done["fin_ack_received"] and done["peer_confirmed"]==len(payload)
                assert done["resume_offset"] == 256 and done["progress_elapsed_us"] > 0
                assert abs(done["prefix_bytes_per_s"] * done["progress_elapsed_us"] / 1e6 - (len(payload)-256)) < 0.001
                assert not done["verified_local"] and done["durable_offset"]==256
                assert stored["durable_offset"]==len(payload) and stored["peer_confirmed"] is None
    def manifest(path):
        return json.loads(subprocess.check_output([host.executable,"stream-manifest","--manifest",path]))
    assert manifest(sender_db)["last_confirmed_offset"]==len(payload)
    assert manifest(receiver_db)["resume_offset"]==256 and manifest(receiver_db)["state"]=="verified"
    dest=work/"received.bin"
    export=[host.executable,"stream-export","--manifest",receiver_db,"--output",dest]
    subprocess.run(export,check=True)
    assert dest.read_bytes()==payload
    assert subprocess.run(export,capture_output=True).returncode and dest.read_bytes()==payload

    # Empty objects still require OPEN and FIN_ACK. Keep the newly allocated ID
    # available while the receiver is armed, without starting a retry clock.
    profile["source"][3] += 1
    profile["target"][3] += 1
    profile["mapping_generation"] += 1
    project.write_text(json.dumps(cfg))
    empty = work/"empty.bin"
    empty.write_bytes(b"")
    obj = dict(type="empty",size=0,sha256=hashlib.sha256(b"").hexdigest())
    with peer("sender") as sender, peer("receiver") as receiver:
        first = sender.start_transfer(200,obj,work/"empty-tx.db","test-empty",source_file=empty,start_paused=True)
        tx = first["transfer_id"]
        armed = wait(lambda:sender.transfer(tx),lambda r:r["state"]=="armed")
        assert armed["paused"] and armed["peer_confirmed"] is None
        second = receiver.start_transfer(200,obj,work/"empty-rx.db","test-empty",incoming_stream=first["protocol_stream_id"])
        sender.resume_transfer(tx)
        done = wait(lambda:sender.transfer(tx),lambda r:r["fin_ack_received"])
        assert done["peer_confirmed"]==0 and done["feedback_record"]["record"]>0
        assert sender.transfers()[0]["transfer_id"]==tx
