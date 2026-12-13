# 新 UI 开发版交付

此文为旧开发镜像交付快照。最新 0.2.0 候选见 [RELEASE-0.2.0.md](RELEASE-0.2.0.md)，
不要将下面的旧镜像摘要或运行时版本标识当成 0.2.0。

日期：2026-12-13。适用设备：Redmi 9A / dandelion，A-only。
这是基于 v0.1.3 的开发镜像，运行时版本标识仍为 0.1.3；未创建新标签或 GitHub Release。

## 当前产物

- 镜像：`dist/ui-idle-development/recovery.img`，67,108,864 字节。
- SHA256：`bb5096b039ebca3df13089c9d9e8c26ef3f52644151bbee17bf534c92cd932a2`。
- 校验文件：同目录 `recovery.img.sha256`。
- 验证摘要：同目录 `validation-record.json`。
- 完整范围及覆盖情况：[UI-ACCEPTANCE.md](UI-ACCEPTANCE.md)。

使用已解锁设备的 Fastboot 更新 Recovery：

```text
fastboot flash recovery recovery.img
fastboot reboot recovery
```

当前手机已经刷入这个镜像，无需因本次文档和测试补充重复刷写。
已保留 v0.1.3 原镜像和刷 UI 前的 TWRP 本地备份；回退前核对对应备份的 SHA256。

## 已有的实机证据

- Home、Files、终端、分区工具、Busy、包确认及按键降级；Files 可只读访问主 Android。
- 输入解绑/重绑、同坐标首触、手动息屏、电源键及双击唤醒；用户确认实际触控和背光正常。
- 原始 crDroid 12.10 从 UI 标准 sideload 全新安装，格式化 userdata，约 975 秒完成。
  各分区回读和 Recovery 保留校验通过；428 个 Busy 样本未见协议错误。
- 用户确认开机，ADB 读得开机完成、Android 16、开机动画停止。
- System、Recovery、Bootloader 有实机记录；用户确认 Power Off 已关机。
- 关键保护目标只读标志及容量已归档；200 条四路并发 shell 后 PID/FD 稳定、RSS 增长在测试阈值内。
  这是短时资源回归，不能称为长时间稳定性认证。
- 原生 UI/协议 sanitizer、ADB、电源等主机测试；格式化失败及 boot/super 半写后的模拟重试。
- full/base/kernel/wipe 四类 Silex 包通过元数据、哈希和良性安装器调用回归。
  这些测试负载不会刷真实系统，不替代全部真实 Silex OS 包的逐项安装。

## 使用边界

- 保留现有 Android 完整 BLOCK OTA 支持；不支持增量 OTA、payload.bin、通用 Edify、Fastbootd。
- Android userdata 解密和 EROFS 主系统挂载尚不支持。挂载成功不代表已解密。
- raw IMG 仅开放显式选择 boot，要求 64 MiB、支持的 Android header 和 AVB payload 摘要。
  不验证发布者信任；Recovery 自更新不在该入口开放。
- 独立 boot IMG 实机回写由用户明确跳过，不列为本轮通过项。
- root shell 和 Silex 包安装脚本是高权限维护入口，互斥及白名单用于防误操作。

## 仍保留的验收项

用户明确将干净 Windows、物理 USB 拔插等外部测试留待后续。
完整本地 Android 写入、所有真实 Silex OS 负载、小时级资源趋势以及更广的失败注入
仍未全部覆盖。不能把本开发版描述成已经通过完整发布认证。

本轮未再改变产品功能和已测镜像，只补充测试、证据及交付说明。
后续正式发布继续沿用 0.1.x 序列，并在确定版本及发布范围后处理提交、标签和 Release。
