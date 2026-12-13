"""Measure dirty-row output on the real phone's idle Home screen."""
import argparse
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--serial", default="silex-recovery")
args = parser.parse_args()
command = [args.adb, "-s", args.serial]


def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, timeout=15)


shell("killall silex-ui || true")
time.sleep(2)
owner = int(shell("pidof silex-ui").stdout.strip())


def wait_stats(minimum):
    until = time.monotonic() + 25
    while time.monotonic() < until:
        response = shell("cat /run/silex-ui-render.env")
        if response.returncode == 0:
            values = dict(line.split("=", 1) for line in response.stdout.splitlines() if "=" in line)
            required = ("pid", "frames", "bytes_written", "full_frame_bytes", "render_us")
            if not all(key in values for key in required):
                continue
            values = {key: int(values[key]) for key in required}
            if values.get("pid") == owner and values["frames"] >= minimum:
                return values
        time.sleep(0.4)
    raise AssertionError("No live UI render counters")


before = wait_stats(5)
after = wait_stats(before["frames"] + 10)
frames = after["frames"] - before["frames"]
written = after["bytes_written"] - before["bytes_written"]
full = frames * after["full_frame_bytes"]
result = {"frames": frames, "actual_bytes": written, "full_frame_bytes": full,
          "reduction_percent": round(100 * (1 - written / full), 2),
          "mean_render_ms": round((after["render_us"] - before["render_us"]) / frames / 1000, 3)}
assert written < full * 0.8, result
Path("dist/ui-development/device-render-measurement.json").write_text(json.dumps(result, indent=2) + "\n")
print(json.dumps(result), flush=True)
