"""Read critical RO flags and compare ADB resources across concurrent shell load."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import shlex
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb", required=True)
parser.add_argument("--output", type=Path, default=Path("dist/ui-idle-development"))
args = parser.parse_args()
command = [args.adb, "-s", "silex-recovery"]
root = args.output
root.mkdir(parents=True, exist_ok=True)

def shell(text):
    return subprocess.run(command + ["shell", text], capture_output=True, text=True, check=True, timeout=20).stdout

snapshot_code = '''import os,json,pathlib
P=pathlib.Path
processes=[]
for p in P('/proc').iterdir():
 if p.name.isdigit():
  try:
   name=(p/'comm').read_text().strip()
   if name not in ('silex-adbd','silex-ui'): continue
   status=dict(line.split(':',1) for line in (p/'status').read_text().splitlines() if ':' in line)
   processes.append(dict(pid=int(p.name),name=name,fd=len(list((p/'fd').iterdir())),rss_kib=int(status.get('VmRSS','0 kB').split()[0])))
  except FileNotFoundError: pass
critical=[]
labels='preloader lk lk2 seccfg devinfo nvram nvdata nvcfg persist proinfo protect1 protect2 efuse tee1 tee2 otp flashinfo'.split()
for label in labels:
 p=P('/dev/disk/by-partlabel')/label
 if p.exists():
  block=p.resolve().name; s=P('/sys/class/block')/block
  critical.append(dict(label=label,device=str(p.resolve()),ro=int((s/'ro').read_text()),bytes=int((s/'size').read_text())*512))
for block in ('mmcblk0boot0','mmcblk0boot1'):
 s=P('/sys/class/block')/block
 if s.exists(): critical.append(dict(label=block,device='/dev/'+block,ro=int((s/'ro').read_text()),bytes=int((s/'size').read_text())*512))
print(json.dumps(dict(processes=processes,critical=critical,serial_present=P('/dev/ttyGS0').exists(),usb_network_present=P('/sys/class/net/usb0').exists(),uptime=float(P('/proc/uptime').read_text().split()[0]))))
'''

def snapshot():
    return json.loads(shell("python3 -c " + shlex.quote(snapshot_code)))

def request(index):
    result = subprocess.run(command + ["shell", f"printf 'audit-{index}\\n'; printf 'stderr-{index}\\n' >&2; exit 0"], capture_output=True, text=True, check=True, timeout=20)
    assert result.stdout == f"audit-{index}\n", result.stdout
    assert result.stderr == f"stderr-{index}\n", result.stderr

for index in range(10):
    request(index)
before = snapshot()
assert before["critical"] and all(item["ro"] == 1 and item["bytes"] > 0 for item in before["critical"])
started = time.monotonic()
with ThreadPoolExecutor(max_workers=4) as executor:
    list(executor.map(request, range(200)))
time.sleep(3)
after = snapshot()
old = {item["name"]: item for item in before["processes"]}
new = {item["name"]: item for item in after["processes"]}
for name in ("silex-adbd", "silex-ui"):
    assert old[name]["pid"] == new[name]["pid"], (old, new)
    assert new[name]["fd"] <= old[name]["fd"], (old, new)
    assert new[name]["rss_kib"] <= old[name]["rss_kib"] + 2048, (old, new)
assert before["critical"] == after["critical"]
result = dict(before=before, after=after, requests=200, concurrency=4,
              elapsed_seconds=time.monotonic()-started, passed=True,
              limitation="Short resource regression, not an hours-long soak or clean-host test")
(root / "device-final-audit.json").write_text(json.dumps(result, indent=2))
print("PASS: critical RO flags/capacities recorded; 200 concurrent shell requests, stable PID/FD and bounded RSS", flush=True)
