"""While Android Files mappings exist, the installer must reject exclusive access."""
from contextlib import ExitStack
import errno
from pathlib import Path
import sys

sys.path.insert(0, "/usr/local/lib/silex")
from android_lp import SUPER_SIZE
from android_ota import open_device

assert Path("/dev/mapper/silex-files-system").exists(), "Mount Android Files first"
try:
    with ExitStack() as stack:
        open_device(stack, "super", 38, SUPER_SIZE, write=True)
except OSError as error:
    assert error.errno == errno.EBUSY, error
    print("PASS: Android Files mappings block installer exclusive super access")
else:
    raise AssertionError("Installer could reserve mapped super; explicit holder checks are needed")
