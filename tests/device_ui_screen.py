"""Check GPIO-only screen sleep while ADB and the UI process remain alive."""
import argparse
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=20).stdout


def lit():
    frame = subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], capture_output=True, check=True, timeout=20).stdout
    assert len(frame) >= 2944 * 1600
    return any(any(frame[y * 2944 + x * 4:y * 2944 + x * 4 + 3])
               for y in range(0, 1600, 40) for x in range(0, 720, 40))


if not lit():
    shell("python3 /tmp/device_ui_input.py power")
    time.sleep(0.5)
shell("python3 /tmp/device_ui_input.py home")
assert lit()
owner = shell("pidof silex-ui").strip()
shell("python3 /tmp/device_ui_input.py tap 620 130")
assert not lit()
assert shell("sha256sum /etc/hostname").strip()
assert shell("pidof silex-ui").strip() == owner
print("PASS: manual screen off keeps UI and ADB alive", flush=True)

shell("python3 /tmp/device_ui_input.py power")
assert lit()
print("PASS: Power wakes the screen", flush=True)
time.sleep(0.5)
shell("python3 /tmp/device_ui_input.py tap 620 130; python3 /tmp/device_ui_input.py tap 300 500")
assert not lit()
shell("python3 /tmp/device_ui_input.py doubletap 300 500")
assert lit()
assert shell("pidof silex-ui").strip() == owner
print("PASS: single tap stays asleep; double tap wakes without restarting UI", flush=True)
