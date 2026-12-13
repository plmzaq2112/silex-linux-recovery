"""Verify ZIP random access through the standard sideload block protocol."""
import io
import os
from pathlib import Path
import sys
import json
import subprocess
import signal
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex"))
from adb_sideload import SideloadFile


class Host(io.BytesIO):
    def __init__(self, data, block_size):
        super().__init__()
        self.data = data
        self.block_size = block_size
        self.reply = io.BytesIO()
        self.requests = []

    def write(self, request):
        block = int(request)
        self.requests.append(block)
        offset = block * self.block_size
        self.reply = io.BytesIO(self.data[offset:offset + self.block_size])
        return len(request)

    def read(self, size=-1):
        return self.reply.read(size)


class SideloadTests(unittest.TestCase):
    def test_subprocess_output_cannot_enter_sideload_protocol(self):
        package = io.BytesIO()
        payload = b"x" * 70000
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("boot.img", payload)
            archive.writestr("META-INF/com/android/metadata", "ota-type=BLOCK\npre-device=dandelion\n")
        data = package.getvalue()
        script = """
import pathlib, subprocess, sys, time
import adb_sideload as sideload
sideload.STATE = pathlib.Path(sys.argv.pop(1))
def install(archive, *args):
    subprocess.run([sys.executable, '-c',
        "import os; os.write(1, b'FORMATTER_OUTPUT'); assert os.read(0, 1) == b''"],
        check=True)
    assert archive.read('boot.img') == b'x' * 70000
sideload.run_archive = install
result = sideload.main()
time.sleep(0.2)
sys.exit(result)
"""
        with tempfile.TemporaryDirectory() as directory:
            state = Path(directory)
            (state / "request.json").write_text(json.dumps({
                "check": False, "replace_super": False, "format_data": True
            }))
            environment = dict(os.environ)
            environment["PYTHONPATH"] = str(Path(__file__).resolve().parents[1] / "overlay/usr/local/lib/silex")
            process = subprocess.Popen(
                [sys.executable, "-c", script, directory, str(len(data)), "65536"],
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                env=environment,
            )
            try:
                while True:
                    request = process.stdout.read(8)
                    if request == b"DONEDONE":
                        break
                    self.assertEqual(len(request), 8)
                    self.assertTrue(request.isdigit(), request)
                    offset = int(request) * 65536
                    process.stdin.write(data[offset:offset + 65536])
                    process.stdin.flush()
                process.send_signal(signal.SIGTERM)
                self.assertEqual(process.wait(timeout=5), 0)
                self.assertTrue(json.loads((state / "result.json").read_text())["success"])
                self.assertIn("FORMATTER_OUTPUT", (state / "install.log").read_text())
                self.assertIn("Device: dandelion", (state / "install.log").read_text())
            finally:
                if process.poll() is None:
                    process.kill()
                    process.wait()
                process.stdin.close()
                process.stdout.close()
                process.stderr.close()

    def test_zip_random_access_and_last_block(self):
        package = io.BytesIO()
        payload = bytes(range(256)) * 40000
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("system.new.dat.br", payload)
            archive.writestr("META-INF/com/android/metadata", "ota-type=BLOCK\n")
        data = package.getvalue()
        host = Host(data, 65536)
        with SideloadFile(host, host, len(data), 65536) as source:
            with zipfile.ZipFile(source) as archive:
                self.assertEqual(archive.read("system.new.dat.br"), payload)
                self.assertEqual(archive.read("META-INF/com/android/metadata"), b"ota-type=BLOCK\n")
            self.assertLessEqual(len(source.cache) * 65536, 4 << 20)
            source.seek(-7, io.SEEK_END)
            self.assertEqual(source.read(), data[-7:])
        self.assertGreater(host.requests[0], 0)

    def test_disconnect_is_an_error(self):
        host = Host(b"short", 65536)
        source = SideloadFile(host, host, 65536, 65536)
        with self.assertRaisesRegex(OSError, "disconnected"):
            source.read()


if __name__ == "__main__":
    unittest.main()
