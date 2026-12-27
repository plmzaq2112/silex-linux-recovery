#!/bin/sh
# Run with a configured ARM64 kernel build that has produced System.map.
set -eu
vendor=$(realpath "${1:?Usage: build-objects.sh VENDOR_TEEI_DIR KERNEL_BUILD}")
build=$(realpath "${2:?Specify the configured kernel build directory}")
script_dir=$(dirname "$(realpath "$0")")
mkdir -p dist/ui-sync-development
out=$(realpath dist/ui-sync-development)
stage=$(mktemp -d "$(dirname "$build")/silex-teei-objects.XXXXXX")
mkdir "$stage/compiler-tmp"
export TMPDIR="$stage/compiler-tmp"
cp -R "$vendor/." "$stage/"
patch --batch --fuzz=0 -d "$stage" -p1 < "$script_dir/linux-7.1.patch"
cd "$stage"
make -C "$build" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- M="$stage" CONFIG_MICROTRUST_TZ_DRIVER=y CONFIG_MICROTRUST_KEYMASTER_DRIVER=y CONFIG_MICROTRUST_VFS_DRIVER=y CONFIG_MICROTRUST_FP_DRIVER=y KCFLAGS="-DCONFIG_MICROTRUST_DYNAMIC_CORE -DCONFIG_MICROTRUST_FP_DRIVER" -j4 tee/tee_core.o tee/tee_shm.o tee/tee_shm_pool.o tee/tee_client_api.o tee/soter/core.o tee/soter/call.o tz_driver/built-in.a tz_dcih/tz_dcih.o tz_dcih/tz_dcih_test.o tz_vfs/vfsFun.o tz_vfs/fp_vendor.o ut_keymaster/ut_keymaster.o teei_fp/fp_func.o
aarch64-linux-gnu-ld -r -o combined.o tee/*.o tee/soter/*.o --whole-archive tz_driver/built-in.a --no-whole-archive tz_dcih/*.o tz_vfs/*.o ut_keymaster/*.o teei_fp/*.o
aarch64-linux-gnu-nm -u combined.o | awk '$1=="U" {print $2}' | sort -u >required.txt
awk '$2 ~ /^[A-Z]$/ {print $3}' "$build/System.map" | sort -u >kernel.txt
comm -23 required.txt kernel.txt > missing.txt
if test -s missing.txt; then
    cat missing.txt >&2
    exit 1
fi
printf '%s\n' "$stage" > "$out/teei-host-stage.txt"
echo "PASS: TEEI objects link without missing kernel symbols"

if test "${3:-}" = "--image"; then
    kernel_output=$(mktemp -d "$(dirname "$build")/silex-teei-kernel.XXXXXX")
    printf '%s\n' "$kernel_output" > "$out/teei-kernel-stage.txt"
    cp -a --reflink=auto "$build/." "$kernel_output/"
    make -C "$build/source" O="$kernel_output" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- \
        KBUILD_VMLINUX_LIBS="$stage/combined.o" -j8 Image.gz
    aarch64-linux-gnu-nm "$kernel_output/vmlinux" > "$stage/final-symbols.txt"
    for symbol in TEEC_OpenSession isee_client_open_session __wait_spi_wq; do
        grep -E " [TD] $symbol$" "$stage/final-symbols.txt"
    done
    cp "$kernel_output/arch/arm64/boot/Image.gz" "$out/Image-teei.gz"
fi
