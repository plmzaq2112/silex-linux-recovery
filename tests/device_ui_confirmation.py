"""Exercise UI review and final confirmation with a tmpfs-only Silex test ZIP."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile
import time
import zipfile
from device_ui_navigation import select_entry

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def adb(*arguments):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=30).stdout


def shell(text):
    return adb("shell", text)


def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")


def wait_for(phase, operation):
    until = time.monotonic() + 20
    while time.monotonic() < until:
        state = json.loads(shell("cat /run/silex-task/current.json"))
        if state["phase"] == phase and state["operation"] == operation:
            assert state["source"] == "/tmp/000-ui-files/confirmation.zip", state
            return state
        time.sleep(0.2)
    raise AssertionError(state)


def marker_absent():
    return shell("test ! -e /tmp/ui-confirm-executed && echo absent").strip() == "absent"


def capture(name):
    with Path("dist/ui-development", name).open("wb") as output:
        subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], stdout=output, check=True, timeout=20)


shell("silex-task system-unmount")
with tempfile.TemporaryDirectory() as temporary:
    archive = Path(temporary, "confirmation.zip")
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_STORED) as package:
        package.writestr("manifest.env", 'DEVICE="dandelion"\nPACK_TYPE="wipe"\nVERSION="ui-tmpfs-test"\n')
        package.writestr("META-INF/com/google/android/update-binary", "#!/bin/sh\necho UI_CONFIRM_OK > /tmp/ui-confirm-executed\n")
    shell("mkdir -p /tmp/000-ui-files; rm -f /tmp/ui-confirm-executed")
    adb("push", str(archive), "/tmp/000-ui-files/confirmation.zip")
    assert shell("sha256sum /tmp/000-ui-files/confirmation.zip").split()[0] == hashlib.sha256(archive.read_bytes()).hexdigest()
    shell("killall silex-ui")
    time.sleep(2)
    shell("python3 /tmp/device_ui_input.py home")
    tap(110, 1500)  # Files, initial path /tmp after restarting the UI.
    select_entry(shell, tap, "/tmp", "000-ui-files")
    select_entry(shell, tap, "/tmp/000-ui-files", "confirmation.zip")
    tap(300, 890)   # Review installation.
    wait_for("SUCCEEDED", "inspect")
    tap(100, 60)    # Review ZIP.
    capture("device-package-review.raw")
    tap(300, 1220)  # Preflight then ask to write.
    wait_for("AWAITING_CONFIRMATION", "install")
    assert marker_absent()
    time.sleep(1.2)  # Let the timer present a complete frame before reading fb0.
    capture("device-await-confirmation.raw")
    tap(620, 60)    # Cancel safely.
    wait_for("FAILED", "install")
    assert marker_absent()
    print("PASS: UI package review enters preflight and cancellation prevents script execution", flush=True)

    shell("silex-task inspect /tmp/000-ui-files/confirmation.zip")
    tap(100, 60)
    tap(300, 1220)
    wait_for("AWAITING_CONFIRMATION", "install")
    assert marker_absent()
    tap(300, 620)   # The sole final write-confirmation button.
    wait_for("SUCCEEDED", "install")
    assert shell("cat /tmp/ui-confirm-executed").strip() == "UI_CONFIRM_OK"
    print("PASS: matching final UI confirmation allows only the tmpfs test script to run", flush=True)
