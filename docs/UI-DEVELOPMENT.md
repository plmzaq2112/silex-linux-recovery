# 新 UI 开发记录

基于 v0.1.3 开发，现按用户指定发布 0.2.0。本记录保留旧开发镜像与测试的历史；当前发布范围见 RELEASE-0.2.0.md。

## 0.2.0 最终候选

- 运行时版本已更新为 0.2.0；候选 `dist/v0.2.0/recovery.img`，64 MiB，SHA256
  `6a80e685c7ec42c59d143eb14b26fcc513e547636f1da9014b7baf350932d574`。
  内核与 UI 二进制沿用已验证版本，加入 ADB 增量接收/半包超时恢复。
- 65 项 Python 主机回归通过；原生 UI/ADB 的 sanitizer、协议与电源测试保留。
- 新候选已实机刷入并完整回读一致。受控半包头/半包体分别约 7.9/8.6 秒恢复 ADB，
  UI PID 保持；16 MiB 往返 SHA、输出分离、退出码、空闲连接保持与 200 条四路并发通过。
  数据在 `dist/v0.2.0/device-adb-final.json` 与 `device-final-audit.json`。
- 本地原始 ZIP 安装任务 `266afb31fe114c2b801550fb0a7528a1` 已成功，安装约 574 秒；
  上传约 148 秒与文件 SHA 不含在内。本轮为同时容纳 ZIP/vendor 缓冲，检查物理内存后
  临时将 /tmp 上限调至 2.5 GiB；需要同样空间条件才可复现此 RAM 本地路径。
- 旧版 ADB 观测在该安装尾部超时；串口和恢复 ADB 后复核最终 SUCCEEDED、boot 回读及
  Recovery 哈希一致。该次资源观测中断不标为完整通过。新增半包修复的实机恢复验证见上。
- 用户要求跳过外部测试和独立 boot IMG 真回写。支持范围与其余边界见 RELEASE-0.2.0.md。

## 2026-12-13 Busy 息屏策略与开发镜像

- 活动 Busy 页仅自动降亮，手动息屏继续保留；页面直接说明策略。
  任务结束后重新计算 60 秒空闲时间，再自动息屏。
- `tests/device_busy_idle.py` 实机等待 sideload 超过 70 秒，无输入保活，
  任务与 UI 持续运行、framebuffer 保持非黑；取消后自动息屏，电源键唤醒同一 UI 进程。
  结果保存在 `dist/ui-protocol-development/device-busy-idle-result.json`。
- 用户确认手指触控、实际背光的电源键与双击唤醒均正常。
- 当前持久镜像为 `dist/ui-idle-development/recovery.img`，64 MiB，SHA256：
  `bb5096b039ebca3df13089c9d9e8c26ef3f52644151bbee17bf534c92cd932a2`。
  已经 Fastboot 写入并在 Recovery 回读完整哈希一致。
  UI SHA256 `f1a654aa6cd54a05168209bd3752cc6b4f32c3ea3796102c7e29deca3ee3b762`；
  内核仍为 #12，SHA256 `bb5c7c177485caa3833bd5019aec876e6ba1af461594d609669bb4003b2ed35d`。
- 已获用户明确授权，以原始 crDroid 12.10 ZIP 执行新 UI 全新安装并格式化 userdata。
  安装测试及阶段记录在 `dist/ui-idle-development/ui-install-*`，结果需与启动验证分开验收。
- 原始 ZIP SHA256 `08abe5f7150443a3afc51a977328e4d2ecb24006b3ec3cf2b59c32b3cb54a59e`，
  大小 1,455,387,662 字节。新 UI 选择清空 userdata，预检后在 Busy 最终确认，
  sideload 安装任务 `3bf3a47227634b9ab0061a6cbfa9593c` 完成，耗时约 975.0 秒。
  分区回读、F2FS 格式化、boot 最后写入及 Recovery 完整哈希均通过；电脑 sideload 退出码 0。
  写入期间另一 SHA256 任务被互斥锁拒绝，原任务身份保持不变。
- 首轮验收脚本错误地要求 `result_kind=install`，实际入口的正确值为 `sideload`。
  已修正断言，并对同一安装的设备结果、后端结果、传输退出码及实时 Recovery 哈希独立复核；
  未为修正测试脚本而重复刷机。复核结果为 `ui-install-verified.json`。
- 新安装的 crDroid 五个逻辑分区均通过 `system-mount` 以只读 ext4/noload 挂载，
  `system/system/build.prop` 的 `ro.build.version.release=16`；随后全部卸载并移除映射。
  这证明已安装文件的只读访问，不代表 Android 已完成启动。
- 随后通过新 UI 的 Reboot > System 正常重启，用户确认“开机了”。
  启动结果独立保存在 `dist/ui-idle-development/android-boot-result.json`；
  未宣称已读取运行中 Android 的属性。用户明确跳过独立 boot IMG 回写验收，该步骤未执行。
  本轮安装与开机验收收尾，完整发布清单中的其他未覆盖项仍见 UI-ACCEPTANCE.md。

## 2026-12-13 任务分区一致性补充

- 原生 UI 将 `partition` 纳入权威 JSON 与投影的交叉校验，拒绝身份和计数有效但分区不同的记录。
- 主机任务系列 23 项测试通过；原生协议和完整 UI 的 ASAN/UBSAN 检查通过。
- ARM64 测试程序 `dist/ui-protocol-development/silex-ui-partition-audit` 已在实机内存中替换并核对 SHA256：
  `a7de61a652ae5062ebcd3a82a7d05e4f8db72c39f2335fc0a51f4464844ab598`。
  实机通过 9 类坏投影（含错误分区）、重复拒绝及有效状态恢复测试。
- 此次没有重打包或刷写 Recovery；持久镜像仍为下文记录的 97d9 开发镜像。
  测试脚本新增 `--ui-binary`，允许明确指定被测二进制，避免误用旧构建。

## 当前实现

- 原生 C 软件 framebuffer 绘制，保留 simplefb 和 PTY 终端；内核增量修复 MUSB DMA 与触控资源释放。
- Inter 抗锯齿 ASCII 操作标签、深色首页、CPU/内存卡片、分区容量、实际 ADB 状态。
- Files 目录分页、上级目录、快捷位置、只读文本查看和 SHA256。
- 文件属性包含类型、大小、权限、属主、只读状态和修改时间。临时与挂载存储中的
  普通文件可二次确认删除，删除前核对设备号、inode、大小和纳秒修改时间。
- Files 的 Android 入口读取主系统 liblp 元数据，校验校验和及范围后，建立只读
  dm-linear 映射，以 ro/noload 挂载 system、vendor、product、odm、system_ext。
  Data 入口访问 `/mnt/data`。挂载后的 Android 根目录为 `/mnt/android`，支持卸载。
- ZIP 包信息与预检、Android data/super 选项、安装二次确认。
- 包摘要绑定当前任务及文件身份，显示设备、类型、版本、目标、数据语义和预检状态。
  UI 安装完成预检后等待明确写入确认，Android 保留预检暂存内容，不重新跑一遍预检。
- sideload 选项和等待入口，沿用按需读取电脑 ZIP 的协议。
- Busy 后台任务、阶段、不定进度、实时日志、结果、日志导出。
- Android 预检解码、写入和回读分别报告当前分区实际处理字节，未知总量时仍用阶段指示。
  进度事件经过字段与范围验证，UI 与 CLI 日志显示可读文本。
- 文件属性页可导出 32 MiB 内普通文件到 /tmp，支持 pstore；源身份变化、FIFO、符号链接和超限被拒绝。
- 首页显示真实挂载模式，分区及文件操作按能力显示禁用态。
- 预检结果、写入回读验证与 Android 开机验证分别记录，--check 不标记安装成功。
- 等待电脑及预检阶段的取消请求，在安装器进入写入前的检查点处理。
- UI、Android CLI、sideload、Silex CLI 通过共同 operation 锁协调。
- UI 与 ADB 电源入口同时核对 operation 锁和原有 Android 安装锁。
- 原子 JSON 状态及非可执行文本投影，任务 ID 和进程启动时间校验。
- UI 校验任务投影的协议版本，未知版本进入错误状态。
- 分区抽屉显示实际块设备、容量、文件系统、挂载点、访问模式和用户媒体加密策略。
  userdata 与文件系统形式的 super 可按需 RO/RW 挂载、卸载、检查和修复。
  Android super 使用原有逻辑分区只读入口；cache 裸日志写入期间不提供文件系统操作。
- 终端支持历史滚动、回到实时输出、左右/Home/End，KEY-ONLY 下可以选择软键盘按键。
  键盘切换时调整 PTY 尺寸并修正光标位置，历史浏览不改变写入缓冲。
- UI 与 ADB 电源入口共同卸载 /mnt 下的挂载，忙碌时拒绝重启。
  BCB 只更新命令与状态共 64 字节，写后同步并回读，其余区域保留。
- 音量键选择、电源键确认，音量组合返回首页，独立的手动息屏入口。
- 输入断开后释放事件设备并重新探测，音量组合键要求 250ms 内按下。
- 30 秒软件降暗，60 秒关闭背光，电源或双击唤醒，350ms 防误触。
- 不再调用 FBIOBLANK。GPIO 背光仍需实机验证，软件降暗不等于硬件亮度调节。

## 状态与日志

`/run/silex-task/current.json` 为任务记录，`current.env` 为 UI 的投影。
`current.log` 限制在约 4 MiB，超限丢弃旧输出并标记。
导出按钮将日志快照写入 `/tmp/silex-logs/<task-id>.log` 并显示 adb pull 命令。
这些位置都是易失存储，需要在重启前拉取。

进度总量未知时只显示阶段和移动指示，不生成虚构百分比。
SUCCEEDED 表示对应检查或安装命令成功，不代表 Android 已经完成启动验证。
取消在预检边界生效，长块解压期间可能需要等待。
写入开始后不提供取消按钮，Silex root 脚本执行期间也不提供取消。

## 验证边界

已添加元数据异常、任务互斥、继承身份、失败记录、渲染 stride、按键确认、
选项变更取消确认和双击唤醒测试。构建命令见 [BUILD.md](BUILD.md)。

2026-12-12 已完整备份原有 TWRP 并核对 SHA256，随后仅刷写 Recovery 分区。
新 UI 正常启动，刷后 Recovery 哈希一致，用户确认亮屏和 Files 触控正常。
当前 AOSPA 的五个 ext4 逻辑分区已只读挂载并读取目录，userdata 为可挂载 F2FS。
此结果不代表已支持其他 ROM 的 userdata 解密。当前内核未启用 EROFS，
遇到 EROFS 会报告不支持并拒绝挂载，需要独立补齐内核后验证。

待继续完成和验收

- 目标手机上的字体尺寸、触控坐标、屏幕唤醒和 GPIO 背光。
- 新 UI 下完整 ROM 安装流程的额外验收，当前仅做不写 Android 分区的回归。
- IMG 仅开放 boot，已覆盖离机写入与实机只读/取消路径；真实 boot 写入与启动验收尚待安排。
- 事件溢出恢复已补充；真实解绑/重绑和 KEY-ONLY 页面操作通过，手指触控与实际背光反馈待确认。

本开发镜像仍属于新 UI 的中间产物，不能据此宣布方案全部完成或正式发布。

当前已刷入手机的开发镜像为 `dist/ui-protocol-development/recovery.img`，大小 67,108,864 字节。
SHA256 为 `97d9cf2e0af15ecb01e0437494e544866a313c32fdb105d75db2ae9f938a5a5a`，
重启后读取 Recovery 分区的哈希一致。镜像显示的版本来源仍为 v0.1.3 基线，未创建新发布标签。
原 TWRP 备份为 `dist/ui-development/recovery-before-ui.img`，SHA256 为
`417269c074546ed0059e6d135695cd6f0ecbfcefe841fbaca99c10ad9d1bd436`。

## 已完成的无刷机实机回归

`tests/device_ui_tasks.py` 已通过 SHA256、错误 ZIP 预检、UI 重启保留等待任务、
并发任务拒绝、活动任务期间 ADB reboot 拒绝、等待取消、错误包 sideload、
失败后启动新任务。测试包不受支持，预检失败，不执行 Android 分区写入。

`tests/device_ui_screen.py` 已通过手动息屏、息屏期间 ADB 可用且 UI PID 不变、
电源键唤醒、单击不唤醒、双击唤醒。实测同一进程注入双击间隔约 187ms。
输入诊断可以通过 `/run/silex-ui-trace-input` 开关启用，仅写 `/tmp/ui-input.log`。

COM6 串口和 ADB 同时回显命令通过。Files 的 Unmount OS 按钮成功执行后台任务，
卸载全部 Android 挂载点并删除五个只读映射。
主系统分区挂载与卸载不修改文件系统，ext4 使用 noload 禁止日志回放。
只读映射存在时，安装器的 super 独占打开会得到 EBUSY，已实机验证。
安装入口会明确要求先在 Files 卸载 OS，避免主系统文件仍在使用时开始安装。

## 本轮补齐的回归

- Python 44 项测试通过，C UI 使用 AddressSanitizer/UndefinedBehaviorSanitizer 检查。
- 分区挂载：userdata 切到 RO 后，RW 重挂与离线 fsck 被拒绝，测试结束恢复原 RW 模式。
- F2FS：手机上创建 /tmp 镜像，dry-run 检查前后 SHA256 相同。
- ext4：主机临时镜像的只读检查前后逐字节相同。
- 文件：属性页核对真实 stat，双次确认删除 /tmp 专用测试文件。主系统文件未删除。
- 包确认：专用 Silex 自测 ZIP 只写 /tmp 标记。预检后取消不会执行脚本，
  正确确认后才执行。该测试不刷写 Android 分区，也不运行真实 wipe 脚本。
- 终端：实机软键盘 echo 正常，PTY 显隐尺寸为 29/44 行；离机测试验证箭头、Ctrl-C、
  KEY-ONLY 字符输入、历史缓冲与光标调整。
- 电源：真实占用 userdata 的进程阻止 ADB 重启，释放后 ADB 和 UI 均成功重启到 Recovery。
  三次启动间比较 BCB 第 64..2047 字节 SHA256，一致。
- 格式化准备：确认写入后，按设备号卸载 userdata 的所有挂载与别名，再申请独占访问。
  OTA ZIP 在 userdata 上时提前拒绝卸载。实机仅执行卸载准备并恢复，UUID 未变，未格式化。
- 刷新：720x1600、stride 2944 的手机上，首页 10 次刷新实际写 965,632 字节，
  整屏方案应写 47,104,000 字节，减少 97.95%，平均绘制约 18.943ms。
  这是首页周期刷新测量，不代表连续动画帧率。

绘制统计位于 `/run/silex-ui-render.env`，包含 UI PID、帧数、累计字节和绘制用时，
以及当前页面、输入/触控设备数量和按键焦点。每次实际绘制后原子更新，息屏期间不刷新。
可用 `tests/device_ui_perf.py` 复测。

本机 Recovery 当前 RTC 系统时间落在 2086 年，属性页显示与实际 stat 一致。
任务间隔、确认等待和性能测量均使用单调时钟；RTC 校时与驱动转换仍需独立排查。

## 原始 ROM 与 pstore 导出验收

`device_rom_check.py` 通过标准 adb sideload 对原始 crDroid 12.10 ZIP 执行
`--check --format-data`。format-data 在此次只读检查中只选择全新安装验证规则，
没有进入安装、卸载 userdata 或 mkfs 分支。预检约 401.43 秒完成。
vendor、system、product、system_ext 的字节计数均与声明长度一致。
结果、历史状态及主机/手机日志位于 `dist/ui-development/rom-check-*`。

`device_file_export.py` 通过实际 Files 属性页导出手机 pstore 记录，拉取到电脑后
SHA256 与源文件一致。快照及记录位于 `dist/ui-development/pstore-export*`。
只读预检成功不替代完整写入与开机验收。

## 任务退出码与最新镜像复验

修复 UI 的 SIGCHLD 自动回收设置被安装后端继承的问题。任务入口和 fork 子进程
恢复默认处理，防止后端非零退出码被误当成成功。主机回归覆盖继承 SIG_IGN 的
启动器、非零退出码和 SIGINT 后先停止工作进程再释放任务锁。
`device_ui_failure.py` 已从真实 UI 启动不支持的 ZIP 只读预检，结果为 FAILED，
保留后端非零状态。`device_ui_confirmation.py` 的取消和确认流程重新通过。

Silex 旧式入口现在验证继承任务的有效性，执行脚本期间持有刷写锁，
异常退出会清理临时 installer；此改动不提供对 root 脚本的沙箱隔离。

最新开发镜像仅更新 recovery 分区，重启后的分区 SHA256 与上述值一致。
重启后再次只读挂载当前 Android 的 system、vendor、product、odm、system_ext，
成功读取 system/system/build.prop。当次验证保留只读映射供 Files 浏览；重启后由
Files 的 Android 入口按需重新建立，不在启动阶段自动挂载主系统。

## boot IMG 子阶段

Files 属性页新增 Raw boot IMG 入口。每次打开时目标均为 none；不从文件名推断目标。
当前设备白名单仅开放 boot（mmcblk0p33，64 MiB）。Recovery、super 和其他目标不可选。
源必须是规范化普通文件，并与属性页记录的设备号、inode、大小、mtime_ns 一致。
只接受原始 Android boot v0-v2 布局、完整 64 MiB 分区镜像和 AVB boot hash footer。
校验布局及元数据范围，验证 SHA256 载荷摘要；不宣称发布者签名或系统兼容性已认证。

写入沿用任务锁、刷写锁、设备身份检查、独占打开、流式写入、fsync 和完整回读；
比较 Recovery 前后哈希。UI 在预检后等待最终确认，写入阶段不提供取消按钮。
离机测试对临时磁盘实际写入，注入错误回读后拒绝成功并从原镜像重试。

`device_image_review.py` 已验证手机当前 boot 副本（v2）：默认 none 不启动任务，
显式选择 boot 后只读检查通过；写入入口等待最终确认，取消后 boot 与 Recovery
SHA256 均不变。预检与取消结果见 `dist/ui-development/image-review-result.json`。
此次没有写入真实 boot，不以此替代真正的写入/Android 启动验收。

## MUSB DMA 耗尽故障与修复

最新一次旧内核运行中发现 swiotlb 使用接近 32768 槽上限，USB 传输和 MMC 读盘阻塞。
ADB 随后失联，ACM 串口仍可获取诊断。串口 restart2 也停在设备关闭阶段，
经用户批准并手动进入 Fastboot 后，仅更新 Recovery。现场保存在
`dist/ui-development/dma-incident-serial.log`。

补丁 `0003-musb-release-request-dma-after-channel-stop.patch` 修复两个释放路径：
nuke 先释放端点 DMA 通道，giveback 随后仍须按请求映射状态解映射；
resume 队列失败时也必须解映射。新增测试直接提取实际内核 helper，验证通道已释放时
仍正确解映射，以及 PRE_MAPPED、重复回收、方向和无 DMA 情形。

新内核为 #11，Image.gz SHA256：
`b85a682fd00b435738388f1adf9ff8f0ee63165540d92e2fe57cdcc059520fa9`。
DTB 和原有 RTC 补丁保留。构建命令见 BUILD.md 的 --kernel 开发入口。

实机 `device_dma_stress.py` 通过 10 次 USB 重绑，每轮 16 MiB push 和 pull（合计 320 MiB），
每轮丢弃干净页缓存后读取 boot，哈希一致。DMA 使用量在全部 11 个采样点均为
4199/32768，未再出现 buffer is full，Recovery 哈希保持一致。结果与内核日志位于
`dist/ui-development/dma-stress-*`。此结果不等于物理拔插或干净 Windows 环境验收。

## 真实触控失效与恢复

真实解绑 `fts_ts` 的 `spi3.0` 后，UI 收到设备失效事件，关闭旧 evdev FD 并进入
KEY-ONLY；同一 UI PID 仍能通过按键打开 Files、Terminal、Storage、Reboot 和
sideload 选项，终端软键盘可用音量选择、电源确认输入 q。

首次恢复发现旧驱动没有释放 fwnode_gpiod_get_index 获取的 GPIO，重绑返回 EBUSY。
正常重启恢复触控后，新增补丁 `0004-ft8006s-release-resources-on-unbind.patch`：
GPIO 使用 devm 生命周期管理，获取失败立即回滚；移除前注销显示回调并取消工作，
取消固件延迟工作后再释放其内存，IRQ 停止后再释放总线缓冲，平衡 PM 并清空旧指针。

当前实际内核 #12，Image.gz SHA256：
`bb5c7c177485caa3833bd5019aec876e6ba1af461594d609669bb4003b2ed35d`。
保留 #11 的 MUSB 修复及原 DTB/RTC 补丁，仅刷写 Recovery。

`device_input_recovery.py` 完整复验通过，并追加 3 次快速重绑，覆盖固件延迟工作
尚未运行时的移除。全部过程 UI PID 不变，输入数量在 3/2/3 间变化，恢复后经实际
evdev 注入的触控点击打开 Files。结果及内核日志位于 `dist/ui-development/input-recovery-*`。
这是实际驱动生命周期测试；手指点击与实际背光仍需单独人工确认。

`device_input_task.py` 在等待 sideload 时解绑触控，确认原任务继续等待；通过按键
进入 Busy、取消指定等待任务后，状态转为 FAILED（取消），再恢复触控。结果位于
`dist/ui-development/input-task-result.json`。此处取消是预期结果，不表示刷写失败。

UI 新增 SYN_DROPPED 处理：清除未完成手势、音量组合键和双击候选，丢弃直到下一次
SYN_REPORT 的不完整事件，并重取当前 MT slot。原生 ASAN/UBSAN 回归覆盖该恢复边界。

内核在 timekeeping_init/clocksource_default_clock 的启动期 lockdep 提示仍存在，
#10、#11、#12 均有同一条 Invalid wait context。输入验收比较测试前后的新增错误，
此次没有新增 GPIO、BUG、WARNING 或 swiotlb 耗尽记录；未声称解决此基线提示。

## 任务协议与 Files 集成验收

本轮产物位于 `dist/ui-protocol-development/`，已仅刷入 Recovery。
旧的 dc3f7c... 镜像保留在 `dist/ui-development/`。版本仍沿用 0.1.3 基线，未发布。

新读取器拒绝重复/缺失字段、非法布尔值、数字溢出、截断和自相矛盾的成功记录，
保留最后有效记录，连续错误也不能让已经完成的同一 UUID 重新变成活动任务。
进程死亡（含 zombie）、PID 重用及状态丢失会按中断处理。日志导出核对前后 UUID，
成功后原子替换快照，失败不会覆盖旧快照。

JSON 增加 source_name/log_path 兼容别名及单调时钟的累计阶段耗时；长 UTF-8 错误
在 UI 投影中按字节有界裁剪，完整错误保留在 JSON。
54 项 Python 测试、独立 C 协议回归与真实 UI 读取器的 ASAN/UBSAN 检查均已通过。
后端继承和最终确认同样检查 JSON 类型与僵尸进程；自有任务不再因残留的继承环境
变量而忽略取消请求。
详细契约和测试范围见 TASK-PROTOCOL.md。

其内核仍为 #12。刷入后再次读取 Recovery 与 UI 哈希，分别与镜像及已验收二进制一致；
当前 UI 二进制 SHA256 为 `282193691746f8f8dbae6734e1c70a012b9555395105da41272110b100199dfc`。
重启后再次通过正常任务及仅写 /tmp 标记的包确认/取消测试。

Files 属性页现在按 lstat 设备号及最长挂载路径匹配 mountinfo，显示文件系统、
RO/RW、设备号、挂载点与源设备。识别嵌套/绑定挂载，处理空格及反斜线转义，
拒绝截断或越界数据。符号链接使用其自身所在的文件系统，不跟随目标查询只读状态。
挂载模式不明时禁用删除。实机 `device_file_mount_info.py` 通过：Android build.prop
显示 ext4/RO/实际 dm 设备，临时文件显示 tmpfs/RW；指向 Android 的 /tmp 链接仍显示
链接自身的 tmpfs，而非目标的 ext4。UI 值与内核 lstat 设备号匹配，截图已核对。

pstore 首页入口只在存在非空普通日志时出现，明确标注可能来自旧启动；新增按键焦点，
避免只有触控能到达此快捷入口。空文件和符号链接不会伪装成保存的故障记录。

新增保存日志入口已在无触控模式通过按键到达。最终 UI 再次通过真实触控解绑、
重绑及 3 次快速重绑；等待 sideload 时丢失触控仍可按键进入 Busy 并取消。
经用户明确授权，Files 导出一份 pstore 日志至本机项目，快照 SHA256 与源一致。
息屏期间 ADB/UI 进程保持，电源与双击唤醒的事件/framebuffer 测试再次通过。
这些结果不替代用户对手指操作和实际背光的确认。

## 冷启动旧投影缺陷及修复

实机故障注入发现：只靠最后有效缓存不能覆盖 UI 冷启动。将旧成功投影保留，
而权威 JSON 是另一个等待任务，再重启 UI，旧版本会错误显示旧成功。
因此增加有界 JSON 语法读取与关键字段核对：schema、UUID、PID/start、操作、阶段、
活动/进度/回读标志、进度及字节计数、结果类型必须与投影一致。读取上限 64 KiB，
嵌套上限 32；短暂发布先后差异重试最多 3 次，每次间隔 1ms，不接受不一致记录。
权威 JSON 存在但投影缺失时，冷启动也显示协议错误，避免展示旧结果或空闲状态。

`device_task_protocol.py` 实机通过 8 类投影故障、连续拒绝与有效状态恢复，以及
旧成功不能替换活动任务。`device_task_cold_state.py` 先复现缺陷，修复后对旧投影和
投影缺失两种冷启动均通过。指定等待任务均恢复后取消，没有请求 Android 写入。
C 读取器另经逐字节截断和 2048 组畸形输入的 ASAN/UBSAN 检查。
JSON 与投影匹配也应用于日志导出，防止把另一任务的日志误标到旧 UUID 下。

最终镜像经 AVB 校验，构建前清除旧验证记录，避免新镜像继承旧摘要或测试状态。
实机结果见 `dist/ui-protocol-development/device-*-result.json`，输入验收见
`dist/ui-development/input-*-result.json`。

## 严格协议下的原始 ROM 持续预检

最终持久镜像上再次执行原始 crDroid 12.10 的标准 sideload 只读预检。
Task UUID 为 `cd801721c0364ffeb9fb95bf8118ded7`，约 407.57 秒完成；
阶段计时记录 PREFLIGHT 406.53 秒、WAITING_SOURCE 1.04 秒。
结果为 SUCCEEDED、check_only=true、result_kind=preflight、install_verified=false，
Android 开机验证仍为 null。本次未进入安装、卸载 userdata 或 mkfs 分支。

`device_rom_display.py` 对同一已运行任务保持 Busy 可见，取得 135 个匹配 UUID 的
可见样本，未发现 PROTOCOL_ERROR。任务、UI 历史及截图位于该产物目录的
`rom-check-*` 和 `device-preflight-*`。此覆盖包含产品分区及 system_ext 的持续字节进度，
不以观测启动前的息屏样本替代 UI 实时读取证据。
预检成功仍不替代完整 Android 写入和启动验收。

## 同坐标首触及提示隔离补充

核对持续预检截图时发现，旧分区页提示会残留到 Busy。进入任务页现在统一清除页面提示、
重置日志到 Live 并将按键焦点放回 Back；返回首页的音量组合键也清除旧提示。
`device_busy_notice.py` 通过原始 boot 分区的只读说明与新等待任务复现导航路径，
实机确认 Busy 提示区域为空，没有把分区说明当作当前任务警告。

该验证还发现输入初值缺陷：内核会省略未变化的 MT 坐标，而新 UI 进程此前把坐标初始化为零。
现在打开触控设备及 SYN_DROPPED 恢复时读取 EVIOCGMTSLOTS 的 slot 0 当前坐标，
并以 64 位计算缩放/限幅。`device_input_initial_state.py` 已连续 3 轮验证 UI 重启后
同一位置的首次点击，刷入最终 97d9cf... 镜像并重启后再次复验。

原始 ROM 的 407.57 秒预检在前一 7f7e53... 镜像上完成；上述两项仅修改 UI 输入与提示处理。
前一镜像保存在 `dist/ui-protocol-development/recovery-before-input-sync.img`。
最终首页测量 10 次刷新，实际写 1,351,296 字节，相对整屏 47,104,000 字节减少 97.13%，
平均绘制约 25.898ms。该测量包含当前 JSON 核对和首页内容，不与早期 18.943ms 数字
作受控性能对比，也不代表动画帧率。

## 当前开发版本的验收记录

| 项目 | 已核对的证据 | 待验证 |
| --- | --- | --- |
| Files 与终端 | 实机查看文件排序、刷新和终端界面，见 `dist/ui-review-development/files-refresh.png` 和 `dist/ui-pwm-development/terminal.png` | 扩大屏幕和输入设备覆盖 |
| 截图与 USB 文件传输 | 实机 BMP 可在 Windows 解码。新版 ADB 双向传输哈希一致，见 `dist/ui-storage-development/device-screenshot.bmp` 和 `dist/ui-sync-development/transfer-check.json` | 在 Windows 下重新核对发布镜像的完整流程 |
| 半息屏 | 实机 PWM 降至 18，唤醒回到 52，手动熄屏为 0，见 `dist/ui-pwm-development/device-pwm.log` | TEEI 实验镜像的启动回归 |
| Sideload 与双清 | crDroid Sideload 实机安装通过，见 `dist/ui-idle-development/ui-install-result.json`。双清覆盖本地回归 | 双清实机执行 |
| 安装结果页重启 | 本地 UI 测试覆盖成功以及不匹配结果。实机从常规重启菜单进入 Android，见 `dist/ui-idle-development/android-boot-result.json` | 从安装成功页直接重启并确认主系统启动 |
| System 与加密 | 实机 liblp 只读挂载，独立 ISO 9660、LUKS2 和 fscrypt 测试卷通过。详见 [加密兼容性](USERDATA-ENCRYPTION.md) | 已安装 Linux System 卷、TEE 通信、Android PIN 同步和 userdata 解密 |
