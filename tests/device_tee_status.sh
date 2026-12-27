#!/bin/sh
# Read-only diagnostics for a booted TEEI test image.
set -eu
uname -r
for node in /dev/teei_config /dev/teei_client /dev/tz_vfs /dev/ut_keymaster /dev/isee_tee0; do
    if [ -c "$node" ]; then
        ls -l "$node"
    else
        printf 'missing %s\n' "$node"
    fi
done
awk '$5 == "/mnt/data" { print }' /proc/self/mountinfo
dmesg | grep -iE 'microtrust|soter|teei|isee_tee|soter-shared-mem' || true
