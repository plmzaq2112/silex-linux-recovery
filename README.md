# Silex Linux Recovery

Redmi 9A (`dandelion` / MT6762G, A-only) 的原生 Linux 救砖 Recovery，基于 **主线 Linux 7.1 (`mt6765+`)** 与 **Alpine Linux 3.24.4** 最小救援 rootfs 构建，面向手机 Linux（Ubuntu / Alpine / postmarketOS）日常维护与救砖。

## 当前版本 `v0.2.0`

`v0.2.0` 引入新的原生 UI、Files、分区工具、实时 Busy 任务页和安装确认流程。
Files 可只读访问 Android 主系统，标准本地 ZIP 与无需 SD 卡的 sideload 共用安装器。
原始 crDroid 12.10 已通过两种入口的全新安装、分区回读和 Recovery 保留校验。
本轮修复包括 MUSB DMA 释放、触控重绑与首触，以及 ADB 半包导致事件循环阻塞的问题。
验证范围与限制见 [0.2.0 发布说明](docs/RELEASE-0.2.0.md)，镜像从 [v0.2.0 Pre-release](https://github.com/plmzaq2112/silex-linux-recovery/releases/tag/v0.2.0) 下载。

### 主要功能
- **主线 7.1 精简内核（`7.1.0-dandelion-recovery-a12bbb`）**：8 核 SMP、硬件看门狗（`mtk-wdt`）、`syscon-reboot-mode`（支持重启到 Fastboot / Recovery）、MT6357 PMIC `RTC_BBPU` 硬件断电关机、`pstore/ramoops` 崩溃日志持久化；已关闭未使用的 DRM/GPU、音频、摄像头、WiFi/BT、MT6370 等驱动与 DTB 节点。
- **原生图形界面（`silex-ui`）**：
  - 基于 `simplefb`（`/dev/fb0`），操作界面使用 Inter，终端保留 Terminus 字体。
  - 支持 `fts_ts` 触控与 `mt6779-keypad` / `mtk-pmic-keys` 物理按键。
  - 顶栏显示实时时间（`HH:MM:SS`，`CST-8`）与 `adc-battery` 电量百分比。
  - 普通页面 30 秒降亮、60 秒息屏；活动 Busy 页仅自动降亮，手动息屏不停止后台任务。
  - 电源键、双击唤醒；触控丢失时支持按键降级及恢复。
  - 内置 PTY 终端、软键盘与电源菜单；Files 提供浏览、属性、文本、SHA256 和受控删除/导出。
  - 实时任务日志、分区字节进度、任务互斥、预检后最终写入确认；boot IMG 必须显式选择目标。
- **USB 维护通道（`NCM + ACM + ADB`）**：
  - USB 网卡（`usb0`）：`172.16.42.1/24`，`dropbear` SSH 监听 `22` 端口。
  - USB 串口（`ttyGS0`）：插线即可获取 root shell。
  - ADB 支持 root shell、普通文件及目录的 push/pull、sideload 与重启，可与 USB 串口同时使用。
- **分区保护与救砖工具箱**：
  - 自动生成全部 43 个 `/dev/disk/by-partlabel/*` 符号链接并识别 microSD（`mmcblk1p1`）。
  - 开机自动清理 `para` BCB 标志防止重启死循环，并将 `preloader`/`lk`/`nvram`/`nvdata`/`persist` 等 17 个关键底层分区设为只读（`blockdev --setro`）。
  - 集成 `e2fsprogs`、`f2fs-tools`、`parted`、`gdisk`、`dmsetup`/`lvm2`、`zstd`、`rsync`、`tar`、`dd`，并提供 `tools`（别名 `help`/`?`）、`recovery-chroot`、`recovery-pstore`、`recovery-ums`。

### 注意事项
- 关机后如插入 USB 数据线/充电器，MT6357 PMIC 检测到 5V 供电会自动拉起开机（硬件特性）。

## 仓库结构

- `src/` - 原生 C 源码（`silex-ui.c`、`font_ter16x32.h`、`silex-adbd.c`）
- `kernel/configs/recovery-7.1.config` - 精简后的 7.1 Recovery 内核配置
- `kernel/dts/dandelion-recovery.dts` - Recovery 专用设备树源码（基于 `silex-linux-dandelion` 稳定 DTB 派生，保留 `simplefb` 并禁用未使用外设）
- `overlay/` - initramfs 覆盖层（`/etc/init.d/rcS`、`silex-ui`、触控固件、救援脚本）
- `rootfs-alpine/` - Alpine 3.24.4 最小救援 rootfs（不纳入 Git，构建时由 `scripts/fetch-alpine-rootfs.sh` 按需拉取并安装 `e2fsprogs`/`f2fs-tools`/`parted`/`gdisk`/`lvm2`/`zstd`/`rsync`/`dropbear`）
- `scripts/` - 构建、打包（`pack_boot_mainline.py`）与 AVB 签名脚本（`avbtool.py`）
- `docs/BUILD.md` - 完整构建与刷入说明

开发验收见 [UI 开发记录](docs/UI-DEVELOPMENT.md) 和 [存储加密兼容性](docs/USERDATA-ENCRYPTION.md)。本地构建产物集中在 `dist/`。

## 快速刷入

从 [Releases](https://github.com/plmzaq2112/silex-linux-recovery/releases) 下载 `recovery.img`：

```bash
fastboot flash recovery recovery.img
fastboot reboot recovery
```

## Android 卡刷

Redmi 9A 的完整 Android BLOCK OTA 可以通过 `silex-flash` 从 microSD 安装，
也可通过下面的 USB sideload 流程直接从电脑安装。
安装器支持 Android 动态分区、ext4 vendor 和 Brotli 压缩的 v4 完整块传输。
当前仅支持完整包，增量包、`payload.bin` OTA 和需要额外 Edify 操作的包会被拒绝。
安装器将 vendor 暂存到 `/tmp` 后检查原厂 Recovery 恢复服务。若存在该服务且包本身关闭了 AVB 验证，
则在写入前停用它。若包要求验证原始 vendor，安装器会拒绝刷入，以免 Android 启动时恢复原厂 Recovery。

```sh
mkdir -p /mnt/sd
mount -o ro /dev/mmcblk1p1 /mnt/sd
silex-flash --check /mnt/sd/android.zip
silex-flash --replace-super /mnt/sd/android.zip
```

从 Silex OS 切换到 Android 时，`--replace-super` 明确允许把 `super` 上的 Silex 底座转换为 Android 动态分区。
安装器会先校验包，再写入并回读逻辑分区和 Android 启动镜像，并核对 Recovery 的刷前刷后哈希。
安装器默认保留 `userdata`，也不重分区。PenguinOS 要求 `userdata` 使用 F2FS。
如要清空并格式化该分区，先把 ZIP 放到 microSD、卸载 `/mnt/data`，再运行
`silex-flash --replace-super --format-data /mnt/sd/android.zip`。
已经使用 Android 动态分区的设备可以省略 `--replace-super`。

对于含 `backuptool` 的 crDroid 12.10 等完整块更新包，使用原始 ZIP 执行全新安装，
预检也要带 `--format-data`，以检查包中的 F2FS 配置。

```sh
silex-flash --check --format-data /mnt/sd/crdroid.zip
umount /mnt/data
silex-flash --format-data /mnt/sd/crdroid.zip
```

从 Silex OS 转换时还需加 `--replace-super`。全新安装清空 `userdata`，
也跳过旧系统附加组件的迁移。需要保留这些组件的升级会在写盘前被拒绝。
当原包声明的分区组上限较大、实际逻辑分区仍放得下时，安装器会按设备容量建立分区组。
ZIP 中附带的 `recovery.img` 不会写入。若安装脚本明确要求写入 Recovery，则拒绝安装。

日志分别记录预检、写入与同步、分区回读以及格式化耗时。预检和写入使用有界 Brotli
解压缓冲。若刷写中断，请回到 Recovery，用同一份原包和相同选项从头重试。
模拟测试覆盖了 `super` 元数据与 `boot` 写到一半时的重试，确认重试会重新校验和写入，
且 Recovery 的内容保持一致。中断测试使用模拟磁盘，真机验证覆盖正常刷入和启动。

## USB ADB 与 sideload

ADB 支持 `adb root`、`adb shell`、`adb exec-out`、普通文件及目录的
`adb push/pull`、重启命令和 `adb sideload`。
USB 组合包含 NCM、ACM 和 ADB，Recovery 的 ADB 提供 root shell。
文件传输使用旧版 sync 协议，上传采用临时文件和原子替换，暂不支持上传符号链接。

```sh
adb devices
adb shell
adb push local-file /tmp/local-file
adb pull /tmp/recovery.log
```

从电脑直接安装 Android ZIP 时，先在手机终端运行 `silex-sideload`，
再在电脑运行 `adb sideload ROM.zip`。ZIP 按需从电脑读取，手机无需保存完整包。

需要全新安装时使用 `silex-sideload --format-data`，从 Silex OS 切换时另加
`--replace-super`。这两项选项的含义与 `silex-flash` 相同。
只检查包时使用 `silex-sideload --check`，crDroid 全新安装包的预检再加
`--format-data`。预检模式不会格式化数据。
临时 vendor 检查仍需使用 Recovery 的 `/tmp` 空间，安装前会检查容量。
本地刷包与 sideload 共用安装器和互斥锁。

crDroid 12.10 原包已通过 USB sideload 真机全新安装、分区回读和 Recovery
保留校验，并确认进入首次设置或桌面。本次成功安装约用时 15 分 11 秒。
安装器将子进程的标准输入输出与 sideload 协议分离，格式化日志写入安装日志。

安装结果以手机终端和 `/run/silex-sideload/result.json` 为准，
可用 `adb pull /run/silex-sideload/install.log` 导出日志。
电脑端 sideload 的进度和返回值表示传输会话结束，具体安装结果需查看 Recovery。
Windows Platform Tools 37.0.1 的 `adb reconnect` 在本机出现过移除设备后不再扫描的情况，
可运行 `adb kill-server`、`adb start-server` 重新扫描。

## 默认访问信息

- **SSH**：`ssh root@172.16.42.1`（默认密码 `recovery`；在 `overlay/root/.ssh/authorized_keys` 填入公钥后自动切换为仅公钥登录，且不再提供明文 telnet 回退）
- **串口**：`ttyGS0`（Windows 上通常枚举为 `COM6`）
