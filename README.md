# silex-linux-recovery

Redmi 9A (dandelion / MT6762G, A-only) 的 recovery 工作区。目标：基于 TWRP 4.19 内核可观测基线，推进 7.1 mainline kernel + Alpine 3.24.4 minimal rescue ramdisk 的可启动 recovery。

## 当前状态（2026-11-29）

- **4.19 可观测基线（可用）**：`dist/recovery-twrpkernel-ourd-fblog.img`  
  SHA256 `4865145bfa84ea150ec55377a5a5bbc9acda799ae30052571e3b44083c7f39b2`  
  TWRP 4.19 kernel + Alpine ramdisk + keep TWRP dtbo。fbcon-log + COM6(ttyGS0 ACM) 已验证。
- **7.1 最佳可观测进度（未完成）**：`dist/recovery-7.1-twrpdtb-gicfix-spifix-ipv6off.img`  
  SHA256 `cf004bcb991a284cd7c02dd336aebe73a52494f76d34a3044b6b0f984d4c9b5e`  
  可进入内核并输出 simplefb 日志，到 `random: crng init done` (~12s) 后 SMP 跨核死锁（`crng_set_ready -> kick_all_cpus_sync -> smp_call_function_many`），无用户态/COM6。详见 `notes/7.1-recovery-investigation.md`、`knowledge/failures.md`。

## 目录

- `rootfs-alpine/` - Alpine 3.24.4 最小救援 rootfs（来源：`silex-linux-dandelion/archive/wsl-archive/rootfs-alpine`，WSL `cp -a` 保留 symlink）。
- `kernel/` - 内核配置/补丁/DTS/模块引用。
  - `kernel/linux` - **symlink** -> `/home/a12bbb/AI_Project/Redmi_9A/silex-linux-dandelion/kernel/linux`（Linux 7.1.0, `bfea4e25f`，WSL 路径）。
  - `kernel/configs/recovery-7.1.config` - 7.1 recovery 配置（注意：WSL 构建缓存曾临时关闭 IPv6，发布前需同步）。
  - `kernel/dts/` - DTB 实验文件（r96/twrp-base 派生）。
- `overlay/` - ramdisk overlay（init/rcS/fbcon-log 等）。
- `scripts/` - 构建、打包、AVB、诊断脚本。
- `dist/` - 构建产物（bootimg、initramfs、dtb、日志）。
- `notes/` - 调查记录。
- `knowledge/failures.md` - 失败实验记录。
- `docs/BUILD.md` - 构建说明。

## 构建

在 WSL/Linux 环境执行，见 `docs/BUILD.md`。构建脚本：`scripts/build-recovery.sh`。产物输出到 `dist/`。

## 默认 recovery 访问信息（用户态启动后）

- USB 网络 (NCM+ACM gadget): host DHCP from `172.16.42.1`, SSH `172.16.42.1:22`
- Serial: `ttyGS0` (COM6 on Windows host, 取决于 gadget 枚举)
- 默认凭据：`root / recovery`（真实使用请改密码或用 SSH key）
- SSH keys: `overlay/root/.ssh/authorized_keys`

## 安全/边界

- 刷机、分区写入、Bootloader 操作需要人工显式批准。
- `fastboot boot` 当前用户环境不可用；常规流程为 flash recovery 后进入 recovery 模式。
- 不在仓库中写入凭据/密钥（测试签名 key 仅用于 AVB testkey）。
