"""Repeated coordinates must work even when a new UI receives no axis changes."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=20).stdout
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
def wait(predicate):
    until = time.monotonic() + 15
    while time.monotonic() < until:
        value = stats()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError(value)
assert not json.loads(shell("cat /run/silex-task/current.json"))["active"]
records = []
for cycle in range(3):
    previous = stats()["pid"]
    shell("killall silex-ui")
    wait(lambda value: value["pid"] != previous and value["view"] == "home")
    shell("python3 /tmp/device_ui_input.py tap 110 1500")
    first = wait(lambda value: value["view"] == "files")
    previous = first["pid"]
    shell("killall silex-ui")
    wait(lambda value: value["pid"] != previous and value["view"] == "home")
    # Kernel slot coordinates are still exactly (110,1500), so only tracking changes.
    shell("python3 /tmp/device_ui_input.py tap 110 1500")
    second = wait(lambda value: value["view"] == "files")
    records.append(dict(cycle=cycle, first=first, repeated=second))
Path("dist/ui-protocol-development/device-initial-input-result.json").write_text(json.dumps(dict(records=records, passed=True), indent=2))
print("PASS: repeated first taps at unchanged kernel coordinates work after three UI restart cycles", flush=True)
