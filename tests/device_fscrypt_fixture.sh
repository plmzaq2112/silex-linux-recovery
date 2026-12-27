#!/bin/sh
# Disposable fscrypt test. The backing file lives entirely in RAM.
set -eu
test "$(stat -f -c %T /tmp)" = tmpfs
fs=${1:-ext4}
case "$fs" in ext4|f2fs) ;; *) exit 2 ;; esac
mount_options=loop,nodev,nosuid,noexec
case "${2:-}" in
    "") ;;
    inlinecrypt) mount_options="$mount_options,inlinecrypt" ;;
    *) exit 2 ;;
esac
work=$(mktemp -d /tmp/silex-fscrypt.XXXXXX)
mounted=0
cleanup() {
    if [ "$mounted" = 1 ]; then
        umount "$work/mount" || return 1
    fi
    rm -f "$work/volume.img"
    rmdir "$work/mount" "$work"
}
trap cleanup EXIT
mkdir "$work/mount"
if [ "$fs" = ext4 ]; then
    truncate -s 48M "$work/volume.img"
    mkfs.ext4 -q -F -O encrypt "$work/volume.img"
else
    truncate -s 128M "$work/volume.img"
    mkfs.f2fs -f -O encrypt "$work/volume.img"
fi
mount -t "$fs" -o "$mount_options" "$work/volume.img" "$work/mount"
mounted=1
if [ "${2:-}" = inlinecrypt ]; then
    awk -v target="$work/mount" '
        $5 == target {
            for (i = 7; i <= NF; i++) {
                if ($i != "-") continue
                if ($(i + 3) ~ /(^|,)inlinecrypt(,|$)/) enabled = 1
                break
            }
        }
        END { exit !enabled }
    ' /proc/self/mountinfo || {
        echo "Kernel did not report inlinecrypt on the fixture mount" >&2
        exit 1
    }
fi
/tmp/silex-test-fscrypt-fixture "$work/mount"
