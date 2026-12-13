"""A waiting sideload survives touch loss and can be cancelled using keys."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
DRIVER = "/sys/bus/spi/drivers/fts_ts"
def shell(text, timeout=20):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=timeout).stdout
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
def task():
    text = shell("if [ -e /run/silex-task/current.json ]; then cat /run/silex-task/current.json; fi")
    return json.loads(text) if text.strip() else {}
def wait(read, predicate):
    until = time.monotonic() + 15
    while time.monotonic() < until:
        value = read()
        if predicate(value):
            return value
        time.sleep(0.2)
    raise AssertionError(value)
def key(action):
    previous = int(stats()["frames"])
    shell(f"python3 /tmp/device_ui_input.py {action}")
    return wait(stats, lambda value: int(value["frames"]) > previous)

existing = shell("if [ -e /run/silex-task/current.json ]; then cat /run/silex-task/current.json; fi")
assert not existing.strip() or not json.loads(existing)["active"]
shell("killall silex-ui")
time.sleep(2)
before = stats()
assert before["touch_devices"] == "1"
worker = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
waiting = wait(task, lambda value: value.get("active") and value.get("phase") == "WAITING_SOURCE")
shell(f"nohup sh -c 'sleep 45; test -e {DRIVER}/spi3.0 || echo spi3.0 > {DRIVER}/bind' >/tmp/touch-task-watchdog.log 2>&1 </dev/null &")
try:
    shell(f"echo spi3.0 > {DRIVER}/unbind")
    lost = wait(stats, lambda value: value["touch_devices"] == "0")
    assert lost["pid"] == before["pid"] and task()["task_id"] == waiting["task_id"] and task()["active"]
    current = key("home")
    for _ in range((3 - int(current["home_focus"])) % int(current.get("home_items", "6"))):
        key("volume-down")
    key("power")
    wait(stats, lambda value: value["view"] == "busy")
    key("volume-down")  # Busy starts at Back (0); Cancel is position 1.
    key("power")
    result = wait(task, lambda value: value["task_id"] == waiting["task_id"] and not value["active"])
    text, _ = worker.communicate(timeout=15)
    assert result["phase"] == "FAILED" and worker.returncode != 0 and "Cancelled" in text
finally:
    if "spi3.0" not in shell(f"ls {DRIVER}"):
        shell(f"echo spi3.0 > {DRIVER}/bind")
    if worker.poll() is None:
        # Stop only this known waiting task, never an unrelated operation.
        if task()["task_id"] == waiting["task_id"] and task()["phase"] == "WAITING_SOURCE":
            shell("printf '%s\\n' " + waiting["task_id"] + " > /run/silex-task/cancel")
            worker.communicate(timeout=15)
restored = wait(stats, lambda value: value["touch_devices"] == "1")
assert restored["pid"] == before["pid"]
Path("dist/ui-development/input-task-result.json").write_text(json.dumps(dict(waiting=waiting,
    without_touch=lost, cancelled=result, restored=restored, passed=True), indent=2))
print("PASS: sideload survived touch loss, Busy was key-accessible, key cancellation released the task, and touch recovered", flush=True)
