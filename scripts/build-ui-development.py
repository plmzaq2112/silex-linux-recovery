"""Build a development image on v0.1.3, optionally with a specified kernel."""
import argparse
import gzip
import hashlib
import os
import json
import re
from pathlib import Path
import stat
import struct
import subprocess
import tarfile

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--kernel", type=Path, help="explicit replacement Image.gz; retains baseline DTB")
parser.add_argument("--enable-pwm-backlight", action="store_true",
                    help="enable the existing Dandelion PWM backlight node in the baseline DTB")
parser.add_argument("--enable-teei-shared-memory", action="store_true",
                    help="reserve the MT6765 Soter shared-memory pool for a TEEI test kernel")
parser.add_argument("--cryptsetup-runtime", type=Path,
                    help="tar archive of the isolated ARM64 Alpine cryptsetup staging root")
parser.add_argument("--output", type=Path, default=Path("dist/ui-development"), help="separate development artifacts")
parser.add_argument("--version", help="require this version in the init script")
args = parser.parse_args()
version = re.search(r'^RECOVERY_VERSION="([0-9]+\.[0-9]+\.[0-9]+)"$', Path("overlay/etc/init.d/rcS").read_text(), re.M).group(1)
if args.version and args.version != version:
    parser.error("Requested version does not match overlay/etc/init.d/rcS")

output = args.output
output.mkdir(parents=True, exist_ok=True)
(output / "validation-record.json").unlink(missing_ok=True)
baseline = Path("dist/v0.1.3/recovery.img")
base = baseline.read_bytes()
assert hashlib.sha256(base).hexdigest() == "333c1c33b84c3bb5be5274a8b75ff97ae42c71a1c239169258f0e933bf7e96c9"

for name in ("silex-ui", "silex-adbd"):
    command = ["aarch64-linux-gnu-gcc", "-static", "-O2", "-Wall", "-Wextra", "-Werror",
               "-o", str(output / name), f"src/{name}.c", "-lutil"]
    if name.endswith("adbd"):
        command.append("-pthread")
    subprocess.run(command, check=True)
    subprocess.run(["aarch64-linux-gnu-strip", str(output / name)], check=True)


def align(size, unit=4):
    return (size + unit - 1) // unit * unit


def entry(name, mode, content=b""):
    fields = [1, mode, 0, 0, 1, 0, len(content), 0, 0, 0, 0, len(name.encode()) + 1, 0]
    result = b"070701" + b"".join(f"{value:08x}".encode() for value in fields)
    result += name.encode() + b"\0"
    result += bytes(-len(result) % 4)
    return result + content + bytes(-len(content) % 4)


page = struct.unpack_from("<I", base, 36)[0]
kernel_size = struct.unpack_from("<I", base, 8)[0]
ramdisk_size = struct.unpack_from("<I", base, 16)[0]
dtb_size = struct.unpack_from("<I", base, 1648)[0]
assert base[:8] == b"ANDROID!" and struct.unpack_from("<I", base, 40)[0] == 2
ramdisk_offset = page + align(kernel_size, page)
dtb_offset = ramdisk_offset + align(ramdisk_size, page)
archive = gzip.decompress(base[ramdisk_offset:ramdisk_offset + ramdisk_size])
replacements = {}
for name in (
    "etc/init.d/rcS", "usr/local/lib/silex/android_ota.py", "usr/local/lib/silex/adb_sideload.py",
    "usr/local/lib/silex/task_state.py", "usr/local/lib/silex/package_info.py", "usr/local/lib/silex/system_files.py",
    "usr/local/lib/silex/storage_tools.py",
    "usr/local/lib/silex/file_tools.py",
    "usr/local/lib/silex/mount_state.py",
    "usr/local/lib/silex/task_progress.py",
      "usr/local/lib/silex/legacy_zip.py",
      "usr/local/lib/silex/image_tools.py",
    "usr/local/sbin/silex-task", "usr/local/sbin/silex-sideload", "usr/local/sbin/silex-flash",
    "usr/local/sbin/silex-unlock-system",
    "usr/share/licenses/inter/OFL.txt",
):
    replacements[name] = (stat.S_IFREG | (0o755 if "/sbin/" in name or name.endswith("rcS") else 0o644),
                          Path("overlay", name).read_bytes())
    assert b"\r\n" not in replacements[name][1], f"Linux runtime file must use LF: {name}"
for name in ("silex-ui", "silex-adbd"):
    replacements[f"sbin/{name}"] = (stat.S_IFREG | 0o755, (output / name).read_bytes())

if args.cryptsetup_runtime:
    prefix = "opt/silex-cryptsetup"
    with tarfile.open(args.cryptsetup_runtime) as runtime:
        for member in runtime:
            name = Path(member.name)
            if name.is_absolute() or ".." in name.parts:
                raise ValueError(f"Unsafe cryptsetup runtime member: {name}")
            path = name.as_posix()
            if path != "sbin/cryptsetup" and not path.startswith("usr/lib/") and not (
                name.parent == Path("lib") and ".so" in name.name
            ):
                continue
            if member.isdir():
                continue
            key = f"{prefix}/{path}"
            if key in replacements:
                raise ValueError(f"Duplicate cryptsetup runtime entry: {path}")
            if member.issym() and member.linkname not in ("", ".", "..") and Path(member.linkname).name == member.linkname:
                replacements[key] = (stat.S_IFLNK | 0o777, member.linkname.encode())
            elif member.isfile():
                replacements[key] = (stat.S_IFREG | (member.mode & 0o755), runtime.extractfile(member).read())
            else:
                raise ValueError(f"Unsupported cryptsetup runtime entry: {path}")
    for path in ("sbin/cryptsetup", "lib/ld-musl-aarch64.so.1"):
        mode, binary = replacements[f"{prefix}/{path}"]
        if not stat.S_ISREG(mode) or binary[:6] != b"\x7fELF\x02\x01" or binary[18:20] != b"\xb7\0":
            raise ValueError(f"Expected an ARM64 ELF executable: {path}")
    root = f"/{prefix}"
    wrapper = (
        "#!/bin/sh\n"
        f"export OPENSSL_MODULES={root}/usr/lib/ossl-modules\n"
        f'exec {root}/lib/ld-musl-aarch64.so.1 --library-path {root}/lib:{root}/usr/lib {root}/sbin/cryptsetup "$@"\n'
    )
    replacements["sbin/cryptsetup"] = (stat.S_IFREG | 0o755, wrapper.encode())

records = {}
offset = 0
while True:
    header = archive[offset:offset + 110]
    assert header[:6] == b"070701"
    length = int(header[54:62], 16)
    name_size = int(header[94:102], 16)
    name = archive[offset + 110:offset + 110 + name_size - 1].decode()
    payload = align(offset + 110 + name_size)
    end = align(payload + length)
    if name == "TRAILER!!!":
        break
    key = name.removeprefix("./")
    assert key not in records, key
    records[key] = archive[offset:end]
    offset = end
for name, (mode, content) in replacements.items():
    records[name] = entry(name, mode, content)
    parent = Path(name).parent
    while str(parent) != ".":
        records.setdefault(parent.as_posix(), entry(parent.as_posix(), stat.S_IFDIR | 0o755))
        parent = parent.parent
assembled = b"".join(records[name] for name in sorted(records)) + entry("TRAILER!!!", 0)
assembled += bytes(-len(assembled) % 512)
ramdisk = output / "initramfs-recovery.cpio.gz"
ramdisk.write_bytes(gzip.compress(assembled, mtime=0))
kernel, dtb = output / "kernel.tmp", output / "dtb.tmp"
kernel_bytes = args.kernel.read_bytes() if args.kernel else base[page:page + kernel_size]
assert kernel_bytes[:2] == b"\x1f\x8b", "Expected compressed ARM64 Image.gz"
kernel.write_bytes(kernel_bytes)
(output / "kernel-sha256.txt").write_text(hashlib.sha256(kernel_bytes).hexdigest() + "  Image.gz\n")
dtb.write_bytes(base[dtb_offset:dtb_offset + dtb_size])
if args.enable_teei_shared_memory:
    compatible = subprocess.check_output(["fdtget", str(dtb), "/utos", "compatible"], text=True).strip()
    if compatible != "microtrust,utos":
        raise ValueError("Baseline DTB lacks the expected Microtrust TEEI node")
    for cell in ("#address-cells", "#size-cells"):
        width = subprocess.check_output(
            ["fdtget", "-t", "u", str(dtb), "/reserved-memory", cell], text=True
        ).strip()
        if width != "2":
            raise ValueError(f"Expected two cells for /reserved-memory {cell}")
    node = "/reserved-memory/soter-shared-mem"
    def write_property(kind, name, *values):
        subprocess.run(["fdtput", "-t", kind, str(dtb), node, name, *values], check=True)

    subprocess.run(["fdtput", "-c", str(dtb), node], check=True)
    write_property("s", "compatible", "microtrust,shared_mem")
    write_property("x", "no-map")
    write_property("x", "size", "0", "600000")
    write_property("x", "alignment", "0", "200000")
    write_property("x", "alloc-ranges", "0", "40000000", "0", "50000000")
if args.enable_pwm_backlight:
    compatible = subprocess.check_output(["fdtget", str(dtb), "/backlight", "compatible"], text=True).strip()
    if compatible != "pwm-backlight":
        raise ValueError("Baseline DTB lacks the expected Dandelion PWM backlight")
    subprocess.run(["fdtput", "-t", "s", str(dtb), "/backlight", "status", "okay"], check=True)
image = output / "recovery.img"
subprocess.run(["python3", "scripts/pack_boot_mainline.py", str(baseline), str(image), str(kernel), str(ramdisk), str(dtb)],
               env={**os.environ, "SKIP_RECOVERY_DTBO": "1"}, check=True)
subprocess.run(["python3", "scripts/avbtool.py", "add_hash_footer", "--image", str(image),
    "--partition_name", "recovery", "--partition_size", "67108864", "--algorithm", "SHA256_RSA4096",
    "--rollback_index", "1", "--key", "scripts/keys/testkey_rsa4096.pem",
    "--prop", "com.android.build.boot.os_version:99.87.36",
    "--prop", "com.android.build.boot.security_patch:2127-12-31",
    "--prop", "com.android.build.recovery.fingerprint:Redmi/twrp_blossom/blossom:99.87.36/SP2A.220405.004/1:eng/test-keys"], check=True)
subprocess.run(["python3", "scripts/avbtool.py", "verify_image", "--image", str(image),
                "--key", "scripts/keys/testkey_rsa4096.pem"], check=True)
assert image.stat().st_size == 67108864
digest = hashlib.sha256(image.read_bytes()).hexdigest()
image.with_suffix(".img.sha256").write_text(f"{digest}  recovery.img\n")
(output / "userspace-sha256.txt").write_text("".join(
    f"{hashlib.sha256(content).hexdigest()}  {name}\n" for name, (_, content) in sorted(replacements.items())))
(output / "build-info.json").write_text(json.dumps({
    "version": version, "recovery_sha256": digest, "recovery_bytes": image.stat().st_size,
    "baseline_sha256": hashlib.sha256(base).hexdigest(),
    "kernel_sha256": hashlib.sha256(kernel_bytes).hexdigest(),
    "dtb_sha256": hashlib.sha256(dtb.read_bytes()).hexdigest(),
    "compiler": subprocess.check_output(["aarch64-linux-gnu-gcc", "--version"], text=True).splitlines()[0],
    "avb_verified": True,
}, indent=2) + "\n")
(output / "source-sha256.txt").write_text("".join(
    f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.as_posix()}\n"
    for path in sorted(Path("src").glob("*.[ch]"))))
kernel.unlink()
dtb.unlink()
print("Recovery", version, digest)
