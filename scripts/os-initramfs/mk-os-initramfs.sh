#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/../.." && pwd)"
OUT="${1:-$WORKSPACE/dist/initramfs-silex-os.cpio.gz}"

sh -n "$SCRIPT_DIR/init"

STAGING=$(mktemp -d)
trap 'rm -rf "$STAGING"' EXIT

mkdir -p "$STAGING"/{bin,sbin,usr/bin,usr/sbin,proc,sys,dev,mnt/super,mnt/userdata,mnt/lower,newroot,etc}

# Prefer static busybox from silex-linux-dandelion if present (zero .so deps)
STATIC_BB="/mnt/c/Users/31806/Documents/AI_Project/Redmi_9A/silex-linux-dandelion/rootfs/initramfs/bin/busybox"
if [ -f "$STATIC_BB" ]; then
    cp -a "$STATIC_BB" "$STAGING/bin/busybox"
else
    cp -a "$WORKSPACE/rootfs-alpine/bin/busybox" "$STAGING/bin/busybox"
    mkdir -p "$STAGING/lib"
    cp -a "$WORKSPACE/rootfs-alpine/lib/ld-musl-aarch64.so.1" "$STAGING/lib/"
    cp -a "$WORKSPACE/rootfs-alpine/lib/libc.musl-aarch64.so.1" "$STAGING/lib/" 2>/dev/null || true
fi

for cmd in sh ash mount umount mkdir sleep grep head cut basename dirname ls cat echo ip mkswap swapon switch_root; do
    ln -sf /bin/busybox "$STAGING/bin/$cmd"
done
for cmd in switch_root mkswap swapon ip mount umount; do
    ln -sf /bin/busybox "$STAGING/sbin/$cmd"
done

tr -d '\r' < "$SCRIPT_DIR/init" > "$STAGING/init"
chmod 0755 "$STAGING/init"

mkdir -p "$(dirname "$OUT")"
(cd "$STAGING" && find . -print0 | sort -z | cpio --null -o --format=newc 2>/dev/null | gzip -9 > "$OUT")
ls -lh "$OUT"
