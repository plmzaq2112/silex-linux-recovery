# Recovery Build

## Prerequisites (WSL/Ubuntu)

- `aarch64-linux-gnu-gcc`, `make`, `python3`, `cpio`, `gzip`, `dtc`, `bc`, `flex`, `bison`
- Kernel source symlink: `kernel/linux` -> dandelion kernel 7.1 tree (WSL path)

## Build (standard)

```bash
# from WSL
cd /mnt/c/Users/31806/Documents/AI_Project/Redmi_9A/silex-linux-recovery
bash scripts/build-recovery.sh
```

Outputs in `dist/`:
- `initramfs-recovery.cpio.gz`
- `recovery.img`
- `recovery.img.sha256`
- `build.log` (if redirected)

## Packing / AVB

- Bootimg v2 packer: `scripts/pack_boot_mainline.py`
- AVB: `scripts/avbtool.py` + `scripts/keys/testkey_rsa4096.pem` (SHA256_RSA4096, rollback_index 1, partition_size 67108864)
- Keep recovery_dtbo by default; `SKIP_RECOVERY_DTBO=1` only for controlled experiments.

## 7.1 Build Notes (FACT)

- WSL build cache used during investigation: `/home/a12bbb/.cache/silex-recovery-build`
- `CONFIG_IPV6` was temporarily disabled **in build cache only** for F-008 diagnosis. `kernel/configs/recovery-7.1.config` in repo still has IPv6 enabled. Sync before release/commit of config.
- `kernel/dts/twrp-base-simplefb-wdtfix-nopmu-gic.dtb` is the current best 7.1 DTB (TWRP base + simplefb + wdtfix + nopmu + GIC5/SPI/cpufreq fixes).

## Key Images

| Image | Status | SHA256 |
|---|---|---|
| `dist/recovery-twrpkernel-ourd-fblog.img` | 4.19 observable baseline, COM6 verified | `4865145bfa84ea150ec55377a5a5bbc9acda799ae30052571e3b44083c7f39b2` |
| `dist/recovery-7.1-twrpdtb-gicfix-spifix-ipv6off.img` | 7.1 kernel boots, SMP stall at crng init | `cf004bcb991a284cd7c02dd336aebe73a52494f76d34a3044b6b0f984d4c9b5e` |

## Default recovery access (after userspace boot)

- USB network (NCM+ACM gadget): host gets DHCP from `172.16.42.1`, SSH on `172.16.42.1:22`
- Serial: `ttyGS0` (COM6 on Windows)
- Default credentials: `root / recovery` (**change or replace with SSH key for real use**)
- SSH authorized keys: `overlay/root/.ssh/authorized_keys`

## Flash

**Requires explicit human approval before any flash/partition write.**

Target: `recovery` partition (64MiB). Verify partition on device before flashing. User reported `fastboot boot` unavailable; normal flow is flash + boot into recovery mode.
