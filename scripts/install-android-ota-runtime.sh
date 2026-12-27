#!/usr/bin/env bash
set -euo pipefail

staging="$(realpath "${1:?Usage: install-android-ota-runtime.sh INITRAMFS_STAGING}")"
apk="${APK_TOOL:-apk.static}"
if ! command -v "$apk" >/dev/null 2>&1; then
    printf 'Install a host apk.static or set APK_TOOL to a host Alpine apk binary.\n' >&2
    exit 1
fi

# Resolve ARM64 packages using the staged Alpine release and its trusted keys.
# Build hosts cannot run ARM64 APK maintainer scripts during this step.
"$apk" --root "$staging" --arch aarch64 --no-cache --no-scripts add python3 py3-brotli cryptsetup
test -x "$staging/usr/bin/python3"
test -x "$staging/sbin/cryptsetup"
