# Silex OS 卡刷包格式规范 (v1.0)

本规范定义适用于 **Redmi 9A (`dandelion`)** 的 Silex OS 通用卡刷包格式，实现 **TWRP** 与 **Silex Linux Recovery (`silex-flash`)** 双兼容，且不修改原厂 GPT 分区表。

---

## 1. 封装格式

- **文件扩展名**：`.zip`（推荐命名：`silex-os-dandelion-<version>-<type>.zip`）
- **压缩方式**：外层 `.zip` **必须使用 Store 仅存储模式（`zip -0`）**，避免对已经 `zstd` 压缩的 `.sqsh` 做无意义的二次压缩，同时大幅降低手机端解压内存占用。

## 2. 包内目录结构

```text
silex-os-dandelion-v1.0-full.zip
├── META-INF/
│   └── com/google/android/
│       ├── update-binary        # 纯 POSIX sh 刷机脚本（TWRP 与 Silex Recovery 通用入口）
│       └── updater-script       # 占位文件（# dummy）
├── manifest.env                 # 元数据与 SHA256 校验清单（POSIX sh 变量格式）
├── boot.img                     # 可选：64 MiB AVB 签名启动镜像（含内核 + DTB + initramfs）
├── rootfs.sqsh                  # 可选：只读系统底座（zstd SquashFS，<= 2.5 GiB）
├── modules.sqsh                 # 可选：独立内核模块（zstd SquashFS）
└── firmware.sqsh                # 可选：独立硬件固件（zstd SquashFS）
```

## 3. `manifest.env` 字段定义

```sh
DEVICE="dandelion"
PACK_TYPE="full"          # full | base | kernel | wipe
VERSION="0.1.0"
SHA256_BOOT="..."         # 存在 boot.img 时必填
SHA256_ROOTFS="..."       # 存在 rootfs.sqsh 时必填
SHA256_MODULES="..."      # 存在 modules.sqsh 时必填
SHA256_FIRMWARE="..."     # 存在 firmware.sqsh 时必填
```

### 四种包类型（`PACK_TYPE`）
| 类型 | 包含文件 | 行为 |
|---|---|---|
| `full` | `boot.img` + `rootfs.sqsh` + `modules.sqsh` + `firmware.sqsh` | 首次安装/完整刷入：若 `super` 非 `ext4` 则格式化，写入全部 `.sqsh`，创建 `2 GiB swapfile`，初始化 `userdata/overlay/{upper,work}`（不删 `/home`/`/root`），最后刷 `boot.img` |
| `base` | `rootfs.sqsh` | 仅原子更新只读系统底座，保留用户数据与可写层 |
| `kernel` | `boot.img` + `modules.sqsh`（+ 可选 `firmware.sqsh`） | 仅更新内核、模块与固件 |
| `wipe` | 无镜像载荷 | 仅清空 `userdata/overlay/{upper,work}`（恢复出厂设置，保留 `super` 底座与 `/home`） |

## 4. 刷写安全与实机硬性要求

1. **`boot.img` 必须带 64 MiB AVB Hash Footer**：
   - Redmi 9A 的 LK 即使解锁 Bootloader 也会拒载无 AVB Footer 的 `boot.img`（`--partition_name boot --partition_size 67108864`）。
   - `boot.img` 必须使用 `SKIP_RECOVERY_DTBO=1`（`recovery_dtbo=0`）。
2. **内核 `uname -r` 与 `modules.sqsh` 严格对齐**：
   - `modules.sqsh` 顶层目录名（如 `7.1.0-mt6765`）必须与 `boot.img` 内核的 `uname -r` 完全一致（编内核时注意 `LOCALVERSION=` 防止多出 `+` 号导致 `pvrsrvkm.ko` 等模块加载失败）。
3. **BusyBox `unzip -l` 兼容铁律**：
   - 判断 zip 内是否存在某文件时，**严禁**依赖 `unzip -l "$ZIP" "$f"` 的退出码（BusyBox 永远返回 `0`），必须写成：
     ```sh
     unzip -l "$ZIPFILE" "$f" 2>/dev/null | grep -qF "$f"
     ```
4. **原子替换与刷写顺序**：
   - 所有 `.sqsh` 先流式写入 `*.sqsh.new` 并校验 SHA256，校验通过后再 `mv -f` 覆盖旧文件。
   - `boot.img` 永远在所有分区和校验全部完成后**最后一步**刷写。
5. **系统看门狗要求**：
   - `rootfs.sqsh` 内必须配置 `RuntimeWatchdogSec=15s`（`/etc/systemd/system.conf.d/`），防止 `mtk-wdt` 31 秒硬件超时复位。

## 5. 打包与刷入命令

- **PC/WSL 打包**：
  ```bash
  bash scripts/flash-zip/mk-silex-zip.sh dist/silex-os-dandelion-v1.0.zip full 1.0 \
      boot.img rootfs.sqsh modules.sqsh firmware.sqsh
  ```
- **Silex Recovery 刷入**：
  ```sh
  silex-flash /mnt/sd/silex-os-dandelion-v1.0.zip
  ```
- **TWRP 刷入**：直接在 TWRP Install 中选择该 `.zip` 即可。
