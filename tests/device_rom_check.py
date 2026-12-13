"""Read-only original-ROM sideload acceptance. Never calls the install path."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--rom", required=True)
parser.add_argument("--serial", default="silex-recovery")
parser.add_argument("--output", type=Path, default=Path("dist/ui-development"))
args = parser.parse_args()
command = [args.adb, "-s", args.serial]
root = args.output
root.mkdir(parents=True, exist_ok=True)


def state():
    try:
        result = subprocess.run(command + ["shell", "cat /run/silex-task/current.json"],
                                capture_output=True, text=True, timeout=10)
        return json.loads(result.stdout) if result.returncode == 0 else None
    except (subprocess.TimeoutExpired, ValueError):
        return None


previous = state()
assert previous is None or not previous["active"], previous
with (root / "rom-check-device.log").open("wb") as device_log, (root / "rom-check-host.log").open("wb") as host_log:
    waiter = subprocess.Popen(command + ["shell", "silex-sideload --check --format-data"], stdout=device_log, stderr=subprocess.STDOUT)
    while True:
        current = state()
        if current and current["active"] and current["phase"] == "WAITING_SOURCE" and current["task_id"] != (previous or {}).get("task_id"):
            break
        if waiter.poll() is not None:
            raise AssertionError("Sideload arming failed; inspect rom-check-device.log")
        time.sleep(0.2)
    identity = current["task_id"]
    transfer = subprocess.Popen(command + ["sideload", args.rom], stdout=host_log, stderr=subprocess.STDOUT)
    print("Read-only sideload started: " + identity, flush=True)
    last = None
    protocol_errors = []
    with (root / "rom-check-states.jsonl").open("w") as history:
        while True:
            current = state()
            if current and current["task_id"] == identity:
                history.write(json.dumps(current) + "\n")
                history.flush()
                displayed = subprocess.run(command + ["shell", "cat /run/silex-ui-render.env"], capture_output=True, text=True, timeout=10)
                if displayed.returncode == 0:
                    ui = dict(line.split("=", 1) for line in displayed.stdout.splitlines() if "=" in line)
                    if ui.get("task_phase") == "PROTOCOL_ERROR":
                        protocol_errors.append(ui)
                status = (current["phase"], current["partition"], current["progress"] // 10)
                if status != last:
                    print(f"{current['phase']} {current['partition']}: {current['bytes_done']:,}/{current['bytes_total']:,}", flush=True)
                    last = status
                if not current["active"]:
                    break
            time.sleep(1)
            if waiter.poll() is not None and transfer.poll() is not None:
                final = state()
                if not final or final.get("task_id") != identity or final.get("active"):
                    raise AssertionError("Both transfer processes ended without a final task record")
    waiter.wait(timeout=20)
    transfer.wait(timeout=20)
    assert current["phase"] == "SUCCEEDED", current
    assert waiter.returncode == 0, waiter.returncode
    assert current["bytes_total"] > 0 and current["bytes_done"] == current["bytes_total"]
    assert "Check only" in current["options"]
    assert current["check_only"] and current["result_kind"] == "preflight" and not current["install_verified"]
    assert not protocol_errors, protocol_errors
    (root / "rom-check-result.json").write_text(json.dumps(current, indent=2) + "\n")
    print("PASS: original ROM preflight succeeded with real partition byte counters; no install was requested", flush=True)
