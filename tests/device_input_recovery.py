"""Unbind/rebind the real touch driver and exercise key-only UI navigation."""
import argparse
import hashlib
from collections import Counter
import json
from pathlib import Path
import subprocess
import time
import re

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--ui-binary", type=Path, default=Path("dist/ui-development/silex-ui"))
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
DRIVER = "/sys/bus/spi/drivers/fts_ts"
def adb(*arguments, timeout=30):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=timeout).stdout
def shell(text, timeout=30):
    return adb("shell", text, timeout=timeout)
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
def wait(predicate, timeout=15):
    until = time.monotonic() + timeout
    while time.monotonic() < until:
        value = stats()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError(value)
def key(action):
    previous = int(stats()["frames"])
    shell(f"python3 /tmp/device_ui_input.py {action}")
    return wait(lambda value: int(value["frames"]) > previous)
def home_select(target):
    key("home")
    current = wait(lambda value: value["view"] == "home")
    for _ in range((target - int(current["home_focus"])) % int(current.get("home_items", "6"))):
        key("volume-down")
    current = stats()
    assert int(current["home_focus"]) == target, current
    key("power")
def capture(name):
    with Path("dist/ui-development", name + ".raw").open("wb") as raw:
        subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], stdout=raw, check=True, timeout=20)

active = shell("cat /run/silex-task/current.env 2>/dev/null || true")
assert "active=True" not in active, "Do not interrupt an active task"
assert "spi3.0" in shell(f"ls {DRIVER}")
adb("push", "tests/device_ui_input.py", "/tmp/device_ui_input.py")
# Use atomic replacement; rcS alone supervises the UI.
adb("push", str(args.ui_binary), "/tmp/silex-ui-input-test")
shell("chmod 755 /tmp/silex-ui-input-test; mv /tmp/silex-ui-input-test /sbin/silex-ui; killall silex-ui")
binary_digest = hashlib.sha256(args.ui_binary.read_bytes()).hexdigest()
assert shell("sha256sum /sbin/silex-ui").split()[0] == binary_digest
time.sleep(2)
initial = wait(lambda value: value.get("touch_devices") == "1" and value["view"] == "home")
fault_command = "dmesg | grep -E 'invalid GPIO|BUG:|WARNING:|swiotlb buffer is full' || true"
baseline_logs = shell(fault_command)
def faults(text):
    return Counter(re.findall(r"^.*(?:invalid GPIO|BUG:|WARNING:|swiotlb buffer is full).*$", text, re.MULTILINE))
baseline_faults = faults(baseline_logs)
owner = initial["pid"]
shell(f"nohup sh -c 'sleep 120; test -e {DRIVER}/spi3.0 || echo spi3.0 > {DRIVER}/bind' >/tmp/touch-rebind-watchdog.log 2>&1 </dev/null &")
records = dict(initial=initial)
try:
    shell(f"echo spi3.0 > {DRIVER}/unbind", timeout=20)
    lost = wait(lambda value: value["touch_devices"] == "0")
    assert lost["pid"] == owner and lost["input_devices"] == "2", lost
    records["without_touch"] = lost
    capture("device-key-only-home")
    home_select(0)
    records["files"] = wait(lambda value: value["view"] == "files")
    home_select(1)
    terminal = wait(lambda value: value["view"] == "terminal")
    # Move from toolbar Back (0) to Q (14), then enter it using Power.
    for _ in range(14):
        key("volume-down")
    assert stats()["terminal_key_focus"] == "14"
    key("power")
    capture("device-key-only-terminal")
    records["terminal"] = stats()
    home_select(5)
    records["storage"] = wait(lambda value: value["view"] == "storage")
    if int(stats().get("home_items", "6")) > 6:
        home_select(6)
        records["saved_logs"] = wait(lambda value: value["view"] == "files")
    home_select(2)
    records["reboot"] = wait(lambda value: value["view"] == "reboot")
    # Return with the volume chord; never activate a power operation.
    home_select(3)
    assert stats()["view"] == "home"  # Sideload options are a Home overlay.
    key("home")  # Close the overlay without starting sideload.
    print("PASS: real touch loss keeps the same UI process; Files, Terminal, Storage, Reboot and sideload options are key-accessible", flush=True)
finally:
    if "spi3.0" not in shell(f"ls {DRIVER}"):
        shell(f"echo spi3.0 > {DRIVER}/bind", timeout=25)
restored = wait(lambda value: value["touch_devices"] == "1", timeout=25)
assert restored["pid"] == owner
records["restored"] = restored
assert "spi3.0" in shell(f"ls {DRIVER}")
# Also exercise rapid removal before the five-second firmware work runs.
records["rapid_cycles"] = []
for cycle in range(3):
    shell(f"echo spi3.0 > {DRIVER}/unbind", timeout=20)
    wait(lambda value: value["touch_devices"] == "0")
    shell(f"echo spi3.0 > {DRIVER}/bind", timeout=25)
    value = wait(lambda value: value["touch_devices"] == "1", timeout=25)
    assert value["pid"] == owner and "spi3.0" in shell(f"ls {DRIVER}")
    records["rapid_cycles"].append(value)
time.sleep(6)  # Final firmware work must also finish without using freed state.
key("home")
shell("python3 /tmp/device_ui_input.py tap 110 1500")
records["touch_files"] = wait(lambda value: value["view"] == "files")
assert records["touch_files"]["pid"] == owner
logs = shell(fault_command)
Path("dist/ui-development/input-recovery-faults.log").write_text(logs)
new_faults = faults(logs) - baseline_faults
assert not new_faults, new_faults
Path("dist/ui-development/input-recovery-result.json").write_text(json.dumps(dict(records=records,
    preexisting_faults=list(baseline_faults), ui_binary_sha256=binary_digest, passed=True), indent=2))
print("PASS: real touch driver rebound; the existing UI reopened touch input and handled a Files tap", flush=True)
