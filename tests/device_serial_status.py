"""Read bounded recovery status via ACM without rebooting or controlling tasks."""
from pathlib import Path
import argparse
import time
import serial

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--adb-threads", action="store_true")
parser.add_argument("--restart-adb-after-success", action="store_true")
args = parser.parse_args()

command = ("\r\necho STATUS_BEGIN; cat /proc/uptime; cat /run/silex-task/current.env; "
           "ps -o pid,ppid,stat,comm; "
           "mount -t debugfs none /sys/kernel/debug 2>/dev/null; "
           "cat /sys/kernel/debug/swiotlb/io_tlb_used /sys/kernel/debug/swiotlb/io_tlb_nslabs; "
           "dmesg | grep -E 'swiotlb|oom-kill|Out of memory|blocked for more' | tail -12; "
           "echo STATUS_END\r\n")
if args.adb_threads:
    command = ("\r\necho STATUS_BEGIN; cat /run/adb_state; "
               "p=$(pidof silex-adbd); for t in /proc/$p/task/*; do echo $t; cat $t/syscall; cat $t/wchan; cat $t/stack; done; "
               "ls -l /proc/$p/fd; echo STATUS_END\r\n")
if args.restart_adb_after_success:
    # This is service recovery, not a phone reboot. The completed installation
    # identity and inactive state must match before the daemon is touched.
    import base64
    code = ('import json,os,signal,pathlib; '
            'd=json.load(open("/run/silex-task/current.json")); '
            'assert d["task_id"]=="266afb31fe114c2b801550fb0a7528a1" and d["active"] is False and d["phase"]=="SUCCEEDED"; '
            '[os.kill(int(p.name),signal.SIGTERM) for p in pathlib.Path("/proc").iterdir() '
            'if p.name.isdigit() and (p/"comm").exists() and (p/"comm").read_text().strip()=="silex-adbd"]')
    encoded = base64.b64encode(code.encode()).decode()
    command = '\r\npython3 -c "import base64;exec(base64.b64decode(\'' + encoded + '\'))"\r\n'
captured = bytearray()
with serial.Serial("COM6", 115200, timeout=0.2, write_timeout=3) as port:
    port.write(command.encode())
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline and len(captured) < 262144:
        try:
            captured.extend(port.read(8192))
        except serial.SerialException:
            if not args.restart_adb_after_success: raise
            break
        if b"\r\nSTATUS_END\r" in captured:
            break
name = "adb-service-restart.log" if args.restart_adb_after_success else "adb-threads.log" if args.adb_threads else "serial-status.log"
Path("dist/ui-local-development/" + name).write_bytes(captured)
print(captured.decode(errors="replace"))
