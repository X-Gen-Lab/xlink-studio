"""Cross-platform acquisition contracts for each geometry; PTY covers Unix UART."""
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
CLI = sys.argv.pop(1)
class RawIO(unittest.TestCase):
    def record(self, uri, produce):
        with tempfile.TemporaryDirectory() as tmp:
            session=Path(tmp)/"session"
            with subprocess.Popen([CLI,"listen","--interface",uri,"--seconds","2","--capture",str(session)],
                                 stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True) as proc:
                try:
                    produce()
                    output,errors=proc.communicate(timeout=10)
                    self.assertEqual(proc.returncode,0,errors)
                finally:
                    if proc.poll() is None:
                        proc.kill()
                        proc.wait()
            replay=subprocess.check_output([CLI,"replay","--session",str(session)],text=True)
            self.assertEqual(output,replay)
            return [json.loads(line) for line in output.splitlines()]
    def test_udp_keeps_large_datagram_and_sender(self):
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as reservation:
            reservation.bind(("127.0.0.1",0))
            port=reservation.getsockname()[1]
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as tx:
            tx.bind(("127.0.0.1",0))
            data=bytes(range(256))*5
            def produce():
                time.sleep(.5)
                for sample in (data,b"",b"abc"):
                    tx.sendto(sample,("127.0.0.1",port))
            rows=self.record(f"udp://127.0.0.1:{port}",produce)
            self.assertEqual([bytes.fromhex(r["data"]) for r in rows],[data,b"",b"abc"])
            self.assertEqual(rows[0]["port"],tx.getsockname()[1])
            self.assertNotIn("can_id",rows[0])
    def test_tcp_keeps_all_stream_bytes(self):
        with socket.socket(socket.AF_INET,socket.SOCK_STREAM) as server:
            server.bind(("127.0.0.1",0));server.listen();server.settimeout(4)
            data=bytes(range(150))*100
            def produce():
                client,_=server.accept()
                with client:
                    client.sendall(data)
            rows=self.record(f"tcp://127.0.0.1:{server.getsockname()[1]}",produce)
            self.assertTrue(all(r["media"]=="byte-stream" for r in rows))
            self.assertEqual(b"".join(bytes.fromhex(r["data"]) for r in rows),data)
    @unittest.skipUnless(os.name=="posix","requires a POSIX PTY")
    def test_uart_reads_stream(self):
        import pty
        master,slave=pty.openpty()
        try:
            def produce():
                time.sleep(.5)
                os.write(master,b"XLink\x00\xfe")
            rows=self.record("uart://"+os.ttyname(slave)+"?baud=115200",produce)
            self.assertEqual(b"".join(bytes.fromhex(r["data"]) for r in rows),b"XLink\x00\xfe")
        finally:
            os.close(master);os.close(slave)
if __name__=="__main__":
    unittest.main()
