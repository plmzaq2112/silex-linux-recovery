# Silex Recovery 0.2.0

目标设备：Redmi 9A / dandelion，MT6762G，A-only。沿用 Pre-release 惯例。
镜像与校验文件见 [v0.2.0 Pre-release](https://github.com/plmzaq2112/silex-linux-recovery/releases/tag/v0.2.0)。

## 更新

- 新的原生界面与 Inter 操作字体；Home、Files、Terminal、Reboot、Busy 和受控分区工具。
- Files 的 Android 主系统只读访问、文本/属性/SHA256、普通文件删除与日志导出。
- 本地 ZIP、标准 sideload 的实时阶段/分区字节进度、任务互斥、预检后最终写入确认。
- 触控失效后的按键降级、解绑重绑和首触坐标同步；GPIO 息屏、电源键/双击唤醒。
- 活动 Busy 只自动降亮，手动息屏保留后台任务；任务完成后恢复普通空闲策略。
- MUSB DMA 释放和 FT8006S 驱动解绑资源清理。
- ADB 半包增量接收与停滞超时恢复，避免主循环、断线处理和子进程回收永久阻塞。

## 验证与边界

原始 crDroid 12.10 已通过标准 sideload 和本地 ZIP 全新安装、格式化、分区回读及 Recovery 保留校验。
对应安装约 975 秒和 574 秒；本地时间不包含约 148 秒上传及文件 SHA，且本轮扩大了临时 RAM 盘。
sideload 安装后用户及 Android ADB 确认正常启动。Power Off、触控和两种背光唤醒已有用户确认。

大体积 ZIP 本地驻留 RAM 时还须给 vendor 预检缓冲留空间；空间不足会在写盘前拒绝。
本机本地验收将 /tmp 从默认约 2 GB 临时调至 2.5 GiB，未修改磁盘分区。
无需保存完整 ZIP 的 sideload 不要求这项临时扩容，也不依赖 SD 卡或可挂载 userdata。

不支持 Android userdata 解密、增量 OTA、payload.bin、通用 Edify、Fastbootd、EROFS 主系统挂载。
boot IMG 需显式选择目标、64 MiB 支持的 Android 布局和 AVB payload 摘要；不认证发布者。
独立 boot IMG 实机回写由用户明确跳过，不列为本轮通过项。
Silex full/base/kernel/wipe 有元数据、哈希和良性安装器调用回归，不宣称四类真实系统负载逐项重刷。
外部干净 Windows、物理 USB 拔插按用户要求留待后续；不宣称跨主机或长期稳定性认证。

## 发布产物

本地产物：`dist/v0.2.0/recovery.img` 及同目录 `.sha256`、`build-info.json`、用户空间与源码校验表。
镜像大小 67,108,864 字节，SHA256：
`6a80e685c7ec42c59d143eb14b26fcc513e547636f1da9014b7baf350932d574`。
已仅刷入 Recovery 并回读完整哈希一致，运行时版本为 0.2.0。
65 项 Python 主机测试及原生 sanitizer 回归通过。
实机受控半包头、半包体分别约 7.9/8.6 秒恢复 ADB，UI PID 保持；16 MiB 往返哈希、
输出分离和退出码、空闲连接保持、200 条四路并发与 PID/FD/RSS 检查通过。
这是当前设备上的验证，不替代已声明留待后续的外部测试。
构建步骤见 [BUILD.md](BUILD.md)，细项见 [UI-ACCEPTANCE.md](UI-ACCEPTANCE.md)。
仅刷 Recovery；Android ROM 刷写中的 recovery.img 仍跳过。使用前核对设备、备份和镜像 SHA256。
