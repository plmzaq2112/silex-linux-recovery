# Recovery Build

## Prerequisites (WSL/Ubuntu)

- `aarch64-linux-gnu-gcc`, `make`, `python3`, `cpio`, `gzip`, `dtc`, `bc`, `flex`, `bison`
- Kernel source symlink: `kernel/linux` -> dandelion kernel 7.1 tree

## Build

```bash
# from WSL
cd /mnt/c/Users/31806/Documents/AI_Project/Redmi_9A/silex-linux-recovery
bash scripts/build-recovery.sh
```

Outputs in `dist/`:
- `initramfs-recovery.cpio.gz`
- `recovery.img`
- `recovery.img.sha256`
- `build.log` (if you redirect output)

## Default recovery access

- USB network (NCM+ACM gadget): host gets DHCP from `172.16.42.1`, SSH on `172.16.42.1:22`
- Serial: `ttyGS0` (host handshake, same as existing initramfs)
- Default credentials: `root / recovery` (**change or replace with SSH key for real use**)
- SSH authorized keys: `overlay/root/.ssh/authorized_keys`

## Flash

**Requires explicit human approval before any flash/partition write.**

Target candidate: `recovery` partition (p2, 64MiB) — verify on device before flashing.
