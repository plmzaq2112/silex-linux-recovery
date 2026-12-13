"""Phone-only test: run format preparation, never mkfs, then restore mount mode."""
from contextlib import ExitStack
import os
import subprocess
import sys
from types import SimpleNamespace

sys.path.insert(0, "/usr/local/lib/silex")
from android_ota import installation_lock, open_device, prepare_userdata_format
from mount_state import mounts
from storage_tools import operate
from task_state import task_session

with installation_lock(), task_session("storage-test", "userdata"):
    with ExitStack() as stack:
        device = open_device(stack, "userdata", 41, None)
        value = os.fstat(device.fileno()).st_rdev
        number = f"{os.major(value)}:{os.minor(value)}"
    original = mounts(number)
    assert len(original) == 1 and original[0][0] == "/mnt/data", original
    mode = "rw" if "rw" in original[0][1] else "ro"
    uuid_before = subprocess.check_output(["blkid", "-s", "UUID", "-o", "value", "/dev/mmcblk0p41"])
    try:
        prepare_userdata_format(SimpleNamespace(fp=SimpleNamespace(sideload_source=True)))
        assert not mounts(number)
    finally:
        if not mounts(number):
            operate("mount-" + mode, "userdata")
    assert mounts(number)[0][1][0] == mode
    assert subprocess.check_output(["blkid", "-s", "UUID", "-o", "value", "/dev/mmcblk0p41"]) == uuid_before
    print("PASS: format preparation unmounts existing userdata; mode and UUID restored without formatting", flush=True)
