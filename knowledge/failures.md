# Failures / Dead Ends

记录失败实验，避免重复。格式：现象、假设、操作、结果、结论。

## F-001 - 7.1 kernel + TWRP ramdisk (A/B)

- **现象**：LK crash / 无用户态。
- **假设**：TWRP ramdisk 与 7.1 mainline kernel 不兼容。
- **操作**：7.1 kernel + TWRP 原 ramdisk 打包刷入 recovery。
- **结果**：LK crash（用户报告）。
- **结论**：不作为 7.1 recovery 路径；确认 ramdisk 兼容性是变量之一。

## F-002 - 7.1 + mainline dandelion DTB (无 __symbols__)

- **现象**：LK crash。
- **假设**：DTB 与 7.1 匹配即可启动。
- **操作**：7.1 kernel + Alpine ramdisk + mainline dandelion DTB（29KB，无 `__symbols__`），keep/skip recovery_dtbo 两种都测。
- **结果**：LK crash。
- **结论**：缺少 `__symbols__` 导致 LK dtbo overlay fixup 失败（与 dandelion FINDINGS 一致）。仅 DTB 匹配 kernel 不够，还要满足 LK dtbo overlay 约束。

## F-003 - r96 DTB + SKIP_RECOVERY_DTBO

- **现象**：lk_crash，无 pstore，无新 p40 raw log，用户观察“黑屏很久后重启”。expdb 全量扫描无 ASCII LK panic（已报告）。
- **假设**：r96 DTB 有 `__symbols__`，跳过 dtbo 可避免 overlay 问题。
- **操作**：7.1 kernel + r96-dandelion-noconsole.dtb + `SKIP_RECOVERY_DTBO=1`。
- **结果**：LK crash。
- **结论**：r96 DTB 本身可被 7.1 boot.img 使用（dandelion r5-r10），但 recovery 路径下仍失败；原因未完全定位。

## F-004 - r96 DTB + recovery_dtbo，odm symbol 映射错误

- **现象**：LK LED init crash（`[LEDS]LK:led[4]` 后），未到 avb/booting linux。
- **假设**：keep dtbo + r96 DTB（有 symbols）可满足 LK。
- **操作**：r96 DTB + keep recovery_dtbo。
- **结果**：LK crash at LED init。根因：recovery_dtbo fragment@1 target `odm` 符号在 r96 DTB 中映射到 `/odm-sink`，overlay 把 LED 节点写入 `/odm-sink`，LK LED init 异常。
- **结论**：**已修复**于 `kernel/dts/r96-dandelion-noconsole-lkled.dtb`（`odm` symbol -> `/odm`，新增空 `/odm` simple-bus）。但修复后仍有 LK pre-avb crash（见 F-005）。

## F-005 - r96-dandelion-noconsole-lkled.dtb（odm 修复后）

- **现象**：LK avb/load recovery 通过，但无 `booting linux`，无新 expdb BLDR jump 记录（部分测试）；屏幕无日志。
- **假设**：odm 修复后可正常 boot。
- **操作**：7.1 + r96-lkled + keep recovery_dtbo。
- **结果**：LK pre-jump crash / 不可观测。
- **结论**：r96 mainline DTB 在该设备 recovery+vendor LK 路径下仍有未定位早崩；放弃作为当前可观测路径，转 TWRP DTB base。

## F-006 - TWRP DTB + ramoops reserved-memory 节点

- **现象**：LK `reserved_memory_conflict_check` / WDT timeout，无法启动。
- **假设**：在 TWRP DTB 加 ramoops 节点可抓取 7.1 kernel pstore。
- **操作**：向 TWRP DTB 添加 `ramoops@0x47c90000` reserved-memory。
- **结果**：与 LK 自留 pstore mblock 冲突，LK WDT timeout。
- **结论**：不能在 TWRP DTB 上使用 0x47c90000 ramoops；改用 TWRP DTB 无 ramoops + simplefb 屏幕日志。后续尝试 0x46000000（F-010）未观察到 LK 冲突，但仍未拿到有效 pstore（因内核未到可写 pstore 阶段/或路径不同）。

## F-007 - 7.1 on TWRP DTB: GIC warning / armv8_pmu hang

- **现象**：`GICv3: ... mt6765-timer` 警告后 `armv8_pmu_driver_init` 挂死（initcall_debug 可见）。
- **假设**：TWRP DTB 中断/PMU 配置与 7.1 mainline 不兼容。
- **操作**：逐项 DTB 修复。
- **结果**：`toprgu` IRQ flags `0x00 -> 0x08` 修复 GIC warning；`arm,armv8-pmuv3` status disabled 修复 PMU hang。
- **结论**：已修复于 `twrp-base-simplefb-wdtfix-nopmu.dtb`。

## F-008 - inet6_init RCU stall (7.1, TWRP DTB, SMP)

- **现象**：`inet6_init` 后 RCU multi-CPU stall，所有 CPU 99% system，屏幕日志停住。
- **假设**：IPv6 初始化触发 SMP/RCU 问题。
- **操作**：WSL 构建缓存关闭 `CONFIG_IPV6=n`，重建 kernel+镜像。
- **结果**：`inet6_init` 消失，但同类 stall 迁移到 `crng_set_ready`（F-009）。确认不是 IPv6 本身。
- **结论**：IPv6 不是根因；SMP 跨核同步死锁是根因。

## F-009 - crng_set_ready / smp_call_function_many SMP stall（当前主阻塞）

- **现象**：`random: crng init done` @~12s 后无用户态输出。watchdog soft lockup：`crng_set_ready -> static_key_enable -> jump_label_update -> kick_all_cpus_sync -> smp_call_function_many -> __cmpwait_case_32`，CPU5 卡住，8 核 99% system。
- **假设**：TWRP vendor DTB + 7.1 mainline SMP/GIC/PSCI/idle 不兼容。
- **已尝试**：
  - GICv3 reg 布局对齐 mainline mt6765.dtsi 5 区域（GICD/GICR/GICC/GICH/GICV）+ sysirq `mediatek,mt6765-sysirq`：**无效**。
  - GICv3 2 区域（GICD+GICR only, `#redistributor-regions=1`）：**无效**。
  - 移除 CPU `cpu-idle-states`（DTB）+ `cpuidle.off=1` cmdline：无新 expdb 记录，观测丢失（UNVERIFIED）。
  - 仅移除 CPU `cpu-idle-states`（DTB）：无新 expdb 记录，观测丢失（UNVERIFIED）。
  - `idle=poll` cmdline：**无效**，同 crng init done 后挂死。
  - `maxcpus=1` cmdline（在 cf004bc 基线上严格单变量）：**无日志、屏幕闪白**，不可用。
- **结果**：未解决。
- **结论**：SMP IPI/SGI/PSCI 唤醒路径在 TWRP vendor DTB + mainline 7.1 组合下异常。需进一步查 GICR、PSCI CPU_ON、CPU topology、timer/IPI 亲和，或考虑最小 SMP 补丁/内核配置实验。**不要再重复 maxcpus1/nosmp 绕过作为修复**。

## F-010 - ramoops@0x46000000 on TWRP DTB

- **现象**：刷入后用户报告日志更新，但实际 log.txt 时间戳未变；后续测试未拿到 pstore。
- **假设**：0x46000000 避开 LK 0x47c90000 pstore 冲突。
- **操作**：DTB reserved-memory 加 ramoops@46000000，cmdline 同步。
- **结果**：无 LK 冲突证据，但也未获取到有效 pstore（内核未进入可写阶段或未重启到 pstore 落盘时机）。
- **结论**：地址本身可能可用，但对当前 SMP 死锁不可观测；不是当前优先路径。

## F-011 - SPI clock index mismatch (TWRP DTB vs mainline)

- **现象**：`of_clk_hw_onecell_get: invalid index 65/66`，`mtk-spi 11014000/11015000 probe failed -2`。
- **假设**：vendor clk index 与 mainline mt6765-clk 不一致。
- **操作**：按 `include/dt-bindings/clock/mt6765-clk.h` 映射 spi0-5 IFR clock index。
- **结果**：修复后日志中 SPI 错误消失（21:01:38 日志确认）。
- **结论**：**已修复**。映射：spi0 27->20, spi1 52->37, spi2 55->39, spi3 56->40, spi4 65->48, spi5 66->49。

## F-012 - cpufreq-dt missing CPU clocks

- **现象**：`cpu cpu0/cpu4: cpufreq_init: failed to get clk: -2`，`cpufreq-dt ... failed register driver: -19`。
- **假设**：TWRP DTB CPU 节点有 operating-points-v2 但无 clocks；cpufreq-dt 无法取 clk。
- **操作**：移除 8 个 CPU 节点的 `operating-points-v2` 和 `dynamic-power-coefficient`。
- **结果**：修复后日志中 cpufreq 错误消失（21:01:38 日志确认）。
- **结论**：**已修复**（recovery 不需要 DVFS）。mainline dandelion DTB 本身也不用 CPU opp-v2 绑 cpufreq-dt。
