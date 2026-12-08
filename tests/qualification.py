"""Exercise software qualification and fail-closed trace and disk-error reporting."""
import json
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import unittest

CLI, SOAK, ROOT = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(sys.argv[3]).resolve()
TOOL = ROOT / "tools/qualification.py"
sys.argv = sys.argv[:1]


class Qualification(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)

    def check_trace(self, cap, ref, name, code):
        out = self.dir / name
        run = subprocess.run([sys.executable, TOOL, "compare-trace", "--cli", CLI,
                              "--capture", cap, "--reference", ref, "--output", out],
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, code, run.stderr)
        return json.loads((out / "report.json").read_text(encoding="utf-8"))

    def test_ordered_comparison(self):
        cap = self.dir / "capture"
        subprocess.run([CLI, "simulate", "--count", "2", "--capture", cap, "--summary"], check=True)
        ref = self.dir / "reference.jsonl"
        def frame(sequence):
            return dict(interface=1, can_id=134218019, flags=1, dlc=8,
                        data=sequence.to_bytes(4, "little").hex()+"85ff2d00")
        rows = [frame(0x01020304), frame(0x01020305)]
        ref.write_text("".join(json.dumps(row)+"\n" for row in rows), encoding="utf-8")
        result = self.check_trace(cap, ref, "match", 0)
        self.assertEqual(result["matched_ordered_frames"], 2)
        self.assertIsNone(result["physical_qualification"])
        ref.write_text(json.dumps(rows[1])+"\n", encoding="utf-8")
        result = self.check_trace(cap, ref, "mismatch", 1)
        self.assertIn("position 1", result["error"])

    def test_wall_time_smoke(self):
        out = self.dir / "wall"
        run = subprocess.run([sys.executable, TOOL, "software", "--bin-dir", SOAK.parent,
                              "--project", ROOT/"examples/two-domain.json", "--seconds", "1",
                              "--output", out], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        report = json.loads((out/"report.json").read_text(encoding="utf-8"))
        self.assertFalse(report["wall_72h_observed"])
        self.assertGreater(report["virtual_can"]["received"], 0)

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux per-process file size fault")
    def test_archive_write_failure(self):
        import resource
        cap = self.dir / "full"
        def file_limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (65536, 65536))
        run = subprocess.run([CLI, "simulate", "--count", "10000", "--capture", cap, "--capture-only",
                              "--summary"], preexec_fn=file_limit, capture_output=True, timeout=20)
        self.assertNotEqual(run.returncode, 0)
        self.assertTrue(run.stderr.strip())
        replay = subprocess.run([CLI, "replay", "--session", cap, "--summary"], capture_output=True)
        self.assertIn(replay.returncode, (2, 3), replay.stdout)


if __name__ == "__main__":
    unittest.main()
