"""Verify real idle timing while waiting for sideload, without sending a ROM."""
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

def task():
    return json.loads(shell("cat /run/silex-task/current.json"))

def wait(read, predicate):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        value = read()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError(value)

def lit():
    data = subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], capture_output=True, check=True, timeout=20).stdout
    assert len(data) >= 2944 * 1600
    return any(any(data[y * 2944 + x * 4:y * 2944 + x * 4 + 3])
               for y in range(0, 1600, 40) for x in range(0, 720, 40))

assert not task()["active"]
shell("killall silex-ui")
time.sleep(2)
worker = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
waiting = wait(task, lambda value: value["active"] and value["phase"] == "WAITING_SOURCE")
try:
    shell("python3 /tmp/device_ui_input.py home")
    current = stats()
    for _ in range((3 - int(current["home_focus"])) % int(current["home_items"])):
        shell("python3 /tmp/device_ui_input.py volume-down")
    shell("python3 /tmp/device_ui_input.py power")
    initial = wait(stats, lambda value: value["view"] == "busy")
    started = time.monotonic()
    samples = []
    while time.monotonic() - started < 70:
        time.sleep(10)
        value = stats()
        assert value["pid"] == initial["pid"] and value["task_id"] == waiting["task_id"]
        assert value["task_phase"] == "WAITING_SOURCE" and value["task_active"] == "1"
        assert int(value["frames"]) > int(samples[-1]["frames"] if samples else initial["frames"])
        samples.append(value)
    assert lit()
    print("PASS: active Busy keeps rendering and remains non-black beyond 70s idle", flush=True)
finally:
    if worker.poll() is None:
        current = task()
        assert current["task_id"] == waiting["task_id"] and current["phase"] == "WAITING_SOURCE"
        shell("printf '%s\\n' " + waiting["task_id"] + " > /run/silex-task/cancel")
        output, _ = worker.communicate(timeout=20)
        assert worker.returncode != 0 and "Cancelled" in output
final = wait(task, lambda value: not value["active"])
wait(stats, lambda value: value["task_active"] == "0")
assert lit()
started = time.monotonic()
while time.monotonic() - started < 65:
    time.sleep(10)
assert not lit()
assert shell("pidof silex-ui").strip() == initial["pid"]
shell("python3 /tmp/device_ui_input.py power")
assert lit()
Path("dist/ui-protocol-development/device-busy-idle-result.json").write_text(json.dumps(dict(
    initial=initial, samples=samples, final=final, passed=True), indent=2))
print("PASS: completed Busy resumes auto-sleep; Power wakes same UI process", flush=True)
