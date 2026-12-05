"""Headless automation through the same versioned CLI used by the Qt workbench."""
import json
import os
import subprocess
from pathlib import Path

class Host:
    def __init__(self, executable=None):
        self.executable = str(executable or os.environ.get("XLINK_CLI", "xlink-cli"))

    def _records(self, *args):
        # stderr carries one summary or an error; stdout carries JSONL observations.
        with subprocess.Popen([self.executable, *map(str,args)], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True, encoding="utf-8") as proc:
            try:
                for line in proc.stdout:
                    yield json.loads(line)
                error = proc.stderr.read()
                if proc.wait():
                    raise RuntimeError(error.strip())
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait()

    def simulate(self, project, count=1, seed=1, capture=None, fault="none"):
        args=["simulate","--project",project,"--count",count,"--seed",seed,"--fault",fault]
        if capture is not None:
            args += ["--capture",capture]
        return self._records(*args)

    def replay(self, session, from_us=0):
        return self._records("replay","--session",session,"--from-us",from_us)

    def listen(self, interface, project, seconds=10, capture=None):
        args=["listen","--interface",interface,"--project",project,"--seconds",seconds]
        if capture is not None:
            args+=["--capture",capture]
        return self._records(*args)

class TransactionSession:
    """A long-lived JSONL participant. Deadlines and SDK progress belong to the host."""
    def __init__(self, host, project, ports, generation_store, isolation_reference,
                 echo_service=None, accept_event=None):
        import threading
        self._lock = threading.Lock()
        args = [host.executable, "session", "--participant", "--project", project,
                "--ports", ports, "--generation-store", generation_store,
                "--isolation-ref", isolation_reference]
        if echo_service is not None:
            args += ["--echo-service", echo_service]
        if accept_event is not None:
            args += ["--accept-event", accept_event]
        self._process = subprocess.Popen(list(map(str, args)), stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True, encoding="utf-8")
        try:
            self.session = self._read()["session"]
        except BaseException:
            self.close()
            raise

    def _read(self):
        line = self._process.stdout.readline()
        if not line:
            raise RuntimeError("transaction host closed its output")
        result = json.loads(line)
        if isinstance(result, dict) and result.get("error"):
            raise RuntimeError(result["error"])
        return result

    def _command(self, name, **values):
        with self._lock:
            self._process.stdin.write(json.dumps(dict(command=name, **values)) + "\n")
            self._process.stdin.flush()
            return self._read()

    def submit(self, service, fields, timeout_us, operation_key=""):
        return self._command("transaction.submit", service=service, fields=fields,
                             timeout_us=timeout_us, operation_key=operation_key)["operation"]

    def inspect(self, operation):
        return self._command("transaction.inspect", operation=operation)

    def changes(self, after=0):
        return self._command("transaction.changes", after=after)

    def operations(self):
        return self._command("transaction.list")

    def cancel(self, operation):
        return self._command("transaction.cancel", operation=operation)

    def forget(self, operation):
        return self._command("transaction.forget", operation=operation)

    def services(self):
        return self._command("transaction.services")

    def close(self):
        with self._lock:
            if not self._process.stdin.closed:
                self._process.stdin.close()
            self._process.wait()
            self._process.stdout.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
