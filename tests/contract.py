"""Exercise normal CLI entry points against known bytes and damaged captures."""
import copy
from contextlib import closing
import hashlib
import json
import shutil
import sqlite3
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
CLI, ROOT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
sys.argv = sys.argv[:1]

class Contracts(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.project = json.loads((ROOT / "examples/velocity.json").read_text())
    def run_cli(self, *args, code=0):
        result = subprocess.run([str(CLI), *map(str,args)], capture_output=True, text=True)
        self.assertEqual(result.returncode, code, result.stderr)
        return [json.loads(line) for line in result.stdout.splitlines()], result.stderr
    def save(self, doc, name="project.json"):
        p = self.dir / name
        p.write_text(json.dumps(doc))
        return p
    def test_upstream_vector_and_evidence(self):
        raw = ("inspect","--can-id","0x08000123","--data","0403020185ff2d00")
        row = self.run_cli(*raw)[0][0]
        detail = row["detail"]
        self.assertEqual((detail["flow"],detail["sequence"]),(70001,0x01020304))
        self.assertIsNone(detail["source_time_us"])
        self.assertEqual([(f["value"],f["unit"]) for f in detail["fields"]],[(-123,"mm/s"),(45,"mrad/s")])
        self.assertEqual(detail["fields"][1]["bytes"],[{"record":1,"offset":6,"length":2}])
        self.assertEqual(self.run_cli(*raw,"--raw-only")[0][0]["state"],"unmapped")
        self.project["schemas"] = []
        self.assertEqual(self.run_cli(*raw,"--project",self.save(self.project))[0][0]["state"],"unknown_schema")
    def test_canonical_and_provenance(self):
        for mode, count in [("classic",13),("fd",1)]:
            p=ROOT / ("examples/velocity-"+mode+".json")
            rows,_=self.run_cli("simulate","--project",p)
            last=rows[-1]["detail"]
            self.assertEqual(last["source_records"],list(range(1,count+1)))
            fields=last["fields"]
            self.assertEqual([f["raw"] for f in fields],[-123,45])
            for f in fields:
                fragments=[bytes.fromhex(rows[r["record"]-1]["data"])[r["offset"]:r["offset"]+r["length"]] for r in f["bytes"]]
                self.assertEqual(int.from_bytes(b"".join(fragments),"little",signed=True),f["raw"])
    def test_duplicate_timeout_corruption(self):
        compact,_=self.run_cli("simulate","--count","4","--fault","duplicate")
        self.assertEqual([r["state"] for r in compact].count("decoded"),4)
        self.assertEqual([r["state"] for r in compact].count("duplicate"),4)
        p=ROOT/"examples/velocity-classic.json"
        for fault,state in [("drop-last","timeout"),("corrupt","corrupt")]:
            rows,_=self.run_cli("simulate","--project",p,"--fault",fault)
            self.assertIn(state,[r["state"] for r in rows])
            self.assertNotIn("decoded",[r["state"] for r in rows])
    def test_repeated_segments_keep_original_evidence(self):
        for mode, count in (("classic", 13), ("fd", 1)):
            project = ROOT / f"examples/velocity-{mode}.json"
            rows, _ = self.run_cli("simulate", "--project", project, "--fault", "duplicate")
            decoded = [r["detail"] for r in rows if r["state"] == "decoded"]
            self.assertEqual(len(decoded), 1)
            self.assertEqual(decoded[0]["source_records"], list(range(1, 2 * count, 2)))
            for field in decoded[0]["fields"]:
                spans = field["bytes"]
                self.assertTrue(all(s["record"] % 2 == 1 for s in spans))
                raw = b"".join(bytes.fromhex(rows[s["record"] - 1]["data"])[
                    s["offset"]:s["offset"] + s["length"]] for s in spans)
                self.assertEqual(int.from_bytes(raw, "little", signed=True), field["raw"])

    def test_restart_isolation(self):
        rows,_=self.run_cli("simulate","--project",ROOT/"examples/velocity-fd.json")
        self.project["flows"][0].update(mode="fd")
        self.project["flows"][0]["source"][2] += 1
        row=self.run_cli("inspect","--project",self.save(self.project),"--can-id","0x08000123","--fd","--data",rows[0]["data"])[0][0]
        self.assertEqual(row["state"],"denied")
    def test_bounded_capture_tail_recovery_and_index(self):
        folder=self.dir/"test.xcap"
        live,_=self.run_cli("simulate","--seed","19","--count","601","--capture",folder)
        replay,summary=self.run_cli("replay","--session",folder)
        self.assertEqual(replay,live)
        self.assertTrue(json.loads(summary)["complete"])
        with closing(sqlite3.connect(folder/"index.sqlite")) as db:
            self.assertEqual(db.execute("select sum(count) from blocks").fetchone()[0],602)
        self.run_cli("simulate","--capture",folder,code=2)
        data=(folder/"records.xcap").read_bytes()
        (folder/"records.xcap").write_bytes(data[:-35])
        recovered,summary=self.run_cli("replay","--session",folder,code=3)
        self.assertFalse(json.loads(summary)["complete"])
        self.assertGreater(len(recovered),0)
        self.assertEqual(recovered,live[:len(recovered)])
        damaged=bytearray(data)
        damaged[56]^=1
        (folder/"records.xcap").write_bytes(damaged)
        self.assertIn("checksum",self.run_cli("replay","--session",folder,code=2)[1])
    def test_previous_release_capture(self):
        session = ROOT / "tests/fixtures/studio-0.1.0"
        rows, summary = self.run_cli("replay", "--session", session)
        self.assertTrue(json.loads(summary)["complete"])
        self.assertEqual(json.loads(summary)["records"], 39)
        # Digest of the 0.1.0 CLI's original JSON observations, including raw
        # bytes, transaction identities, field values and record/byte references.
        canonical = json.dumps(rows, sort_keys=True, separators=(",", ":")).encode()
        self.assertEqual(hashlib.sha256(canonical).hexdigest(),
                         "95441d11e0793d50a8ca7d6e8b5d84db91a92f9ab6fa2176955509cf811fe045")
        report = json.loads(subprocess.check_output([CLI, "analyze", "--session", session], text=True))
        self.assertEqual(report["outstanding_requests"], 0)
        self.assertEqual([f["request_to_response"]["observations"] for f in report["flows"]
                          if f["request_to_response"] is not None], [2])

    def test_python_host_capture_and_replay(self):
        sys.path.insert(0, str(ROOT / "sdk/python"))
        self.addCleanup(sys.path.pop, 0)
        from xlink_host import Host
        host = Host(CLI)
        session = self.dir / "python.xcap"
        live = list(host.simulate(ROOT / "examples/velocity-classic.json", count=2, capture=session))
        self.assertEqual([r["state"] for r in live].count("decoded"), 2)
        self.assertEqual(list(host.replay(session)), live)
        manifest = json.loads((session / "manifest.json").read_text())
        lock = json.loads((ROOT / "dependencies/xlink.json").read_text())
        self.assertEqual(manifest["sdk_version"], lock["sdk"]["version"])
        self.assertIn(manifest["sdk_commit"], (None, lock["sdk"]["commit"]))

    def test_seek_reconstructs_partial_message(self):
        folder=self.dir/"replay.xcap"
        self.run_cli("simulate","--project",ROOT/"examples/velocity-classic.json","--capture",folder)
        rows,_=self.run_cli("replay","--session",folder,"--from-us","6")
        self.assertEqual(rows[-1]["detail"]["source_records"],list(range(1,14)))
    def test_schema_and_admission(self):
        j=self.project
        j["schemas"][0]["fields"][1]["offset"]=1
        self.run_cli("validate","--project",self.save(j),code=2)
        b=json.loads((ROOT/"examples/budget.json").read_text())
        self.assertEqual(self.run_cli("budget","--input",self.save(b))[0][0]["slack_us"],2620)
        del b["bounds"]
        self.assertEqual(self.run_cli("budget","--input",self.save(b))[0][0]["status"],"unsupported")
    def test_request_and_response_are_observations(self):
        for kind in ("REQUEST","RESPONSE"):
            j=copy.deepcopy(self.project)
            j["flows"][0].update(kind=kind,mode="fd",schema=5)
            j["schemas"][0].update(id=5,size=2,name="status-v1",fields=[{"name":"status","type":"u16","offset":0}])
            rows,_=self.run_cli("simulate","--project",self.save(j))
            self.assertEqual(rows[-1]["detail"]["transaction_id"],1)
            self.assertEqual(rows[-1]["detail"]["kind"],kind)
    def test_multiflow_namespace_and_protection(self):
        row=copy.deepcopy(self.project["flows"][0])
        row.update(id=70002,can_id=row["can_id"]+1)
        self.project["flows"].append(row)
        rows,_=self.run_cli("simulate","--project",self.save(self.project),"--count","2")
        self.assertEqual([o["detail"]["flow"] for o in rows],[70001,70002,70001,70002])
        row["can_id"]=self.project["flows"][0]["can_id"] ^ (1<<26)
        self.run_cli("validate","--project",self.save(self.project),code=2)
        row["can_id"] += 1
        row["requires"]=["end-to-end-authentication"]
        self.run_cli("validate","--project",self.save(self.project),code=2)
    def test_capture_schema_integrity_and_pcapng(self):
        folder=self.dir/"sample.xcap"
        self.run_cli("simulate","--capture",folder)
        data=subprocess.check_output([CLI,"pcapng","--session",folder])
        groups={}
        while data:
            kind,n=struct.unpack_from("<II",data)
            self.assertEqual(n,struct.unpack_from("<I",data,n-4)[0])
            groups[kind]=data[8:n-4]
            data=data[n:]
        self.assertEqual(struct.unpack_from("<H",groups[1])[0],227)
        self.assertEqual(groups[6][20:24],bytes.fromhex("88000123"))
        self.assertEqual(groups[6][28:36],bytes.fromhex("0403020185ff2d00"))
        manifest=folder/"manifest.json"
        snap=json.loads(manifest.read_text())
        snap["deployment"]["revision"]="changed"
        manifest.write_text(json.dumps(snap))
        self.assertIn("digest mismatch",self.run_cli("replay","--session",folder,code=2)[1])
    def test_workspace_snapshot_and_capacity(self):
        import concurrent.futures
        source=ROOT/"examples/chassis"
        shutil.copytree(source,self.dir/"chassis")
        workspace=self.dir/"chassis"/"chassis.xlink.json"
        self.run_cli("validate","--project",workspace)
        self.run_cli("simulate","--project",workspace,"--capture",self.dir/"snapshot")
        (workspace.parent/"types.json").write_text("[]")
        self.run_cli("validate","--project",workspace,code=2)
        self.assertEqual(self.run_cli("replay","--session",self.dir/"snapshot")[0][0]["state"],"decoded")
        f=self.project["flows"][0]
        self.project["flows"]=[dict(f,id=f["id"]+i,can_id=f["can_id"]+i,
            source=[1+2*i,64,7],destination=[2+2*i,65,9]) for i in range(128)]
        large=self.save(self.project)
        def simulate_session(_):
            _,summary=self.run_cli("simulate","--project",large,"--count","2","--period-us","1000","--summary")
            self.assertEqual(json.loads(summary)["states"],{"decoded":256})
        with concurrent.futures.ThreadPoolExecutor(max_workers=16) as pool:
            list(pool.map(simulate_session,range(16)))
    def test_passive_rpc_correlation(self):
        j=self.project
        request=j["flows"][0]
        request.update(kind="REQUEST",mode="fd",schema=5)
        response=dict(request,kind="RESPONSE",id=request["id"]+1,can_id=request["can_id"]+1,
                      source=request["destination"],destination=request["source"])
        j["flows"].append(response)
        j["schemas"]=[dict(id=5,version=1,name="state",size=2,fields=[dict(name="value",type="u16",offset=0)])]
        session=self.dir/"rpc.xcap"
        self.run_cli("simulate","--project",self.save(j),"--count","4","--capture",session,"--capture-only")
        report=json.loads(subprocess.check_output([CLI,"analyze","--session",session],text=True))
        self.assertEqual(report["outstanding_requests"],0)
        self.assertEqual(report["flows"][1]["request_to_response"]["observations"],4)
        self.assertEqual(report["flows"][0]["arrival_interval"]["p50_us"],10000)
    def test_scoped_diagnostics_comparison(self):
        slow, fast = self.dir / "slow", self.dir / "fast"
        for target, period in [(slow, 10000), (fast, 5000)]:
            self.run_cli("simulate", "--capture", target, "--count", "300", "--period-us", str(period), "--summary")
        report = json.loads(subprocess.check_output(
            [CLI, "analyze", "--session", fast, "--compare", slow], text=True))
        self.assertEqual(report["flows"][0]["arrival_interval"]["window_peak_to_peak_us"], 0)
        self.assertEqual(report["links"][0]["observed_frames_per_s"], 200)
        self.assertIsNone(report["links"][0]["measured_bus_load_percent"])
        self.assertIsNone(report["links"][0]["modeled_load_percent"])
        self.assertEqual(len(report["timeline"]), 256)
        self.assertEqual(report["timeline_older_entries"], 44)
        self.assertEqual(report["timeline"][-1]["source_records"], [300])
        diff = report["comparison"]
        self.assertTrue(diff["same_deployment"])
        self.assertNotEqual(diff["reference_session"], diff["current_session"])
        self.assertEqual(diff["matched_flows"][0]["median_interval_delta_us"], -5000)
        other = self.dir / "other"
        self.run_cli("simulate", "--project", ROOT / "examples/two-domain.json", "--capture", other, "--summary")
        diff = json.loads(subprocess.check_output(
            [CLI, "analyze", "--session", fast, "--compare", other], text=True))["comparison"]
        self.assertFalse(diff["same_deployment"])
        self.assertEqual(diff["matched_flows"], [])

    def test_multi_interface_capture_and_replay(self):
        project = ROOT / "examples/two-domain.json"
        folder = self.dir / "multi.xcap"
        rows, _ = self.run_cli("simulate", "--project", project, "--count", "2", "--capture", folder)
        self.assertEqual((folder / "records.xcap").read_bytes()[:8], b"XCAPv3\r\n")
        replay, summary = self.run_cli("replay", "--session", folder)
        self.assertEqual(replay, rows)
        self.assertTrue(json.loads(summary)["complete"])
        matches = [row for row in rows if row["state"] == "decoded"]
        self.assertEqual([(r["interface"], r["detail"]["domain"], r["detail"]["source_generation"])
                          for r in matches], [(10, 1, 7), (20, 2, 70)] * 2)
        self.assertEqual(len({r["can_id"] for r in matches}), 1)
        for row in matches:
            refs = row["evidence"]["raw_records"]
            self.assertEqual(len(refs), 13)
            self.assertEqual(row["evidence"]["origin"], "local_protocol_runtime")
            self.assertEqual(row["evidence"]["mapping_generation"], 100 + row["interface"] // 10)
            for ref in refs:
                raw = rows[ref["record"] - 1]
                self.assertEqual(raw["interface"], row["interface"])
                self.assertEqual(raw["link_generation"], row["link_generation"])
            for field in row["detail"]["fields"]:
                physical = b"".join(bytes.fromhex(rows[ref["record"] - 1]["data"])[
                    ref["offset"]:ref["offset"] + ref["length"]] for ref in field["bytes"])
                self.assertEqual(int.from_bytes(physical, "little", signed=True), field["raw"])
        report = json.loads(subprocess.check_output([CLI, "analyze", "--session", folder], text=True))
        self.assertEqual([(r["domain"], r["node"]) for r in report["nodes"]], [(1, 257), (2, 257)])
        pcap = subprocess.check_output([CLI, "pcapng", "--session", folder])
        links, packets = 0, set()
        while pcap:
            kind, size = struct.unpack_from("<II", pcap)
            links += kind == 1
            if kind == 6:
                packets.add(struct.unpack_from("<I", pcap, 8)[0])
            pcap = pcap[size:]
        self.assertEqual((links, packets), (2, {0, 1}))

    def test_rpc_evidence_stays_on_observed_interface(self):
        doc = json.loads((ROOT / "examples/two-domain.json").read_text())
        first, second = doc["flows"]
        second["source"], second["destination"] = first["destination"], first["source"]
        first.update(kind="REQUEST", schema=12)
        second.update(kind="RESPONSE", schema=12)
        doc["schemas"].append({"id":12, "version":1, "size":1, "name":"state",
                               "fields":[{"name":"value", "type":"u8", "offset":0}]})
        doc["devices"] = []
        folder = self.dir / "two-path-rpc.xcap"
        rows, _ = self.run_cli("simulate", "--project", self.save(doc), "--capture", folder)
        decoded = [(r["interface"], r["detail"]["transaction_id"]) for r in rows if r["state"] == "decoded"]
        self.assertEqual(decoded, [(10, 1), (20, 1)])
        report = json.loads(subprocess.check_output([CLI, "analyze", "--session", folder], text=True))
        self.assertEqual(report["outstanding_requests"], 1)
        self.assertEqual(report["unpaired_responses"], 1)

    def test_multi_interface_namespace_validation(self):
        doc = json.loads((ROOT / "examples/two-domain.json").read_text())
        self.run_cli("validate", "--project", self.save(doc))
        args = ("inspect", "--project", self.save(doc), "--can-id", "0x08000123",
                "--data", "0403020185ff2d00")
        self.assertIn("--interface-id", self.run_cli(*args, code=2)[1])
        self.assertEqual(self.run_cli(*args, "--interface-id", "10")[0][0]["interface"], 10)
        ambiguous = copy.deepcopy(doc)
        ambiguous["interfaces"][1]["link"] = 1
        self.assertIn("shared link", self.run_cli("validate", "--project", self.save(ambiguous),
                                                 code=2)[1])
        missing_endpoint = copy.deepcopy(doc)
        missing_endpoint["devices"][0]["runtimes"][0]["nodes"][0]["endpoints"] = []
        self.assertIn("endpoint", self.run_cli("validate", "--project", self.save(missing_endpoint),
                                              code=2)[1])
        unbound_runtime = copy.deepcopy(doc)
        unbound_runtime["devices"][0]["runtimes"][0]["interfaces"] = [20]
        self.assertIn("flow link", self.run_cli("validate", "--project", self.save(unbound_runtime),
                                               code=2)[1])

    def test_reject_implicit_send(self):
        _,err=self.run_cli("send","--interface","vcan0","--can-id","1","--data","00",code=2)
        self.assertIn("--participant",err)
if __name__=="__main__":
    unittest.main()
