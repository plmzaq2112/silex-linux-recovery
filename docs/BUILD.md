# 构建说明 (Build Guide)

## 环境要求 (WSL / Ubuntu)

```bash
sudo apt install gcc-aarch64-linux-gnu make python3 cpio gzip device-tree-compiler bc flex bison
```

还需要本地准备：
1. **主线 7.1 内核源码**：将 `silex-linux-dandelion` 的 Linux 7.1 内核树链接到 `kernel/linux`。
2. **Android Boot Header 基准镜像**：本地放置一份 `twrp-3.7.1_12-0-blossom.img`（仅用于提取 boot header v2 地址参数，**不纳入 Git 仓库**）。

## 一键全源码构建（推荐）

仓库提供统一构建脚本 `scripts/build-recovery.sh`，自动完成：
1. 交叉编译 `src/silex-ui.c` 与 `src/silex-adbd.c`（不依赖 `overlay/sbin/` 中预编译文件）；
2. 幂等应用 `kernel/patches/0001..0004` 并编译精简内核与 `kernel/dts/dandelion-recovery.dts`；
3. 若本地缺少 `rootfs-alpine/`，自动调用 `scripts/fetch-alpine-rootfs.sh` 校验并拉取 Alpine 3.24.4 ARM64 minirootfs，再组装 initramfs、安装 ARM64 OTA 运行时、校验 LF 换行符；
4. 以 `SKIP_RECOVERY_DTBO=1` 打包 64 MiB `recovery.img` 并执行 AVB 签名与校验。

```bash
bash scripts/build-recovery.sh --version 0.2.0
# 复用已编译内核，仅重编用户态与 initramfs：
bash scripts/build-recovery.sh --reuse-kernel --version 0.2.0
# 仅跑全量宿主测试 / 交叉编译用户态 / 构建本地预览渲染器：
make test
make arm64 dtb preview
```

如需分步手动执行，参考下面第 1–3 节。

## 1. 编译精简内核与设备树

```bash
BUILD_DIR="$HOME/.cache/silex-recovery-build"
mkdir -p "$BUILD_DIR"
for patch in kernel/patches/0001-rtc-mt6397-mt6357-poweroff.patch kernel/patches/0002-rtc-mt6397-mt6357-fastboot-reboot.patch kernel/patches/0003-musb-release-request-dma-after-channel-stop.patch kernel/patches/0004-ft8006s-release-resources-on-unbind.patch; do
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

UI 的 Inter ASCII 子集已生成并保存为 `src/font_inter.h`，常规构建无需 Pillow。
更新字体时安装 Pillow，再在仓库根目录运行 `python3 scripts/build-ui-font.py`。
字体来源、SHA256 与许可见 `assets/fonts/`。终端继续使用 Terminus 点阵字体。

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

## 新 UI 开发验证

以下流程只生成开发产物，不更新发行版本。需要本地保存原始
`dist/v0.1.3/recovery.img`，脚本会核对其已发布 SHA256，再复用内核和 DTB。
脚本替换 UI、ADB、init 和任务运行库，保留基准镜像中的文件类型与权限，
为新文件补充 Linux 权限，最后验证 AVB 和 64 MiB 镜像尺寸。

```bash
mkdir -p dist/ui-development
python3 -m unittest discover -s tests -p 'test_*.py'
gcc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -o dist/ui-development/test-ui tests/test_ui.c -lutil
ASAN_OPTIONS=detect_leaks=0 dist/ui-development/test-ui
gcc -O2 -Wall -Wextra -Werror -o dist/ui-development/test-adbd tests/test_adbd.c -pthread -lutil
timeout 10 dist/ui-development/test-adbd
gcc -O2 -Wall -Wextra -Werror -o dist/ui-development/test-power tests/test_power.c
dist/ui-development/test-power
gcc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -o dist/ui-development/test-task-protocol tests/test_task_protocol.c
dist/ui-development/test-task-protocol
gcc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -o dist/ui-development/test-mount-info tests/test_mount_info.c
dist/ui-development/test-mount-info
gcc -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -o dist/ui-development/test-sync-fscrypt tests/test_sync_fscrypt.c -pthread -lutil
dist/ui-development/test-sync-fscrypt
python3 scripts/build-ui-development.py
```

开发镜像为 `dist/ui-development/recovery.img`，附带镜像及用户空间文件校验清单。
此流程需要已验证的本地基准镜像，不能代替上面的完整源码构建流程。
内核变更必须先按前文应用补丁并构建，再明确指定替换内核；DTB 仍取自基线：

```bash
python3 scripts/build-ui-development.py --kernel "$HOME/.cache/silex-recovery-build/arch/arm64/boot/Image.gz"
```

`kernel-sha256.txt` 记录实际嵌入的 Image.gz 摘要。MUSB 修复的函数级回归直接
读取链接内核树，因此完整 Python 测试应在 WSL/Linux 且该源码链接有效时运行。
可用 `--output dist/ui-protocol-development` 将下一轮候选产物与当前已刷镜像分开。

0.2.0 候选复用同一打包流程；版本由 rcS 提供，`--version` 只检查一致性：

```bash
python3 scripts/build-ui-development.py --version 0.2.0 \
  --kernel "$HOME/.cache/silex-recovery-build/arch/arm64/boot/Image.gz" --output dist/v0.2.0
```

目录同时生成 `build-info.json`、`source-sha256.txt`、`userspace-sha256.txt` 与镜像校验文件。
这些记录绑定当前镜像，不能从旧开发目录复制“通过”状态。最终设备回归为
`device_adb_final.py --inject-partial-frames` 和 `device_final_audit.py --output dist/v0.2.0`；
前者须处于无活动刷写任务的 Recovery，受控注入只触发 ADB/USB 重连。
任务字段与错误处理约束见 [TASK-PROTOCOL.md](TASK-PROTOCOL.md)。
源码和离机测试通过后，还需在目标手机验收显示、触控、按键、息屏唤醒、
ADB、串口、sideload、任务异常恢复及电源操作，再决定是否发布。

不连接手机也能调用实际渲染器输出 PPM，用于检查页面布局。
预览中的 CPU、内存、内核和电量来自构建主机，不能作为手机实测结果。

```bash
gcc -O2 -Wall -Wextra -Werror -o dist/ui-development/silex-ui-preview src/silex-ui.c -lutil
dist/ui-development/silex-ui-preview --preview home dist/ui-development/home.ppm
dist/ui-development/silex-ui-preview --preview files dist/ui-development/files.ppm /tmp
dist/ui-development/silex-ui-preview --preview busy dist/ui-development/busy.ppm
dist/ui-development/silex-ui-preview --preview storage dist/ui-development/storage.ppm
dist/ui-development/silex-ui-preview --preview properties dist/ui-development/properties.ppm /etc/hostname
```

设备验收脚本位于 `tests/device_*.py`，通过 `--adb` 与 `--serial` 明确选择设备。
`device_ui_input.py` 需先推送到手机 `/tmp`。任务与屏幕测试不安装 ROM。
`device_storage.py` 会临时切换 userdata 挂载模式并恢复，fsck 仅针对 /tmp 的镜像。
`device_ui_confirmation.py` 使用脚本只写 /tmp 的自测 ZIP，不运行真实 Silex wipe。
`device_image_review.py` 只复制当前 boot 到 /tmp，验证 IMG 预检与最终确认前取消；
不写入真实 boot。IMG 的实际写入与损坏后重试由临时磁盘测试覆盖。
`device_dma_stress.py` 临时重绑 USB，循环传输与读取 boot，并记录 swiotlb 使用量；
运行时 ADB 和串口会短暂断开，不得与刷写或其他设备任务并行。
`device_input_recovery.py` 真实解绑并恢复触控驱动，检查 KEY-ONLY 导航及快速重绑；
`device_input_task.py` 检查等待 sideload 在触控失效期间持续运行及按键取消。
两项测试均有延迟自动重绑兜底。依赖本机 fts_ts/spi3.0，不应直接用于其他设备。
`device_input_initial_state.py` 验证内核省略相同坐标事件时，重启后的第一下触控仍正确。
`device_busy_notice.py` 验证分区页的只读说明不会残留到另一任务的 Busy 页面。
