"""Observe an existing install task; never start, cancel, or restart it."""
import argparse
import json
from pathlib import Path
import shlex
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--task-id", required=True)
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
code = '''import json,pathlib
P=pathlib.Path
task=json.loads(P('/run/silex-task/current.json').read_text())
processes=[]
for path in P('/proc').iterdir():
 if not path.name.isdigit(): continue
 try:
  name=(path/'comm').read_text().strip()
  if name not in ('silex-adbd','silex-ui','silex-task','silex-flash'): continue
  status=dict(x.split(':',1) for x in (path/'status').read_text().splitlines() if ':' in x)
  processes.append(dict(pid=int(path.name),name=name,fd=len(list((path/'fd').iterdir())),rss_kib=int(status.get('VmRSS','0 kB').split()[0]),state=status['State'].strip()))
 except FileNotFoundError: pass
print(json.dumps(dict(task_id=task['task_id'],phase=task['phase'],active=task['active'],owner_pid=task['pid'],processes=processes,uptime=float(P('/proc/uptime').read_text().split()[0]))))
'''
def sample():
    value = subprocess.run(command + ["shell", "python3 -c " + shlex.quote(code)], capture_output=True, text=True, check=True, timeout=20)
    result = json.loads(value.stdout)
    assert result["task_id"] == args.task_id, result
    return result

initial = sample()
assert initial["active"]
samples = [initial]
args.output.mkdir(parents=True, exist_ok=True)
with (args.output / "install-resources.jsonl").open("w") as history:
    while True:
        value = samples[-1]
        history.write(json.dumps(value) + "\n"); history.flush()
        if not value["active"]: break
        time.sleep(10)
        samples.append(sample())
time.sleep(5)
settled = [sample() for _ in range(3)]
before = {p["name"]: p for p in initial["processes"] if p["name"] in ("silex-ui", "silex-adbd")}
for name, original in before.items():
    endings = [next(p for p in state["processes"] if p["name"] == name) for state in settled]
    assert all(p["pid"] == original["pid"] for p in endings)
    assert min(p["fd"] for p in endings) <= original["fd"], (before, settled)
    assert min(p["rss_kib"] for p in endings) <= original["rss_kib"] + 2048, (before, settled)
assert all(p["pid"] != initial["owner_pid"] for state in settled for p in state["processes"])
assert not any(p["state"].startswith('Z') for state in settled for p in state["processes"])
result = dict(initial=initial, settled=settled, samples=len(samples),
              observed_seconds=settled[-1]["uptime"]-initial["uptime"],
              phases=sorted({state["phase"] for state in samples}), passed=True,
              limitation="Only the recorded interval and processes; not a days-long soak")
(args.output / "install-resources-result.json").write_text(json.dumps(result, indent=2))
print("PASS: install observation ended; UI/ADB PID/FD/RSS stable and task owner reaped", flush=True)
