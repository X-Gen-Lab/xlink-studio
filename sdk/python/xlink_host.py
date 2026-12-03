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
