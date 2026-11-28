#!/bin/bash
set -e
tmp=/tmp/rec-check2
rm -rf "$tmp"
mkdir -p "$tmp"
zcat /mnt/c/Users/31806/Documents/AI_Project/Redmi_9A/silex-linux-recovery/dist/initramfs-recovery.cpio.gz | cpio -id -D "$tmp" --no-absolute-filenames >/dev/null 2>&1
for f in init sbin/init etc/init.d/rcS usr/local/sbin/recovery-power usr/local/sbin/serial-shell etc/inittab; do
  echo "--- $f"
  if [ -L "$tmp/$f" ]; then echo "symlink $(readlink "$tmp/$f")"
  elif [ -f "$tmp/$f" ]; then file "$tmp/$f"; sed -n '1s/\r/<CR>/gp' "$tmp/$f" | head -1
  else echo MISSING; fi
done
echo "===BUSYBOX==="
file "$tmp/bin/busybox"
readelf -l "$tmp/bin/busybox" | grep interpreter
echo "===DROPBEAR==="
file "$tmp/usr/sbin/dropbear"
readelf -l "$tmp/usr/sbin/dropbear" | grep interpreter
