"""Inject blockdev failure into the actual init function without using devices."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

@unittest.skipUnless(shutil.which("bash"), "Requires bash for the isolated command stubs")
class PartitionProtectionTests(unittest.TestCase):
    def test_failed_ro_request_is_not_counted_as_protected(self):
        source = (ROOT / "overlay/etc/init.d/rcS").read_text()
        function = re.search(r"(?ms)^protect_critical_partitions\(\) \{\n.*?^\}", source).group()
        # Override both the block-device predicate and blockdev. No actual /dev
        # path is examined or opened. The production loop remains unchanged.
        stubs = '''function [ {
 if [[ "$1" == -b ]]; then
  [[ "$2" == /dev/disk/by-partlabel/* ]]
 else builtin [ "$@"; fi
}
blockdev() {
 printf '%s\\n' "$2" >> "$AUDIT_TRACE"
 [[ "$2" != "$FAIL_TARGET" ]]
}
log() { printf '%s\\n' "$*"; }
'''
        with tempfile.TemporaryDirectory() as temporary:
            script = Path(temporary) / "fixture.sh"
            script.write_text(stubs + function + "\nprotect_critical_partitions\n")
            for failed, expected in (("", 17), ("/dev/disk/by-partlabel/nvram", 16)):
                trace = Path(temporary) / ("failed" if failed else "success")
                import os
                environment = dict(os.environ, AUDIT_TRACE=str(trace), FAIL_TARGET=failed)
                result = subprocess.run(["bash", str(script)], env=environment, capture_output=True, text=True, check=True)
                self.assertEqual(len(trace.read_text().splitlines()), 17)
                self.assertIn(f"critical partitions set read-only: {expected}", result.stdout)
