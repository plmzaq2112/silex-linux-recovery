"""Round-trip the real Python producer into the C UI's strict reader."""
from pathlib import Path
import json
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "overlay/usr/local/lib/silex"))
from task_state import Task


@unittest.skipUnless(shutil.which("gcc"), "Needs host gcc")
class TaskProtocolTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.executable = Path(cls.temporary.name) / "protocol"
        subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests/test_task_protocol.c"),
                        "-o", str(cls.executable)], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def validate(self, directory, owner=False, audit=False):
        extra = ["owner"] if owner else [str(directory / "current.json")] if audit else []
        return subprocess.run([str(self.executable), str(directory / "current.env")] + extra, capture_output=True, text=True)

    def test_authoritative_json_identity_phase_and_flags_must_match(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = Task("install", "/tmp/ROM.zip", directory)
            task.update(log="/run/silex-task/current.log")
            self.assertEqual(self.validate(directory, audit=True).returncode, 0)
            original = dict(task.data)
            for change in ({"task_id": "f" * 32}, {"phase": "SUCCEEDED"}, {"active": "True"},
                           {"progress": True}, {"bytes_done": 1}, {"install_verified": True},
                           {"partition": "boot"}, {"partition": None}, {"partition": 33}):
                (directory / "current.json").write_text(json.dumps(dict(original, **change)))
                self.assertNotEqual(self.validate(directory, audit=True).returncode, 0, change)
            original["extension"] = {"unicode": "中文\\\"", "array": [None, True, 1.5, {"nested": 1e20}]}
            (directory / "current.json").write_text(json.dumps(original))
            self.assertEqual(self.validate(directory, audit=True).returncode, 0)
            valid = (directory / "current.json").read_text()
            for invalid in (valid[:-1], valid + "garbage", valid[:-1] + ', "task_id": "' + task.data["task_id"] + '"}',
                            valid.replace('"active": true', '"active": truefalse')):
                (directory / "current.json").write_text(invalid)
                self.assertNotEqual(self.validate(directory, audit=True).returncode, 0)

    def test_initial_active_and_terminal_projections_are_compatible(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            for operation in ("sha256", "check", "install", "sideload", "image-check", "image-write", "storage-fs-repair", "system-mount"):
                with self.subTest(operation=operation):
                    task = Task(operation, "/tmp/ROM.zip", directory)
                    task.update(log="/run/silex-task/current.log")
                    self.assertEqual(self.validate(directory, owner=True).returncode, 0)
                    task.update(phase="WRITING", bytes_done=10, bytes_total=20, progress_known=True, progress=50)
                    self.assertEqual(self.validate(directory).returncode, 0)
                    task.finish(True)
                    self.assertEqual(self.validate(directory).returncode, 0)

    def test_long_unicode_error_is_bounded_in_ui_and_preserved_in_json(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = Task("install", directory=directory)
            task.update(log="/run/silex-task/current.log")
            error = "错误信息" * 2000
            task.finish(False, error)
            projection = (directory / "current.env").read_text()
            value = next(line[6:] for line in projection.splitlines() if line.startswith("error="))
            self.assertLessEqual(len(value.encode()), 512)
            self.assertEqual(task.data["error"], error)
            self.assertEqual(self.validate(directory).returncode, 0)

    def test_failed_result_can_preserve_completed_write_verification(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = Task("install", directory=directory)
            task.update(log="/run/silex-task/current.log", phase="VERIFYING", install_verified=True)
            task.finish(False, "Result transport failed after readback")
            self.assertEqual(self.validate(directory).returncode, 0)

    def test_read_only_result_cannot_claim_write_verification(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            task = Task("check", directory=directory)
            task.update(log="/run/silex-task/current.log", install_verified=True)
            task.finish(True)
            for kind in ("preflight", "check"):
                task.update(result_kind=kind)
                self.assertNotEqual(self.validate(directory).returncode, 0)
