"""Validate the existing boot copy through Files; cancel before any write."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
def adb(*arguments, timeout=30):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=timeout).stdout
def shell(text, timeout=30):
    return adb("shell", text, timeout=timeout)
def state():
    return json.loads(shell("cat /run/silex-task/current.json"))
def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")
def wait(phase, operation, timeout=30):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = state()
        if value["phase"] == phase and value["operation"] == operation:
            return value
        if value["operation"] == operation and value["phase"] == "FAILED" and phase != "FAILED":
            raise AssertionError(value)
        time.sleep(0.2)
    raise AssertionError(value)
def open_image():
    shell("killall silex-ui")
    time.sleep(2)
    shell("python3 /tmp/device_ui_input.py home")
    tap(110, 1500)  # Files starts at /tmp.
    tap(280, 280)   # 000-image-files (isolated test directory).
    tap(280, 280)   # Current boot copy, sole file.
    tap(300, 980)   # Properties.
    tap(300, 1220)  # Raw boot IMG.

adb("push", "tests/device_ui_input.py", "/tmp/device_ui_input.py")
before = shell("sha256sum /dev/mmcblk0p33 /dev/mmcblk0p2", timeout=40)
shell("mkdir -p /tmp/000-image-files; dd if=/dev/mmcblk0p33 of=/tmp/000-image-files/boot.img bs=1048576 count=64", timeout=30)
shell("silex-task sha256 /tmp/000-image-files/boot.img")
old = state()["task_id"]
open_image()
tap(300, 850)  # Validate without choosing target.
assert state()["task_id"] == old, "No target must not launch a task"
tap(300, 750)  # Explicitly choose boot.
tap(300, 850)  # Validate only.
checked = wait("SUCCEEDED", "image-check")
assert checked["check_only"] and not checked["install_verified"]
print("PASS: no target is the default; explicit boot validation passes without installing", flush=True)
open_image()
tap(300, 750)
tap(300, 950)  # Validate, then require confirmation.
waiting = wait("AWAITING_CONFIRMATION", "image-write")
tap(620, 60)   # Cancel at the sole pre-write boundary.
cancelled = wait("FAILED", "image-write")
assert "Cancelled before writing" in cancelled["error"], cancelled
after = shell("sha256sum /dev/mmcblk0p33 /dev/mmcblk0p2", timeout=40)
assert before == after, "Boot or Recovery changed during a read-only/cancel test"
Path("dist/ui-development/image-review-result.json").write_text(json.dumps(dict(
    checked=checked, waiting=waiting, cancelled=cancelled, hashes=after, passed=True), indent=2))
print("PASS: final confirmation was required; cancellation preserved boot and Recovery hashes", flush=True)
open_image()
time.sleep(1)
with Path("dist/ui-development/device-image-review.raw").open("wb") as raw:
    subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], stdout=raw, check=True, timeout=20)
from PIL import Image
Image.frombytes("RGB", (720, 1600), Path("dist/ui-development/device-image-review.raw").read_bytes(),
                "raw", "BGRX", 2944).save("dist/ui-development/device-image-review.png")
