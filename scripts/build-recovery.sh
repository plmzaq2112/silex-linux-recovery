#!/usr/bin/env bash
set -euo pipefail

# Silex Linux Recovery unified from-source build script (WSL/Linux).
# Builds userspace (silex-ui, silex-adbd), optionally builds kernel + DTB,
# assembles initramfs, packs Android bootimg (header v2), and signs/verifies AVB.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/.." && pwd)"

# WSL-native build dir for speed; override with BUILD_DIR env.
BUILD_DIR="${BUILD_DIR:-$HOME/.cache/silex-recovery-build}"
DIST_DIR="$(realpath -m "${DIST_DIR:-$WORKSPACE/dist}")"
ROOTFS_DIR="${ROOTFS_DIR:-$WORKSPACE/rootfs-alpine}"
KERNEL_SRC="${KERNEL_SRC:-$WORKSPACE/kernel/linux}"
KERNEL_IMAGE="${KERNEL_IMAGE:-}"
RECOVERY_CONFIG="$WORKSPACE/kernel/configs/recovery-7.1.config"
RECOVERY_DTS="$WORKSPACE/kernel/dts/dandelion-recovery.dts"
BASE_BOOT="${BASE_BOOT:-$WORKSPACE/twrp-3.7.1_12-0-blossom.img}"
PACK_PY="$SCRIPT_DIR/pack_boot_mainline.py"

ARCH=arm64
CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"
JOBS="${JOBS:-$(nproc)}"
SKIP_RECOVERY_DTBO="${SKIP_RECOVERY_DTBO:-1}"
SKIP_KERNEL_PATCHES="${SKIP_KERNEL_PATCHES:-0}"
SKIP_USERSPACE_BUILD="${SKIP_USERSPACE_BUILD:-0}"
REUSE_KERNEL="${REUSE_KERNEL:-0}"
EXPECT_VERSION="${EXPECT_VERSION:-}"

CMDLINE="${CMDLINE:-bootopt=64S3,32N2,64N2 kpti=off loglevel=3 console=tty0 fbcon=font:TER16x32 clk_ignore_unused regulator_ignore_unused pd_ignore_unused ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 ramoops.console_size=0x40000 ramoops.pmsg_size=0x10000}"

KERNEL_PATCHES=(
    "kernel/patches/0001-rtc-mt6397-mt6357-poweroff.patch"
    "kernel/patches/0002-rtc-mt6397-mt6357-fastboot-reboot.patch"
    "kernel/patches/0003-musb-release-request-dma-after-channel-stop.patch"
    "kernel/patches/0004-ft8006s-release-resources-on-unbind.patch"
)

log() { printf '[build-recovery] %s\n' "$*"; }
die() { printf '[build-recovery] ERROR: %s\n' "$*" >&2; exit 1; }
need_cmd() { command -v "$1" >/dev/null 2>&1 || die "missing command: $1"; }

usage() {
    cat <<'EOF'
Usage: build-recovery.sh [options]

Options:
  --reuse-kernel         Reuse existing Image.gz in BUILD_DIR (or --kernel)
  --kernel PATH          Explicit prebuilt ARM64 Image.gz (implies --reuse-kernel)
  --dtb PATH             Explicit prebuilt DTB (default: compile kernel/dts/dandelion-recovery.dts)
  --output DIR           Output directory (default: dist/)
  --version X.Y.Z        Verify RECOVERY_VERSION in overlay/etc/init.d/rcS matches
  -h, --help             Show this help
EOF
}

parse_args() {
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --reuse-kernel) REUSE_KERNEL=1; shift ;;
            --kernel) KERNEL_IMAGE="${2:?--kernel requires a path}"; REUSE_KERNEL=1; shift 2 ;;
            --dtb) DTB_FILE="${2:?--dtb requires a path}"; shift 2 ;;
            --output) DIST_DIR="$(realpath -m "${2:?--output requires a directory}")"; shift 2 ;;
            --version) EXPECT_VERSION="${2:?--version requires a value}"; shift 2 ;;
            -h|--help) usage; exit 0 ;;
            *) die "unknown option: $1" ;;
        esac
    done
}

check_version() {
    local rcS="$WORKSPACE/overlay/etc/init.d/rcS"
    local ver
    ver="$(sed -n 's/^RECOVERY_VERSION="\([0-9][0-9]*\.[0-9][0-9]*\.[0-9][0-9]*\)"$/\1/p' "$rcS" | head -n 1)"
    [ -n "$ver" ] || die "could not parse RECOVERY_VERSION from $rcS"
    if [ -n "$EXPECT_VERSION" ] && [ "$ver" != "$EXPECT_VERSION" ]; then
        die "version mismatch: expected $EXPECT_VERSION, rcS has $ver"
    fi
    log "recovery version: $ver"
}

check_prereqs() {
    need_cmd python3
    need_cmd cpio
    need_cmd gzip
    if [ "$SKIP_USERSPACE_BUILD" != 1 ]; then
        need_cmd "${CROSS_COMPILE}gcc"
        need_cmd "${CROSS_COMPILE}strip"
    fi
    if [ "$REUSE_KERNEL" != 1 ]; then
        need_cmd make
        need_cmd git
        [ -d "$KERNEL_SRC" ] || die "kernel source not found: $KERNEL_SRC"
        [ -f "$RECOVERY_CONFIG" ] || die "recovery config not found: $RECOVERY_CONFIG"
    fi
    if [ -z "${DTB_FILE:-}" ]; then
        need_cmd dtc
        [ -f "$RECOVERY_DTS" ] || die "recovery dts not found: $RECOVERY_DTS"
    fi
    [ -f "$BASE_BOOT" ] || die "base boot image not found: $BASE_BOOT"
    [ -f "$PACK_PY" ] || die "pack script not found: $PACK_PY"
}

apply_kernel_patches() {
    [ "$SKIP_KERNEL_PATCHES" = 1 ] && return 0
    local patch patch_path
    for patch in "${KERNEL_PATCHES[@]}"; do
        patch_path="$WORKSPACE/$patch"
        [ -f "$patch_path" ] || die "missing kernel patch: $patch_path"
        if ! git -C "$KERNEL_SRC" apply --reverse --check "$patch_path" 2>/dev/null; then
            log "applying patch: $patch"
            git -C "$KERNEL_SRC" apply "$patch_path" || die "failed to apply patch: $patch"
        fi
    done
}

build_kernel() {
    log "kernel source: $KERNEL_SRC"
    log "build dir: $BUILD_DIR"
    apply_kernel_patches
    mkdir -p "$BUILD_DIR"
    cp "$RECOVERY_CONFIG" "$BUILD_DIR/.config"
    make -C "$KERNEL_SRC" O="$BUILD_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
    make -C "$KERNEL_SRC" O="$BUILD_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" Image.gz
    log "kernel build done"
}

build_dtb() {
    if [ -n "${DTB_FILE:-}" ]; then
        [ -f "$DTB_FILE" ] || die "dtb not found: $DTB_FILE"
        log "using explicit dtb: $DTB_FILE"
        return 0
    fi
    mkdir -p "$BUILD_DIR"
    DTB_FILE="$BUILD_DIR/dandelion-recovery.dtb"
    log "compiling dtb -> $DTB_FILE"
    dtc -I dts -O dtb -o "$DTB_FILE" "$RECOVERY_DTS"
}

build_userspace() {
    [ "$SKIP_USERSPACE_BUILD" = 1 ] && return 0
    local bin_dir="$BUILD_DIR/userspace"
    mkdir -p "$bin_dir"
    log "compiling silex-ui and silex-adbd from src/"
    "${CROSS_COMPILE}gcc" -static -O2 -Wall -Wextra -Werror \
        -o "$bin_dir/silex-ui" "$WORKSPACE/src/silex-ui.c" -lutil
    "${CROSS_COMPILE}strip" "$bin_dir/silex-ui"
    "${CROSS_COMPILE}gcc" -static -O2 -Wall -Wextra -Werror \
        -o "$bin_dir/silex-adbd" "$WORKSPACE/src/silex-adbd.c" -lutil -pthread
    "${CROSS_COMPILE}strip" "$bin_dir/silex-adbd"
}

check_lf_endings() {
    local staging="$1"
    local f
    for f in \
        "$staging/etc/init.d/rcS" \
        "$staging"/usr/local/sbin/* \
        "$staging"/usr/local/bin/* \
        "$staging"/usr/local/lib/silex/*.py; do
        [ -f "$f" ] || continue
        grep -Iq '' "$f" 2>/dev/null || continue
        if grep -q $'\r' "$f" 2>/dev/null; then
            die "CRLF line ending detected in staged runtime file: $f"
        fi
    done
}

assemble_initramfs() (
    local staging out
    staging="$(mktemp -d)"
    trap 'rm -rf "$staging"' EXIT
    out="$DIST_DIR/initramfs-recovery.cpio.gz"
    mkdir -p "$DIST_DIR"

    log "assembling initramfs -> $out"
    if [ ! -f "$ROOTFS_DIR/etc/alpine-release" ]; then
        log "rootfs not present at $ROOTFS_DIR; fetching Alpine minirootfs..."
        bash "$SCRIPT_DIR/fetch-alpine-rootfs.sh" "$ROOTFS_DIR"
    fi
    cp -a "$ROOTFS_DIR/." "$staging/"

    mkdir -p "$staging/proc" "$staging/sys" "$staging/dev" "$staging/run" "$staging/tmp" \
             "$staging/mnt/system" "$staging/mnt/data" "$staging/mnt/cache" "$staging/mnt/super" \
             "$staging/etc/recovery"

    if [ -d "$WORKSPACE/overlay" ]; then
        cp -a "$WORKSPACE/overlay/." "$staging/"
    fi
    if [ "$SKIP_USERSPACE_BUILD" != 1 ]; then
        cp "$BUILD_DIR/userspace/silex-ui" "$staging/sbin/silex-ui"
        cp "$BUILD_DIR/userspace/silex-adbd" "$staging/sbin/silex-adbd"
    fi

    bash "$SCRIPT_DIR/install-android-ota-runtime.sh" "$staging"

    if [ ! -e "$staging/init" ]; then
        ln -sf /sbin/init "$staging/init"
    fi

    chmod 0755 "$staging/init" "$staging/etc/init.d/rcS" 2>/dev/null || true
    chmod 0755 "$staging"/sbin/silex-* "$staging"/usr/local/sbin/* "$staging"/usr/local/bin/* 2>/dev/null || true
    check_lf_endings "$staging"

    (cd "$staging" && find . -print0 | sort -z | cpio --null -o --format=newc 2>/dev/null | gzip -9 -n > "$out")
    log "initramfs size: $(du -h "$out" | cut -f1)"
)

pack_bootimg() {
    local kernel out img_size
    kernel="${KERNEL_IMAGE:-$BUILD_DIR/arch/arm64/boot/Image.gz}"
    out="$DIST_DIR/recovery.img"

    [ -f "$kernel" ] || die "kernel not found: $kernel"
    [ -f "$DTB_FILE" ] || die "dtb not found: $DTB_FILE"

    log "packing bootimg -> $out (SKIP_RECOVERY_DTBO=$SKIP_RECOVERY_DTBO)"
    SKIP_RECOVERY_DTBO="$SKIP_RECOVERY_DTBO" python3 "$PACK_PY" \
        "$BASE_BOOT" "$out" "$kernel" "$DIST_DIR/initramfs-recovery.cpio.gz" "$DTB_FILE" "$CMDLINE"

    [ -f "$SCRIPT_DIR/avbtool.py" ] || die "avbtool.py not found: $SCRIPT_DIR/avbtool.py"
    [ -f "$SCRIPT_DIR/keys/testkey_rsa4096.pem" ] || die "AVB test key not found: $SCRIPT_DIR/keys/testkey_rsa4096.pem"

    log "adding and verifying AVB hash footer"
    python3 "$SCRIPT_DIR/avbtool.py" add_hash_footer \
        --image "$out" \
        --partition_name recovery \
        --partition_size 67108864 \
        --algorithm SHA256_RSA4096 \
        --rollback_index 1 \
        --prop com.android.build.boot.os_version:99.87.36 \
        --prop com.android.build.boot.security_patch:2127-12-31 \
        --prop com.android.build.recovery.fingerprint:Redmi/twrp_blossom/blossom:99.87.36/SP2A.220405.004/1:eng/test-keys \
        --key "$SCRIPT_DIR/keys/testkey_rsa4096.pem"

    python3 "$SCRIPT_DIR/avbtool.py" verify_image \
        --image "$out" \
        --key "$SCRIPT_DIR/keys/testkey_rsa4096.pem"

    img_size="$(stat -c%s "$out")"
    [ "$img_size" -eq 67108864 ] || die "unexpected recovery.img size: $img_size (expected 67108864)"

    sha256sum "$out" | tee "$out.sha256"
    log "output: $out ($(du -h "$out" | cut -f1))"
}

main() {
    parse_args "$@"
    check_version
    check_prereqs
    mkdir -p "$DIST_DIR"
    build_userspace
    if [ "$REUSE_KERNEL" != 1 ]; then
        build_kernel
    fi
    build_dtb
    assemble_initramfs
    pack_bootimg
    log "done"
}

main "$@"
