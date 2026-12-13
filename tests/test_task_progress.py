import io
import json
from contextlib import redirect_stdout
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

import brotli
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from android_ota import copy_blocks, digest_ranges, stream_image
from task_progress import Progress, PREFIX
from task_state import Task


class ProgressTests(unittest.TestCase):
    def test_image_readback_success_does_not_claim_android_boot(self):
        with tempfile.TemporaryDirectory() as temporary:
            task = Task("image-write", directory=Path(temporary))
            task.update(backend="image")
            task.observe(PREFIX + json.dumps(dict(partition="boot", phase="VERIFYING", bytes_done=64, bytes_total=64)))
            self.assertEqual(task.data["phase"], "VERIFYING")
            task.observe("IMG write and readback verified; Android startup remains unverified")
            task.finish(True)
            self.assertTrue(task.data["install_verified"])
            self.assertIsNone(task.data["android_boot_verified"])

    def test_actual_decoded_written_and_readback_counts(self):
        payload = bytes(range(256)) * 8192
        buffer = io.BytesIO()
        with zipfile.ZipFile(buffer, "w") as archive:
            archive.writestr("system.new.dat.br", brotli.compress(payload))
        output, log = io.BytesIO(), io.StringIO()
        with redirect_stdout(log), zipfile.ZipFile(buffer) as archive:
            counter = Progress("system", "PREFLIGHT", len(payload))
            digest = copy_blocks(archive, "system.new.dat.br", [(0, len(payload))], output, progress=counter)
            self.assertEqual(counter.done, len(payload))
            readback = Progress("system", "VERIFYING", len(payload))
            self.assertEqual(digest_ranges(output, 0, [(0, len(payload))], readback), digest)
            output.seek(0)
            target = io.BytesIO()
            writer = Progress("boot", "WRITING", len(payload))
            stream_image(output, target, writer)
            self.assertEqual(target.getvalue(), payload)
        events = [json.loads(line[len(PREFIX):]) for line in log.getvalue().splitlines()]
        for phase in ("PREFLIGHT", "WRITING", "VERIFYING"):
            matching = [event for event in events if event["phase"] == phase]
            self.assertEqual(matching[0]["bytes_done"], 0)
            self.assertEqual(matching[-1]["bytes_done"], len(payload))

    def test_invalid_events_cannot_overwrite_current_state(self):
        with tempfile.TemporaryDirectory() as temporary:
            task = Task("install", directory=Path(temporary))
            valid = dict(partition="system", phase="WRITING", bytes_done=50, bytes_total=100)
            task.observe(PREFIX + json.dumps(valid))
            self.assertEqual(task.data["progress"], 50)
            for event in (dict(valid, bytes_done=True), dict(valid, bytes_done=101),
                          dict(valid, bytes_total=1 << 50), dict(valid, phase="SUCCEEDED"),
                          dict(valid, partition="../../recovery"), []):
                task.observe(PREFIX + json.dumps(event))
                self.assertEqual(task.data["progress"], 50)
            task.finish(False, "write interrupted")
            self.assertEqual(task.data["progress"], 50)
            self.assertFalse(task.data["active"])


if __name__ == "__main__":
    unittest.main()
