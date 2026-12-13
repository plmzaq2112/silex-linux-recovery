"""Observe an already-running read-only ROM check with Busy awake and visible."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--task-id", required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
root = Path("dist/ui-protocol-development")
def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=15).stdout
def task():
    return json.loads(shell("cat /run/silex-task/current.json"))
def stats():
    return dict(line.split("=", 1) for line in shell("cat /run/silex-ui-render.env").splitlines() if "=" in line)
current = task()
assert current["task_id"] == args.task_id and current["active"] and current["check_only"]
frame = subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], capture_output=True, check=True, timeout=20).stdout
lit = any(any(frame[y * 2944 + x * 4:y * 2944 + x * 4 + 3]) for y in range(0, 1600, 80) for x in range(0, 720, 80))
if not lit:
    shell("python3 /tmp/device_ui_input.py power")
    time.sleep(0.5)
shell("python3 /tmp/device_ui_input.py home; python3 /tmp/device_ui_input.py tap 300 1200")
samples, errors, captured = 0, [], set()
last_pulse = time.monotonic()
with (root / "rom-check-ui-states.jsonl").open("w") as history:
    while True:
        current, displayed = task(), stats()
        assert current["task_id"] == args.task_id
        history.write(json.dumps(dict(task=current, ui=displayed)) + "\n")
        history.flush()
        if displayed.get("task_phase") == "PROTOCOL_ERROR":
            errors.append(displayed)
        if displayed.get("task_id") == args.task_id and displayed["view"] == "busy":
            samples += 1
            partition = current.get("partition", "")
            if partition and partition not in captured:
                path = root / ("device-preflight-" + partition + ".raw")
                with path.open("wb") as raw:
                    subprocess.run(command + ["exec-out", "cat", "/dev/fb0"], stdout=raw, check=True, timeout=20)
                captured.add(partition)
                print("Observed Busy: " + partition, flush=True)
        if not current["active"]:
            break
        if time.monotonic() - last_pulse > 15:
            shell("python3 /tmp/device_ui_input.py volume-up")  # Select only; never confirm/cancel.
            last_pulse = time.monotonic()
        time.sleep(1)
assert samples > 10 and not errors, (samples, errors)
(root / "rom-check-ui-result.json").write_text(json.dumps(dict(task_id=args.task_id,
    samples=samples, captured_partitions=sorted(captured), protocol_errors=errors, passed=True), indent=2))
print("PASS: visible Busy remained coherent during the original-ROM preflight", flush=True)
