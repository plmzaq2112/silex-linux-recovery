"""The UI's SIGCHLD disposition must never turn worker failure into success."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
RUNNER = ROOT / "overlay/usr/local/sbin/silex-task"
MODULES = ROOT / "overlay/usr/local/lib/silex"
WRAPPER = """
import pathlib, runpy, signal, sys
sys.path.insert(0, sys.argv[1])
import task_state
task_state.STATE_DIRECTORY = pathlib.Path(sys.argv[2])
signal.signal(signal.SIGCHLD, signal.SIG_IGN)
sys.argv = [sys.argv[3], 'sha256', sys.argv[4]]
runpy.run_path(sys.argv[0], run_name='__main__')
"""


class TaskRunnerTests(unittest.TestCase):
    def fixture(self, directory, body):
        source = directory / "source"
        source.write_text("test")
        tools = directory / "tools"
        tools.mkdir()
        program = tools / "sha256sum"
        program.write_text("#!/bin/sh\n" + body)
        program.chmod(0o755)
        environment = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"])
        command = [sys.executable, "-c", WRAPPER, str(MODULES), str(directory / "state"), str(RUNNER), str(source)]
        return command, environment

    def test_worker_exit_code_survives_ignored_sigchld_launcher(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            command, environment = self.fixture(directory, "exit 7\n")
            result = subprocess.run(command, env=environment, capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 7)
            state = json.loads((directory / "state/current.json").read_text())
            self.assertEqual(state["phase"], "FAILED")
            self.assertIn("status 7", state["error"])

    def test_interrupt_stops_worker_before_releasing_task(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            pid_path = directory / "worker.pid"
            command, environment = self.fixture(directory,
                'echo $$ > "$WORKER_PID_FILE"\necho worker-ready\nexec sleep 30\n')
            environment["WORKER_PID_FILE"] = str(pid_path)
            parent = subprocess.Popen(command, env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            child = None
            try:
                until = time.monotonic() + 5
                while not pid_path.exists() and time.monotonic() < until:
                    time.sleep(0.02)
                child = int(pid_path.read_text())
                parent.send_signal(signal.SIGINT)
                parent.communicate(timeout=10)
                self.assertNotEqual(parent.returncode, 0)
                with self.assertRaises(ProcessLookupError):
                    os.kill(child, 0)
                state = json.loads((directory / "state/current.json").read_text())
                self.assertFalse(state["active"])
                self.assertEqual(state["phase"], "FAILED")
            finally:
                if parent.poll() is None:
                    parent.kill(); parent.wait()
                if child is not None:
                    try:
                        os.killpg(child, signal.SIGKILL)
                    except ProcessLookupError:
                        pass
