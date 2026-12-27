#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/.." && pwd)"
INITRAMFS="${1:-$WORKSPACE/dist/initramfs-recovery.cpio.gz}"

[ -f "$INITRAMFS" ] || { printf 'Initramfs not found: %s\n' "$INITRAMFS" >&2; exit 1; }

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

gzip -dc "$INITRAMFS" | cpio -id -D "$tmp" --no-absolute-filenames >/dev/null 2>&1

for f in \
    init \
    sbin/init \
    sbin/silex-ui \
    sbin/silex-adbd \
    etc/init.d/rcS \
    etc/inittab \
    usr/bin/python3 \
    usr/local/sbin/recovery-power \
    usr/local/sbin/silex-task \
    usr/local/sbin/silex-flash \
    usr/local/sbin/silex-sideload; do
    echo "--- $f"
    if [ -L "$tmp/$f" ]; then
        echo "symlink $(readlink "$tmp/$f")"
    elif [ -f "$tmp/$f" ]; then
        file "$tmp/$f"
        if grep -q $'\r' "$tmp/$f" 2>/dev/null; then
            echo "WARNING: CRLF detected in $f"
        fi
    else
        echo "MISSING"
    fi
done

echo "===BUSYBOX==="
file "$tmp/bin/busybox"
readelf -l "$tmp/bin/busybox" | grep interpreter || true
echo "===DROPBEAR==="
file "$tmp/usr/sbin/dropbear"
readelf -l "$tmp/usr/sbin/dropbear" | grep interpreter || true
