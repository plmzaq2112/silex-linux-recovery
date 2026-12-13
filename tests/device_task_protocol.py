"""Exercise the strict native reader with RAM-only state projection faults."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--ui-binary", default="dist/ui-protocol-development/silex-ui")
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
def adb(*arguments, timeout=25):
    return subprocess.run(command + list(arguments), capture_output=True, text=True, check=True, timeout=timeout).stdout
def shell(text):
    return adb("shell", text)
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
def change(text, **values):
    fields = dict(line.split("=", 1) for line in text.splitlines())
    fields.update({key: str(value) for key, value in values.items()})
    return "".join(f"{key}={value}\n" for key, value in fields.items())

assert not task()["active"]
adb("push", "tests/device_ui_input.py", "/tmp/device_ui_input.py")
adb("push", args.ui_binary, "/tmp/silex-ui-protocol-test")
shell("chmod 755 /tmp/silex-ui-protocol-test; mv /tmp/silex-ui-protocol-test /sbin/silex-ui; killall silex-ui")
time.sleep(2)
shell("silex-task sha256 /etc/hostname")
finished = task()
original = shell("cat /run/silex-task/current.env")
wait(stats, lambda value: value.get("task_id") == finished["task_id"] and value.get("task_phase") == "SUCCEEDED")
records = []
with tempfile.TemporaryDirectory() as temporary:
    local = Path(temporary) / "projection.env"
    def publish(text):
        local.write_text(text, encoding="utf-8", newline="\n")
        adb("push", str(local), "/tmp/silex-projection-test.env")
        shell("mv /tmp/silex-projection-test.env /run/silex-task/current.env")
        shell("python3 /tmp/device_ui_input.py volume-up")  # Keep the display event loop awake; never activate a button.
    variants = {
        "bad boolean": change(original, active="maybe"),
        "duplicate phase": original + "phase=SUCCEEDED\n",
        "bad PID": change(original, pid="0"),
        "invalid byte range": change(original, bytes_done="1", bytes_total="0"),
        "bad owner identity": change(original, process_start="stale"),
        "unknown version": change(original, schema_version="99"),
        "truncation": original[:100],
        "resurrected terminal": change(original, phase="PREFLIGHT", active="True"),
        "wrong partition": change(original, partition="boot"),
    }
    try:
        for name, projection in variants.items():
            publish(projection)
            value = wait(stats, lambda value: value.get("task_phase") == "PROTOCOL_ERROR" and value.get("task_active") == "1")
            time.sleep(1.2)
            assert stats()["task_phase"] == "PROTOCOL_ERROR", name
            records.append(dict(case=name, displayed=value))
            publish(original)
            wait(stats, lambda value: value.get("task_phase") == "SUCCEEDED")
        print(f"PASS: native UI rejects {len(variants)} malformed/stale projections repeatedly and recovers valid state", flush=True)
    finally:
        publish(original)

    worker = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    waiting = wait(task, lambda value: value["active"] and value["phase"] == "WAITING_SOURCE")
    wait(stats, lambda value: value.get("task_id") == waiting["task_id"] and value.get("task_phase") == "WAITING_SOURCE")
    waiting_projection = shell("cat /run/silex-task/current.env")
    try:
        fake = change(waiting_projection, task_id="e" * 32, phase="SUCCEEDED", active="False", progress_known="True", progress="100")
        publish(fake)
        value = wait(stats, lambda value: value.get("task_phase") == "PROTOCOL_ERROR")
        assert value["task_active"] == "1" and value["task_id"] == waiting["task_id"]
        assert task()["task_id"] == waiting["task_id"] and task()["active"]
        records.append(dict(case="old success cannot replace live task", displayed=value))
        publish(waiting_projection)
        wait(stats, lambda value: value.get("task_phase") == "WAITING_SOURCE")
    finally:
        publish(waiting_projection)
        shell("printf '%s\\n' " + waiting["task_id"] + " > /run/silex-task/cancel")
        text, _ = worker.communicate(timeout=20)
    assert worker.returncode != 0 and "Cancelled" in text
    final = wait(task, lambda value: not value["active"])
    displayed = wait(stats, lambda value: value.get("task_phase") == final["phase"] and value.get("task_active") == "0")
    assert displayed["task_id"] == final["task_id"] == waiting["task_id"]
    print("PASS: a valid-looking old result cannot replace a live task; native UI agrees with final CLI/ADB result", flush=True)
Path("dist/ui-protocol-development/device-protocol-result.json").write_text(json.dumps(dict(records=records, final=final, displayed=displayed, passed=True), indent=2))
