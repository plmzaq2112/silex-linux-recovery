"""A cold UI must reject an old projection while authoritative JSON has a live job."""
import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=25).stdout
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

assert not task()["active"]
shell("silex-task sha256 /etc/hostname")
old = task()
old_projection = shell("cat /run/silex-task/current.env")
worker = subprocess.Popen(command + ["shell", "silex-sideload --check"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
waiting = wait(task, lambda value: value["active"] and value["phase"] == "WAITING_SOURCE")
waiting_projection = shell("cat /run/silex-task/current.env")
with tempfile.TemporaryDirectory() as temporary:
    local = Path(temporary) / "projection.env"
    def publish(text):
        local.write_text(text, encoding="utf-8", newline="\n")
        subprocess.run(command + ["push", str(local), "/tmp/silex-cold-state.env"], check=True, capture_output=True, timeout=20)
        shell("mv /tmp/silex-cold-state.env /run/silex-task/current.env")
    try:
        publish(old_projection)
        previous_pid = stats()["pid"]
        shell("killall silex-ui")
        displayed = wait(stats, lambda value: value["pid"] != previous_pid)
        assert task()["task_id"] == waiting["task_id"] and task()["active"]
        safe = displayed["task_phase"] != "SUCCEEDED" and displayed["task_active"] == "1"
        shell("mv /run/silex-task/current.env /tmp/silex-missing-projection.env")
        previous_pid = stats()["pid"]
        shell("killall silex-ui")
        missing = wait(stats, lambda value: value["pid"] != previous_pid)
        safe = safe and missing["task_phase"] == "PROTOCOL_ERROR" and missing["task_active"] == "1"
        Path("dist/ui-protocol-development/device-cold-state-result.json").write_text(json.dumps(dict(old=old,
            authoritative=waiting, displayed=displayed, missing_projection=missing, safe=safe), indent=2))
    finally:
        publish(waiting_projection)
        shell("printf '%s\\n' " + waiting["task_id"] + " > /run/silex-task/cancel")
        worker.communicate(timeout=20)
assert safe, "Cold UI incorrectly displayed the old success while a different job was active"
print("PASS: cold UI rejects stale success and retains a busy/error state", flush=True)
