from collections import deque
from pathlib import Path
import re
import subprocess
import sys

if len(sys.argv) != 2:
    raise SystemExit("Usage: check-rom-runtime.py ROM_ARTIFACT_DIR")
out = Path(sys.argv[1]).resolve()
root=out/"tee-runtime-check"
root.mkdir(exist_ok=True)
images=[(out/"crdroid-runtime/apex_payload.img","/lib64/bionic"),
        (out/"crdroid-vendor.img","/lib64"),
        (out/"crdroid-system.img","/system/lib64"), (out/"crdroid-system_ext.img","/lib64")]

def debug(image, command):
    return subprocess.run(["debugfs","-R",command,str(image)],capture_output=True,text=True,check=True).stdout

def extract(image, source, target):
    debug(image,f"dump {source} {target}")
    if not target.is_file():
        raise RuntimeError(f"Could not extract {source}")
    target.chmod(0o755)

extract(images[0][0],"/bin/linker64",root/"linker64")
indexes=[set(re.findall(r"^/\d+/100\d+/\d+/\d+/([^/]+)/",debug(img,f"ls -p {directory}"),re.M))
         for img,directory in images]
system_order = [0, 2, 3, 1]
service_sources = (
    ("crdroid-vendor.img", "/bin/teei_daemon"),
    ("crdroid-vendor.img", "/bin/hw/android.hardware.gatekeeper@1.0-service"),
    ("crdroid-vendor.img", "/bin/hw/android.hardware.keymaster@4.0-service.beanpod"),
    ("crdroid-vendor.img", "/lib64/hw/gatekeeper.beanpod.so"),
    ("crdroid-system_ext.img", "/bin/hwservicemanager"),
    ("crdroid-system.img", "/system/bin/servicemanager"),
)
bin_dir = root / "bin"
bin_dir.mkdir(exist_ok=True)
services = []
for image, source in service_sources:
    target = bin_dir / Path(source).name
    extract(out / image, source, target)
    services.append(target)
for service in services:
    libdir=root/(service.name + ".libs")
    libdir.mkdir(exist_ok=True)
    queue=deque([service])
    seen=set()
    while queue:
        elf=queue.popleft()
        dynamic=subprocess.check_output(["readelf","-dW",elf],text=True)
        for name in re.findall(r"\(NEEDED\).*?\[([^\]]+)\]",dynamic):
            if name in seen:
                continue
            seen.add(name)
            for index in (system_order if service.name.endswith("servicemanager") else range(len(images))):
                image,directory=images[index]
                entries=indexes[index]
                if name in entries:
                    dest=libdir/name
                    extract(image,f"{directory}/{name}",dest)
                    queue.append(dest)
                    break
            else:
                raise RuntimeError(f"{service.name}: unresolved {name}")
    print(f"{service.name}: {len(seen)} direct and transitive libraries",flush=True)
    subprocess.run(["qemu-aarch64","-E",f"LD_LIBRARY_PATH={libdir}",root/"linker64","--list",service],check=True)
