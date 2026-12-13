"""Task records must stay readable and locks must exclude other processes."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import threading
import time
from unittest.mock import patch

MODULES = Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"
sys.path.insert(0, str(MODULES))
import task_state


class TaskStateTests(unittest.TestCase):
    def test_self_owned_task_honors_cancel_with_stale_inherited_environment(self):
        with tempfile.TemporaryDirectory() as temporary, patch.object(task_state, "STATE_DIRECTORY", Path(temporary)):
            task = task_state.Task("install")
            (Path(temporary) / "cancel").write_text(task.data["task_id"])
            with patch.dict(os.environ, {"SILEX_TASK_ID": "f" * 32}):
                self.assertTrue(task_state.cancellation_requested())
                with self.assertRaisesRegex(ValueError, "Cancelled before writing"):
                    task_state.check_cancel()

    def test_confirmation_does_not_accept_a_truthy_string_as_active(self):
        with tempfile.TemporaryDirectory() as temporary, patch.object(task_state, "STATE_DIRECTORY", Path(temporary)):
            task = task_state.Task("install")
            snapshot = dict(task.data, active="False")
            (Path(temporary) / "current.json").write_text(json.dumps(snapshot))
            (Path(temporary) / "confirm").write_text(task.data["task_id"])
            with patch.dict(os.environ, {"SILEX_TASK_ID": task.data["task_id"]}):
                with self.assertRaisesRegex(ValueError, "owner is no longer active"):
                    task_state.wait_confirmation()

    def test_owner_rejects_malformed_json_types_and_completed_phase(self):
        with tempfile.TemporaryDirectory() as temporary, patch.object(task_state, "STATE_DIRECTORY", Path(temporary)):
            task = task_state.Task("install")
            self.assertTrue(task_state.live_owner(task.data))
            with patch.dict(os.environ, {"SILEX_TASK_ID": task.data["task_id"]}):
                for change in ({"active": "False"}, {"active": 1}, {"schema_version": True},
                               {"schema_version": 2}, {"pid": True}, {"pid": "123"},
                               {"process_start": 123}, {"phase": "SUCCEEDED"}, {"phase": []}):
                    with self.subTest(change=change):
                        snapshot = dict(task.data, **change)
                        (Path(temporary) / "current.json").write_text(json.dumps(snapshot))
                        self.assertFalse(task_state.live_owner(snapshot))
                        self.assertFalse(task_state.inherited_task())
                (Path(temporary) / "current.json").write_text("[]")
                self.assertFalse(task_state.inherited_task())
                self.assertFalse(task_state.cancellation_requested())

    @unittest.skipUnless(hasattr(os, "fork"), "Needs Linux process states")
    def test_zombie_owner_does_not_count_as_alive(self):
        child = os.fork()
        if child == 0:
            os._exit(0)
        try:
            until = time.monotonic() + 2
            while time.monotonic() < until:
                fields = Path(f"/proc/{child}/stat").read_text().rsplit(")", 1)[1].split()
                if fields[0] == "Z":
                    break
                time.sleep(0.01)
            self.assertEqual(fields[0], "Z")
            self.assertEqual(task_state.process_start(child), "")
        finally:
            os.waitpid(child, 0)

    def test_phase_durations_and_required_aliases_use_monotonic_time(self):
        with tempfile.TemporaryDirectory() as temporary, \
             patch.object(task_state.time, "monotonic", side_effect=(100.0, 100.0, 102.0, 107.0, 110.0)):
            task = task_state.Task("install", "/tmp/ROM.zip", Path(temporary))
            task.update(phase="WRITING")
            task.update(detail="Still writing")
            task.finish(False, "test interruption")
            self.assertEqual(task.data["phase_timings"], {"PREFLIGHT": 2.0, "WRITING": 8.0})
            self.assertEqual(task.data["started_at"], 100.0)
            self.assertEqual(task.data["updated_at"], 110.0)
            self.assertEqual(task.data["source_name"], "ROM.zip")
            self.assertEqual(task.data["log_path"], task.data["log"])

    def test_file_output_cannot_become_a_confirmation_request(self):
        with tempfile.TemporaryDirectory() as temporary:
            task = task_state.Task("delete", directory=Path(temporary))
            task.update(phase="DELETING")
            task.observe("Awaiting confirmation: text embedded in a filename")
            self.assertEqual(task.data["phase"], "DELETING")
            event = 'SILEX_PROGRESS {"partition":"boot","phase":"WRITING","bytes_done":1,"bytes_total":2}'
            self.assertFalse(task.observe(event))
            self.assertEqual(task.data["phase"], "DELETING")
    def test_preflight_install_and_boot_results_are_distinct(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = task_state.Task("check", directory=directory)
            task.observe("Android installed. Recovery SHA-256: example")
            task.finish(True)
            self.assertEqual(task.data["result_kind"], "preflight")
            self.assertFalse(task.data["install_verified"])
            self.assertIsNone(task.data["android_boot_verified"])
            task = task_state.Task("install", directory=directory)
            task.observe("Android installed. Recovery SHA-256: example")
            self.assertTrue(task.data["install_verified"])
            self.assertIsNone(task.data["android_boot_verified"])
    def test_confirmation_is_bound_to_the_live_task(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            with patch.object(task_state, "STATE_DIRECTORY", directory):
                task = task_state.Task("install")
                (directory / "confirm").write_text("a-different-task")
                errors = []
                def wait():
                    try:
                        task_state.wait_confirmation(task)
                    except Exception as error:
                        errors.append(error)
                worker = threading.Thread(target=wait)
                worker.start()
                time.sleep(0.15)
                self.assertTrue(worker.is_alive())
                self.assertEqual(task.data["phase"], "AWAITING_CONFIRMATION")
                (directory / "confirm").write_text(task.data["task_id"])
                worker.join(timeout=2)
                self.assertFalse(worker.is_alive())
                self.assertFalse(errors)

    def test_cancellation_wins_over_a_confirmation(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            with patch.object(task_state, "STATE_DIRECTORY", directory):
                task = task_state.Task("install")
                for control in ("confirm", "cancel"):
                    (directory / control).write_text(task.data["task_id"])
                with self.assertRaisesRegex(ValueError, "Cancelled before writing"):
                    task_state.wait_confirmation(task)

    def test_confirmation_aborts_when_owner_identity_is_stale(self):
        with tempfile.TemporaryDirectory() as temporary:
            with patch.object(task_state, "STATE_DIRECTORY", Path(temporary)):
                task = task_state.Task("install")
                task.update(process_start="old-process")
                with self.assertRaisesRegex(ValueError, "owner is no longer active"):
                    task_state.wait_confirmation(task)

    def test_snapshot_is_nonexecutable_and_terminal_failure_retains_reason(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = task_state.Task("install", "package\nactive=False.zip", directory)
            task.observe("Writing system image")
            self.assertEqual(json.loads((directory / "current.json").read_text())["phase"], "WRITING")
            task.observe("Checking readback hash")
            self.assertEqual(task.data["phase"], "VERIFYING")
            task.finish(False, "readback mismatch")
            state = json.loads((directory / "current.json").read_text())
            self.assertFalse(state["active"])
            self.assertEqual(state["error"], "readback mismatch")
            projection = (directory / "current.env").read_text().splitlines()
            self.assertEqual([line for line in projection if line.startswith("active=")], ["active=False"])
            self.assertFalse(list(directory.glob("*.tmp")))

    def test_lock_excludes_process_and_releases_after_exit(self):
        with tempfile.TemporaryDirectory() as temporary:
            command = [sys.executable, "-c", (
                "import sys; from pathlib import Path; "
                "sys.path.insert(0, sys.argv[1]); "
                "from task_state import operation_lock; "
                "guard=operation_lock(Path(sys.argv[2])); guard.__enter__()"
            ), str(MODULES), temporary]
            with task_state.operation_lock(Path(temporary)):
                blocked = subprocess.run(command, capture_output=True, text=True)
                self.assertNotEqual(blocked.returncode, 0)
                self.assertIn("Another Recovery task", blocked.stderr)
            self.assertEqual(subprocess.run(command, capture_output=True).returncode, 0)

    def test_inherited_task_requires_live_owner_and_matching_identity(self):
        with tempfile.TemporaryDirectory() as temporary:
            with patch.object(task_state, "STATE_DIRECTORY", Path(temporary)):
                task = task_state.Task("sideload")
                with patch.dict(os.environ, {"SILEX_TASK_ID": task.data["task_id"]}):
                    self.assertTrue(task_state.inherited_task())
                    task.update(process_start="stale")
                    self.assertFalse(task_state.inherited_task())
                    task.update(process_start=task_state.process_start(os.getpid()))
                    task.finish(True)
                    self.assertFalse(task_state.inherited_task())


if __name__ == "__main__":
    unittest.main()
