# silex-linux-recovery

Redmi 9A (dandelion / MT6762G) 的专用 recovery 工作区，目标系统为 `silex-linux-dandelion`。

## 当前内容

- `rootfs-alpine/` — Alpine 3.24.4 最小救援 rootfs。
  - 来源：`C:\Users\31806\Documents\AI_Project\Redmi_9A\silex-linux-dandelion\archive\wsl-archive\rootfs-alpine`
  - 复制方式：WSL `cp -a`（保留 symlink）
  - 验证：334 symlink / 87 regular files / 469 total entries（`find`）

- `kernel/` — 内核配置/补丁与源码引用。
  - `kernel/linux` — **symlink** -> `/home/a12bbb/AI_Project/Redmi_9A/silex-linux-dandelion/kernel/linux`
    - Linux 7.1.0 (`VERSION=7 PATCHLEVEL=1 SUBLEVEL=0`)
    - git: `bfea4e25f`，origin `https://github.com/evilMyQueen/linux-mt6765.git`
    - 体积约 5.8G（未复制，避免重复）
  - `kernel/configs/` — 复制自 dandelion（含 `dandelion-7.1.config`）
  - `kernel/patches/` — 复制自 dandelion
  - `kernel/dts/` — 复制自 dandelion
  - `kernel/modules/` — 复制自 dandelion

## 构建

见 `docs/BUILD.md`。构建脚本：`scripts/build-recovery.sh`（WSL/Linux）。产物输出到 `dist/`。

## 说明

- 内核构建应在 WSL/Linux 环境进行；`kernel/linux` 为 WSL 路径 symlink，在 Windows 侧不可直接作为普通目录使用。
- 默认 recovery 登录：`root / recovery`，USB 网络 `172.16.42.1`，详见 `docs/BUILD.md`。
- 本工作区初始由已确认的 dandelion 资产整理而来，后续结构按 recovery 目标调整。
