"""A raw-partition notice must not leak into a later task's Busy page."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
root = Path("dist/ui-protocol-development")
def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=20).stdout
def task():
    return json.loads(shell("cat /run/silex-task/current.json"))
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
def wait(read, predicate):
    until = time.monotonic() + 15
    while time.monotonic() < until:
        value = read()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError(value)
def tap(x, y):
    shell(f"python3 /tmp/device_ui_input.py tap {x} {y}")
def frame(name):
    time.sleep(1)
    result = subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], capture_output=True, check=True, timeout=20).stdout
    from PIL import Image
    Image.frombytes("RGB", (720, 1600), result, "raw", "BGRX", 2944).save(root / (name + ".png"))
    return result

assert not task()["active"]
shell("killall silex-ui || true")
time.sleep(2)
tap(300, 805)  # Raw boot partition information.
wait(stats, lambda value: value["view"] == "storage")
tap(300, 770)  # Unsupported RO mount: notice only, no operation.
before = frame("device-notice-storage")
assert any(before[y * 2944 + x * 4 + 2] > 150 and before[y * 2944 + x * 4 + 1] > 100 and before[y * 2944 + x * 4] < 100
           for y in range(574, 604) for x in range(44, 676))
tap(300, 1235)  # Close drawer via touch, leaving the page-specific notice behind.
wait(stats, lambda value: value["view"] == "home")
worker = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
waiting = wait(task, lambda value: value["active"] and value["phase"] == "WAITING_SOURCE")
try:
    wait(stats, lambda value: value.get("task_id") == waiting["task_id"] and value.get("task_active") == "1")
    tap(300, 1200)
    wait(stats, lambda value: value["view"] == "busy")
    after = frame("device-notice-busy")
    background = after[548 * 2944:548 * 2944 + 3]
    assert all(after[y * 2944 + x * 4:y * 2944 + x * 4 + 3] == background for y in range(548, 576) for x in range(32, 688)), "Old notice remained in Busy"
finally:
    shell("printf '%s\\n' " + waiting["task_id"] + " > /run/silex-task/cancel")
    worker.communicate(timeout=20)
(root / "device-busy-notice-result.json").write_text(json.dumps(dict(task_id=waiting["task_id"], passed=True), indent=2))
print("PASS: raw-partition warning stays on its page; new Busy notice area is clear", flush=True)
