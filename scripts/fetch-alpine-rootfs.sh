#!/usr/bin/env bash
set -euo pipefail

# Download and populate the ARM64 Alpine Linux minirootfs for Silex Recovery.
# Requires curl/wget, tar, sha256sum, and a host Alpine apk.static (or APK_TOOL).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/.." && pwd)"

ALPINE_BRANCH="${ALPINE_BRANCH:-v3.24}"
ALPINE_VERSION="${ALPINE_VERSION:-3.24.4}"
ALPINE_ARCH="aarch64"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}"
TARGET_DIR="$(realpath -m "${1:-$WORKSPACE/rootfs-alpine}")"
APK="${APK_TOOL:-apk.static}"

BASE_PACKAGES=(
    device-mapper
    dropbear
    e2fsprogs
    e2fsprogs-extra
    f2fs-tools
    gptfdisk
    lvm2
    parted
    rsync
    zstd
)

log() { printf '[fetch-alpine-rootfs] %s\n' "$*"; }
die() { printf '[fetch-alpine-rootfs] ERROR: %s\n' "$*" >&2; exit 1; }

download() {
    local url="$1" dest="$2"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --retry 3 -o "$dest" "$url"
    elif command -v wget >/dev/null 2>&1; then
        wget -qO "$dest" "$url"
    else
        die "curl or wget is required"
    fi
}

command -v tar >/dev/null 2>&1 || die "missing command: tar"
command -v sha256sum >/dev/null 2>&1 || die "missing command: sha256sum"
command -v "$APK" >/dev/null 2>&1 || die "Install host apk.static or set APK_TOOL to an Alpine apk binary."

tarball="alpine-minirootfs-${ALPINE_VERSION}-${ALPINE_ARCH}.tar.gz"
base_url="${ALPINE_MIRROR}/${ALPINE_BRANCH}/releases/${ALPINE_ARCH}"

tmpdir="$(mktemp -d)"
trap 'rm -rf "$tmpdir"' EXIT

log "downloading ${tarball} and checksum..."
download "${base_url}/${tarball}" "${tmpdir}/${tarball}"
download "${base_url}/${tarball}.sha256" "${tmpdir}/${tarball}.sha256"

(cd "$tmpdir" && sha256sum -c "${tarball}.sha256")

rm -rf "$TARGET_DIR"
mkdir -p "$TARGET_DIR"
tar -xzf "${tmpdir}/${tarball}" -C "$TARGET_DIR"

cat > "$TARGET_DIR/etc/apk/repositories" <<EOF
${ALPINE_MIRROR}/${ALPINE_BRANCH}/main
${ALPINE_MIRROR}/${ALPINE_BRANCH}/community
EOF

log "installing ARM64 base packages into $TARGET_DIR..."
"$APK" --root "$TARGET_DIR" --arch "$ALPINE_ARCH" --no-cache --no-scripts add "${BASE_PACKAGES[@]}"

test -f "$TARGET_DIR/etc/alpine-release"
log "ready: Alpine $(cat "$TARGET_DIR/etc/alpine-release") ($ALPINE_ARCH) at $TARGET_DIR"
