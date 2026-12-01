# Silex Linux Recovery

Redmi 9A (`dandelion` / MT6762G, A-only) 的原生 Linux 救砖 Recovery，基于 **主线 Linux 7.1 (`mt6765+`)** 与 **Alpine Linux 3.24.4** 最小救援 rootfs 构建，面向手机 Linux（Ubuntu / Alpine / postmarketOS）日常维护与救砖。

## 当前版本：`v0.1.0-alpha` (Pre-release)

### 主要功能
- **主线 7.1 精简内核**：8 核 SMP、硬件看门狗（`mtk-wdt`）、`pstore/ramoops` 崩溃日志持久化；已关闭未使用的 DRM/GPU、音频、摄像头、WiFi/BT、MT6370 等驱动与 DTB 节点。
- **原生图形界面（`silex-ui`）**：
  - 基于 `simplefb`（`/dev/fb0`）与 Terminus `16x32` 点阵字体。
  - 支持 `fts_ts` 触控与 `mt6779-keypad` / `mtk-pmic-keys` 物理按键。
  - 顶栏显示实时时间（`HH:MM:SS`，`CST-8`）与 `adc-battery` 电量百分比。
  - 60 秒无操作自动息屏并通过 `/dev/gpiochip0`（GPIO 154）关闭背光，触控或按键唤醒。
  - 内置 PTY 终端（iOS 布局 + PC 扩展行软键盘，支持退格与 CSI 光标控制）及背景暗化重启弹窗。
- **USB 维护通道（`NCM + ACM`）**：
  - USB 网卡（`usb0`）：`172.16.42.1/24`，`dropbear` SSH 监听 `22` 端口。
  - USB 串口（`ttyGS0`）：插线即可获取 root shell。
- **分区保护与救砖工具箱**：
  - 自动生成全部 43 个 `/dev/disk/by-partlabel/*` 符号链接并识别 microSD（`mmcblk1p1`）。
  - 开机自动清理 `para` BCB 标志防止重启死循环，并将 `preloader`/`lk`/`nvram`/`nvdata`/`persist` 等 17 个关键底层分区设为只读（`blockdev --setro`）。
  - 集成 `e2fsprogs`、`f2fs-tools`、`parted`、`gdisk`、`dmsetup`/`lvm2`、`zstd`、`rsync`、`tar`、`dd`，并提供 `tools`（别名 `help`/`?`）、`recovery-chroot`、`recovery-pstore`、`recovery-ums`。

### 已知问题
- UI 重启菜单中的 **`Bootloader`** 与 **`Power Off`** 目前仍会重启进入主系统（待后续版本修复；如需进 Fastboot 可通过 SSH/串口向 `/dev/disk/by-partlabel/para` 写入 `bootonce-bootloader` 后执行 `reboot -f`，或使用物理按键组合）。

## 仓库结构

- `src/` - 原生 C 源码（`silex-ui.c`、`font_ter16x32.h`、`silex-adbd.c`）
- `kernel/configs/recovery-7.1.config` - 精简后的 7.1 Recovery 内核配置
- `kernel/dts/dandelion-recovery.dts` - Recovery 专用设备树源码（基于 `silex-linux-dandelion` 稳定 DTB 派生，保留 `simplefb` 并禁用未使用外设）
- `overlay/` - initramfs 覆盖层（`/etc/init.d/rcS`、`silex-ui`、触控固件、救援脚本）
- `rootfs-alpine/` - Alpine 3.24.4 最小救援 rootfs（含 `e2fsprogs`/`f2fs-tools`/`parted`/`gdisk`/`lvm2`/`zstd`/`rsync`）
- `scripts/` - 构建、打包（`pack_boot_mainline.py`）与 AVB 签名脚本（`avbtool.py`）
- `docs/BUILD.md` - 完整构建与刷入说明

## 快速刷入

从 [Releases](https://github.com/plmzaq2112/silex-linux-recovery/releases) 下载 `recovery.img`：

```bash
fastboot flash recovery recovery.img
fastboot reboot recovery
```

## 默认访问信息

- **SSH**：`ssh root@172.16.42.1`（默认密码 `recovery`，建议通过 `overlay/root/.ssh/authorized_keys` 替换为公钥）
- **串口**：`ttyGS0`（Windows 上通常枚举为 `COM6`）
