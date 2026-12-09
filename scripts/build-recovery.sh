#!/usr/bin/env bash
set -euo pipefail

# Silex Linux Recovery build script (WSL/Linux)
# Builds kernel (out-of-tree) + assembles initramfs + packs Android bootimg.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORKSPACE="$(cd "$SCRIPT_DIR/.." && pwd)"

# WSL-native build dir for speed; override with BUILD_DIR env.
BUILD_DIR="${BUILD_DIR:-$HOME/.cache/silex-recovery-build}"
DIST_DIR="$(realpath -m "${DIST_DIR:-$WORKSPACE/dist}")"
KERNEL_SRC="${KERNEL_SRC:-$WORKSPACE/kernel/linux}"
RECOVERY_CONFIG="$WORKSPACE/kernel/configs/recovery-7.1.config"
BASE_BOOT="$WORKSPACE/twrp-3.7.1_12-0-blossom.img"
PACK_PY="$SCRIPT_DIR/pack_boot_mainline.py"

ARCH=arm64
CROSS_COMPILE="${CROSS_COMPILE:-aarch64-linux-gnu-}"
JOBS="${JOBS:-$(nproc)}"
DTB_NAME="${DTB_NAME:-mediatek/mt6762g-xiaomi-dandelion.dtb}"
CMDLINE="${CMDLINE:-bootopt=64S3,32N2,64N2 kpti=off loglevel=4 console=tty0 fbcon=font:TER16x32 ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 ramoops.console_size=0x40000 ramoops.pmsg_size=0x10000}"

log() { printf '[build-recovery] %s\n' "$*"; }
die() { printf '[build-recovery] ERROR: %s\n' "$*" >&2; exit 1; }

need_cmd() { command -v "$1" >/dev/null 2>&1 || die "missing command: $1"; }

check_prereqs() {
    need_cmd make
    need_cmd python3
    need_cmd cpio
    need_cmd gzip
    need_cmd dtc
    if [ "${REUSE_KERNEL:-0}" != 1 ]; then
        [ -d "$KERNEL_SRC" ] || die "kernel source not found: $KERNEL_SRC"
    fi
    [ -f "$RECOVERY_CONFIG" ] || die "recovery config not found: $RECOVERY_CONFIG"
    [ -f "$BASE_BOOT" ] || die "base boot image not found: $BASE_BOOT"
    [ -f "$PACK_PY" ] || die "pack script not found: $PACK_PY"
}

build_kernel() {
    log "kernel source: $KERNEL_SRC"
    log "build dir: $BUILD_DIR"
    mkdir -p "$BUILD_DIR"
    cp "$RECOVERY_CONFIG" "$BUILD_DIR/.config"
    make -C "$KERNEL_SRC" O="$BUILD_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
    make -C "$KERNEL_SRC" O="$BUILD_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" Image.gz dtbs
    log "kernel build done"
}

assemble_initramfs() (
    local staging out
    staging="$(mktemp -d)"
    trap 'rm -rf "$staging"' EXIT
    out="$DIST_DIR/initramfs-recovery.cpio.gz"
    mkdir -p "$DIST_DIR"

    log "assembling initramfs -> $out"
    # Base Alpine rootfs
    cp -a "$WORKSPACE/rootfs-alpine/." "$staging/"

    # Ensure required dirs
    mkdir -p "$staging/proc" "$staging/sys" "$staging/dev" "$staging/run" "$staging/tmp" \
             "$staging/mnt/system" "$staging/mnt/data" "$staging/mnt/cache" "$staging/mnt/super" \
             "$staging/etc/recovery"

    # Apply overlay
    if [ -d "$WORKSPACE/overlay" ]; then
        cp -a "$WORKSPACE/overlay/." "$staging/"
    fi
    bash "$SCRIPT_DIR/install-android-ota-runtime.sh" "$staging"

    # PID1 init for initramfs: kernel runs /init
    if [ ! -e "$staging/init" ]; then
        ln -sf /sbin/init "$staging/init"
    fi

    # Permissions
    chmod 0755 "$staging/init" "$staging/etc/init.d/rcS" 2>/dev/null || true
    chmod 0755 "$staging"/sbin/silex-* "$staging"/usr/local/sbin/* "$staging"/usr/local/bin/* 2>/dev/null || true
    [ -f "$staging/sbin/init" ] || true

    # Build cpio.gz
    (cd "$staging" && find . -print0 | sort -z | cpio --null -o --format=newc 2>/dev/null | gzip -9 > "$out")
    log "initramfs size: $(du -h "$out" | cut -f1)"
)

pack_bootimg() {
    local kernel dtb out
    kernel="$BUILD_DIR/arch/arm64/boot/Image.gz"
    dtb="${DTB_FILE:-$BUILD_DIR/arch/arm64/boot/dts/$DTB_NAME}"
    out="$DIST_DIR/recovery.img"

    [ -f "$kernel" ] || die "kernel not found: $kernel"
    [ -f "$dtb" ] || die "dtb not found: $dtb"

    log "packing bootimg -> $out"
    python3 "$PACK_PY" "$BASE_BOOT" "$out" "$kernel" "$DIST_DIR/initramfs-recovery.cpio.gz" "$dtb" "$CMDLINE"

    # Add AVB hash footer matching TWRP blossom reference as closely as possible.
    # Uses AOSP public test RSA4096 key (same key sha1 as reference TWRP image).
    if [ -f "$SCRIPT_DIR/avbtool.py" ]; then
        log "adding AVB hash footer"
        avb_args=(--image "$out" --partition_name recovery --partition_size 67108864 \
            --algorithm SHA256_RSA4096 --rollback_index 1 \
            --prop com.android.build.boot.os_version:99.87.36 \
            --prop com.android.build.boot.security_patch:2127-12-31 \
            --prop com.android.build.recovery.fingerprint:Redmi/twrp_blossom/blossom:99.87.36/SP2A.220405.004/1:eng/test-keys)
        if [ -f "$SCRIPT_DIR/keys/testkey_rsa4096.pem" ]; then
            avb_args+=(--key "$SCRIPT_DIR/keys/testkey_rsa4096.pem")
        else
            log "WARN: test key missing, falling back to algorithm NONE"
            avb_args=(--image "$out" --partition_name recovery --partition_size 67108864 --algorithm NONE)
        fi
        python3 "$SCRIPT_DIR/avbtool.py" add_hash_footer "${avb_args[@]}"
    else
        log "WARN: avbtool.py not found; image has no AVB footer"
    fi

    sha256sum "$out" | tee "$out.sha256"
    log "output: $out ($(du -h "$out" | cut -f1))"
}

main() {
    check_prereqs
    mkdir -p "$DIST_DIR"
    if [ "${REUSE_KERNEL:-0}" != 1 ]; then
        build_kernel
    fi
    assemble_initramfs
    pack_bootimg
    log "done"
}

main "$@"
