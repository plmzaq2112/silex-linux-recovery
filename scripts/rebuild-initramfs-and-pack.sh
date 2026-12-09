#!/bin/bash
set -e
WORK=/mnt/c/Users/31806/Documents/AI_Project/Redmi_9A/silex-linux-recovery
DIST="$WORK/dist"
BUILD=/home/a12bbb/.cache/silex-recovery-build
staging=$(mktemp -d)
trap 'rm -rf "$staging"' EXIT
cp -a "$WORK/rootfs-alpine/." "$staging/"
mkdir -p "$staging/proc" "$staging/sys" "$staging/dev" "$staging/run" "$staging/tmp" \
  "$staging/mnt/system" "$staging/mnt/data" "$staging/mnt/cache" "$staging/mnt/super" "$staging/etc/recovery"
cp -a "$WORK/overlay/." "$staging/"
bash "$WORK/scripts/install-android-ota-runtime.sh" "$staging"
ln -sf /sbin/init "$staging/init" 2>/dev/null || true
chmod 0755 "$staging/etc/init.d/rcS" "$staging/usr/local/sbin/recovery-power" "$staging/usr/local/sbin/serial-shell" 2>/dev/null || true
(cd "$staging" && find . -print0 | sort -z | cpio --null -o --format=newc 2>/dev/null | gzip -9 > "$DIST/initramfs-recovery.cpio.gz")
echo "initramfs-ok $(ls -lh $DIST/initramfs-recovery.cpio.gz | awk '{print $5}')"
python3 "$WORK/scripts/pack_boot_mainline.py" \
  "$WORK/twrp-3.7.1_12-0-blossom.img" "$DIST/recovery.img" \
  "$BUILD/arch/arm64/boot/Image.gz" "$DIST/initramfs-recovery.cpio.gz" \
  "$DIST/boot-current.dtb" \
  'bootopt=64S3,32N2,64N2 earlycon=mtk8250,0x11002000 console=ttyS0,921600n1 console=tty0 fbcon=font:TER16x32 kpti=off ignore_loglevel log_buf_len=4M panic=5 ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 ramoops.console_size=0x40000 ramoops.pmsg_size=0x10000'
python3 "$WORK/scripts/avbtool.py" add_hash_footer \
  --image "$DIST/recovery.img" --partition_name recovery --partition_size 67108864 \
  --algorithm SHA256_RSA4096 --key "$WORK/scripts/keys/testkey_rsa4096.pem" --rollback_index 1 \
  --prop com.android.build.boot.os_version:99.87.36 \
  --prop com.android.build.boot.security_patch:2127-12-31 \
  --prop com.android.build.recovery.fingerprint:Redmi/twrp_blossom/blossom:99.87.36/SP2A.220405.004/1:eng/test-keys
sha256sum "$DIST/recovery.img" > "$DIST/recovery.img.sha256"
cp "$DIST/recovery.img" "$WORK/recovery.img"
cp "$DIST/recovery.img.sha256" "$WORK/recovery.img.sha256"
tail -1 "$DIST/recovery.img.sha256"
