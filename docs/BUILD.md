# 构建说明 (Build Guide)

## 环境要求 (WSL / Ubuntu)

```bash
sudo apt install gcc-aarch64-linux-gnu make python3 cpio gzip device-tree-compiler bc flex bison
```

还需要本地准备：
1. **主线 7.1 内核源码**：将 `silex-linux-dandelion` 的 Linux 7.1 内核树链接到 `kernel/linux`。
2. **Android Boot Header 基准镜像**：本地放置一份 `twrp-3.7.1_12-0-blossom.img`（仅用于提取 boot header v2 地址参数，**不纳入 Git 仓库**）。

## 1. 编译精简内核与设备树

```bash
BUILD_DIR="$HOME/.cache/silex-recovery-build"
mkdir -p "$BUILD_DIR"
for patch in kernel/patches/0001-rtc-mt6397-mt6357-poweroff.patch kernel/patches/0002-rtc-mt6397-mt6357-fastboot-reboot.patch; do
    patch_path="$PWD/$patch"
    if ! git -C kernel/linux apply --reverse --check "$patch_path" 2>/dev/null; then
        git -C kernel/linux apply "$patch_path" || exit 1
    fi
done
cp kernel/configs/recovery-7.1.config "$BUILD_DIR/.config"
make -C kernel/linux O="$BUILD_DIR" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
make -C kernel/linux O="$BUILD_DIR" ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- -j"$(nproc)" Image.gz

dtc -I dts -O dtb -o kernel/dts/dandelion-recovery.dtb kernel/dts/dandelion-recovery.dts
```

## 2. 编译 `silex-ui` 和 `silex-adbd`

```bash
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -o overlay/sbin/silex-ui src/silex-ui.c -lutil
aarch64-linux-gnu-strip overlay/sbin/silex-ui
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -o overlay/sbin/silex-adbd src/silex-adbd.c -lutil -pthread
aarch64-linux-gnu-strip overlay/sbin/silex-adbd
```

## 3. 打包 initramfs 与 `recovery.img`

构建机需要本机架构的 Alpine `apk.static`。也可通过 `APK_TOOL` 指定本机可执行的
Alpine `apk`。构建时按根文件系统的 Alpine 仓库和签名密钥安装 ARM64
`python3` 与 `py3-brotli`，用于 Recovery 离线安装 Android BLOCK OTA。

注意：使用 `dandelion-recovery.dtb` 时必须设置 `SKIP_RECOVERY_DTBO=1`（`recovery_dtbo=0`），避免 LK 叠加旧版 vendor dtbo 导致启动失败。

```bash
STAGING=$(mktemp -d)
cp -a rootfs-alpine/. "$STAGING/"
mkdir -p "$STAGING"/{proc,sys,dev,run,tmp,mnt/system,mnt/data,mnt/cache,mnt/super,etc/recovery}
cp -a overlay/. "$STAGING/"
bash scripts/install-android-ota-runtime.sh "$STAGING"
[ -e "$STAGING/init" ] || ln -sf /sbin/init "$STAGING/init"
chmod 0755 "$STAGING/init" "$STAGING/etc/init.d/rcS" "$STAGING"/sbin/silex-* "$STAGING"/usr/local/sbin/* "$STAGING"/usr/local/bin/* 2>/dev/null || true
(cd "$STAGING" && find . -print0 | sort -z | cpio --null -o --format=newc 2>/dev/null | gzip -9 > "$OLDPWD/dist/initramfs-recovery.cpio.gz")
rm -rf "$STAGING"

CMDLINE='bootopt=64S3,32N2,64N2 kpti=off loglevel=3 console=tty0 fbcon=font:TER16x32 clk_ignore_unused regulator_ignore_unused pd_ignore_unused ramoops.mem_address=0x47c90000 ramoops.mem_size=0xe0000 ramoops.console_size=0x40000 ramoops.pmsg_size=0x10000'
SKIP_RECOVERY_DTBO=1 python3 scripts/pack_boot_mainline.py \
    twrp-3.7.1_12-0-blossom.img \
    dist/recovery.img \
    "$BUILD_DIR/arch/arm64/boot/Image.gz" \
    dist/initramfs-recovery.cpio.gz \
    kernel/dts/dandelion-recovery.dtb \
    "$CMDLINE"

python3 scripts/avbtool.py add_hash_footer \
    --image dist/recovery.img \
    --partition_name recovery \
    --partition_size 67108864 \
    --algorithm SHA256_RSA4096 \
    --rollback_index 1 \
    --prop com.android.build.boot.os_version:99.87.36 \
    --prop com.android.build.boot.security_patch:2127-12-31 \
    --prop com.android.build.recovery.fingerprint:Redmi/twrp_blossom/blossom:99.87.36/SP2A.220405.004/1:eng/test-keys \
    --key scripts/keys/testkey_rsa4096.pem

sha256sum dist/recovery.img | tee dist/recovery.img.sha256
```

## 4. 刷入

```bash
fastboot flash recovery dist/recovery.img
fastboot reboot recovery
```
