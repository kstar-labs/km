# 实验底座 v0：设计与实现结果

> 状态：**v0 已实现并测试（2026-12-17）**。底座是 mem-lab 的实验基础设施，
> 不是内存模块的发布内容。设计目标不是“功能多”，而是**启动可信任、结果可判定、
> 边界可替换**。
>
> 为什么需要它：内存模块要测内存地图、物理页、页表和失败注入，必须有确定的
> 启动环境；用 Linux `.ko` 或 task-lab/kt 都会把学习目标换成另一套 API/运行时。

## 1. 目标与非目标

### 1.1 目标（阶段 1 v0）

- x86_64、QEMU/KVM 启动进入 C，串口可观察；
- 长期可演进的启动/异常/测试协议；
- 从 bootloader 得到真实内存地图，为阶段 2 提供输入；
- 有一个明确的宿主 port 层，模块核心不直接碰架构寄存器；
- 成功/失败/挂死三类结果可区分，测试可重复运行；
- 代码量小，容易审查；底座的问题不应混进模块的问题。

### 1.2 不做（v0）

- 调度器、任务、等待队列、睡眠；
- 定时器/中断驱动（异常 IDT 除外）；
- SMP/AP、每 CPU 状态（阶段 5 再加）；
- 堆分配器（阶段 4 内核堆出现前，底座自身尽量不用堆）；
- 用户态/Ring 3/TSS/每进程页表；
- 高半区/direct map（阶段 6 前使用恒等映射）；
- 文件系统、网络、设备驱动。

## 2. 启动与内存模型

### 2.1 加载方式

沿用 task-lab/avatar-next 验证过的简单路径：

- **Multiboot1**，QEMU `-kernel` 直接加载 raw binary；
- 链接/加载物理地址 `0x00200000`；`.text.boot` 在镜像首部，Multiboot 头在文件
  偏移 0；
- QEMU 以 32 位保护模式进入 `_start`，boot.S 建平坦 GDT、设置 PAE/CR3/EFER，
  进入 64 位长模式，清 BSS，调用 `kernel_main(magic, info_phys)`；
- 参数约定：`EAX = magic`，`EBX = multiboot info` 物理地址；
- 启动栈 16 KiB、16 字节对齐；入口 `IF=0`、`DF=0`；
- 编译关闭 red zone/SSE/MMX/x87，`-ffreestanding`，使用自有类型/字符串/输出
  例程。

**可借鉴的来源**：task-lab 的 `arch/x86_64/boot.S`、`exception.S`、链接脚本、
串口/panic 样板（MIT）；avatar-next 提供内存设计参考。复制启动样板时保留来源
注释；内存核心实现不复制。

### 2.2 分页

v0 只为 x86_64 长模式和 C 运行建立**固定恒等映射**：

- `0..1 GiB` 物理 RAM 用 2 MiB 页映射，WB；
- LAPIC/IOAPIC 的 2 MiB 窗口映射为 uncached（即使 v0 不用，保留给阶段 5）；
- 默认 QEMU 内存 256 MiB；
- 没有每进程页表、高半区、vmalloc、按需分页。

注意：这是**底座实现**，不是模块契约。模块通过 `phys_to_virt`/`virt_to_phys`
port 访问物理页内容；阶段 6 可以把底座换成高半区/direct map，模块核心不应该
因此重写。

### 2.3 启动内存信息

`kernel_main` 读取 Multiboot info：

- 校验 magic/info 指针；
- 保存 `mem_lower`/`mem_upper` 与（如果 flags 提供）mmap 区间；
- 打印原始区间摘要；
- 把原始内存地图交给阶段 2 的 memmap/PMM API（v0 只打印并做基本校验）；
- 预留内核映像、boot info/cmdline、模块元数据 arena。

QEMU 的 Multiboot 支持需要实际验证：优先使用 mmap；如果某次启动没有 mmap
flag，退回到 `mem_upper` 构造 `[1 MiB, 1 MiB + mem_upper KiB)` 的简单地图，但
在日志里明确标记“fallback, 非完整内存地图”。不能让测试在不知情的情况下依赖
简化地图。

内核映像物理区间从链接符号 `__kernel_image_start/end` 换算：底座知道
`KERNEL_VMA`，PMM 只接收 PA（avatar-next 的同一条教训）。

### 2.4 元数据 arena

阶段 2/3 的分配器需要一个宿主提供的内存区域。当前使用一个静态数组（在 `.bss`，
256 KiB；最初为 64 KiB，阶段 3 为 buddy 的每页 order 标记扩到 256 KiB），底座负责：

- 给它页对齐；
- 把它视为内核已保留区域（它本身在内核映像/BSS 内，理应被保留）；
- 在 `kernel_main` 中把 `{ptr,size}` 作为初始化参数传给模块；
- 当模块报告容量不足时，测试必须能失败得清楚，而不是继续。

不选“从 PMM 自己分配 metadata”作为 v0 方案：那会引入自举递归/顺序问题，先让
分配器的账本正确，再在加餐里研究 memblock/自举。

## 3. 模块宿主 port（v0 范围）

公共头里声明、底座实现。v0 只需要：

- `km_host_panic(fmt, ...)`：不返回；内部不依赖动态内存；
- `km_host_log(fmt, ...)`（可选/编译开关）：串口输出；
- `km_host_phys_to_virt(pa)` / `km_host_virt_to_phys(va)`：v0 是恒等映射；
- 内存地图输入：模块初始化参数，不是全局变量。

后续阶段加入：

- 页表根、映射/撤销、TLB flush：阶段 6；
- 可选 `km_page_cache`：数据/批量策略在 km，宿主提供 cache/provider 锁和
  CPU 映射；不增加 host port；
- 可选 `km_mmu_ops`：激活/本地 TLB 指令由架构宿主实现，km 只定义接口；
  不增加四个内存 host port；
- 可选 `km_vmalloc`：VA 位图/guard/非连续页映射，宿主提供 root、页 provider、
  metadata 和 TLB 回调；不增加 host port；
- 并发/锁/IRQ/per-CPU 实现不进入 km 发布面：阶段 5 由 kt-demo 宿主用 kt
  锁和 per-CPU 状态接入；km 仍只依赖上面的内存 port。

约束：

- 模块核心不 include `arch/`、`host/` 的私有头；
- port 函数在 v0 可以很薄，但必须有契约注释（上下文、数据所有权、失败）；
- 日志/panic 不能成为模块正确性的依赖；关闭日志应可编译；
- 模块不直接调用 QEMU 端口、CR3、串口寄存器。

## 4. 异常与调试

- IDT 覆盖基本异常（#DE、#UD、#GP、#PF、#DF 等）；异常处理打印异常号/
  错误码/ RIP/RSP/CR2（对 #PF）等可获取的现场，然后 `panic`/测试失败退出；
- v0 不启用外部中断，只处理 CPU 异常/软件 breakpoint；
- `panic` 必须可区分“测试失败”和“测试成功”：初版约定写 `isa-debug-exit`，
  用不同 value 表示 PASS/FAIL；如果测试设施未准备好，至少串口打印
  `[FAIL]` 并使用固定退出方式；
- 不使用依赖异常的“正常路径”；异常是 bug 信号，测试失败要显式。

## 5. 测试协议与工具

- 测试代码运行在底座上，有明确入口；每项测试输出 `[PASS] name` /
  `[FAIL] name` 和最终总结；
- 成功测试通过 QEMU `isa-debug-exit` 退出，退出码表示成功/失败；挂死由外部
  超时判定；
- `tools/` 提供 QEMU 运行脚本（或 Makefile 目标），支持：
  - 构建镜像；
  - 带超时启动 QEMU/KVM；
  - 捕获串口日志到构建目录；
  - 解析结果并把失败/超时映射成非零退出；
- 构建目录按配置分开（至少 `SMP` 以及后续不同配置），不把不同配置的对象混用；
- 测试不依赖 wall-clock；内存模块没有需要等待时间的语义。

注意：不要用“串口没有 ERROR 就成功”判定；必须显式 PASS 和最终退出码。

## 6. 计划目录

```text
mem-lab/
├── docs/
│   └── MEM_LEARNING_PLAN.md
├── include/km/           # 模块公共头（class/接口/host port）
├── kernel/               # 模块核心实现
├── arch/x86_64/          # 实验底座：boot、异常、CPU、链接脚本
├── host/                 # 实验底座：kernel_main、port 实现、内存地图、串口
├── lib/                  # 底座自有最小字符串/输出（非模块核心依赖）
├── tests/                # 阶段测试入口与测试代码
├── tools/                # QEMU 运行/日志解析
├── Makefile
├── LICENSE
└── README.md
```

前三个“模块边界”目录（`include/km/`、`kernel/`）的发布检查在核心实现出现后
再加；不要用“以后会检查”代替边界，阶段 1 就要让目录和 include 规则真实存在。

## 7. 阶段 1 验收

- `make` 构建镜像；`make run` 在 QEMU/KVM 下启动；
- 串口打印 boot magic、内存信息/区间、测试协议；
- 测试模式能运行至少一个 PASS 和一个可人为触发的 FAIL；挂死被超时捕获；
- 内核映像区间从链接符号换算后正确保留（在内存地图日志中可核对）；
- 基本异常能停下并打印现场（用测试触发一次 #UD/#PF 或调试入口验证）；
- 模块核心端口层存在，且 `kernel/` 在 v0 没有 include 底座私有头；
- 底座自身在 v0 不依赖堆分配。

## 8. 已确认与当前基线

用户已确认：

- 模块名：`km` / `km_`；
- 实验底座独立于 `kt`，v0 先落地环境；
- 先不引入任务/调度器，专注内存。

当前实现基线（后续可以演化，但改动要写进 ADR/阶段日志）：

1. 初期使用恒等映射；阶段 6 再讨论高半区/direct map 切换；
2. 阶段 5 再加 AP/锁/IRQ/per-CPU；
3. 元数据 arena：当前使用内核 BSS 内的 256 KiB 静态数组，页对齐；最初 v0 为
   64 KiB，阶段 2 的 bitmap 元数据较小，阶段 3 为 buddy 的每页 order 标记扩到
   256 KiB；后续阶段按元数据需求调整并写契约；
4. 底座代码由 AI 搭脚手架、学习者审查；学习者可替换任意部分；
5. 模块核心架构无关，x86_64 只是验证宿主；架构相关页表/TLB/嵌套翻译以后端/port
   提供（ADR 0002）；内存虚拟化是最终阶段（阶段 8）。

## 9. 实现结果（2026-12-17）

### 9.1 已落地内容

- `arch/x86_64/boot.S`：Multiboot1、长模式、恒等映射、BSS 清零、启动栈；
- `arch/x86_64/exception.S`、`trap.c`：256 向量桩、异常帧、#BP 返回路径、
  致命异常现场打印、panic；
- `arch/x86_64/link.ld`：镜像布局与 `__kernel_image_start/end`；
- `host/main.c`：启动、内存地图打印、测试入口；
- `host/boot.c`：Multiboot 信息校验、mmap/回退地图、保留候选、arena；
- `host/console.c`、`serial.c`、`panic.c`、`platform.c`、`km_host.c`：
  串口输出、panic/退出、宿主 port 实现；
- `lib/string.c`：最小内存/字符串函数；
- `include/km/`：阶段 1 起提供 `types.h`、`config.h`、`page.h`、`version.h`、
  `host.h`、`km.h`，后续阶段增加了 `status.h`、`memmap.h`、`pmm.h`、`buddy.h`、
  `page_provider.h`、`slab.h`、`pgtable.h` 以及可选格式头
  `backends/*.h`；页大小由 `KM_CONFIG_PAGE_SHIFT` 配置（底座默认 4 KiB）；
- `kernel/`：阶段 1 只有 `version.c` 占位；后续阶段加入了 memmap、bitmap PMM、
  buddy、page_provider、slab、page walk/map/unmap、范围事务和根表生命周期；
  架构格式实现在 `backends/`；
- `tests/test_runner.c`、`tests/base_tests.c`、`tests/qemu_harness.py`：测试协议与
  QEMU harness；
- `make check-core-independence`：核心不得 include 架构/底座/kt 私有头。

### 9.2 实测结果

- QEMU Multiboot 实际提供了内存地图：`flags=0x24f`，9 个 E820 区间；
- 强制 `memmap=fallback` 时走 `mem_upper` 回退，得到 2 个区间；
- 8 项自测全部通过；另有 fallback、预期失败（`selftest=base-fail`）、致命异常
  （`selftest=fatal-ud`）三个目标；
- 致命异常验证输出包含向量/错误码/RIP/CS/RFLAGS/RSP/SS 和 panic；
- boot cmdline 由 QEMU 加上内核路径前缀，内核用 `str_contains` 解析自身参数；
- 当前 Sandbox 中 `/dev/kvm` 被 EACCES 拒绝，自动回退 TCG 完成验证；KVM 路径
  未在本实现环境中验证通过。`make test QEMU_ACCEL=kvm` 可在允许 KVM 的宿主上
  强制验证。

### 9.3 当前已知限制

- 恒等映射只覆盖 0..1 GiB；地图可能报告更高地址，v0 只打印、不管理；
  “managed 范围”由阶段 2 的 memmap 契约定义；
- 保留候选可能重叠（例如 boot-info 与 boot-mmap 同页、cmdline 与 boot-loader-name
  同页）；阶段 2 的 reserve 契约必须处理重叠；阶段 4 还保留 PA 0（`null-page`），
  避免 slab 通过 direct map 返回 NULL 对象地址；
- v0 不支持 Multiboot 模块；检测到模块时显式 panic，不静默忽略；
- console 在 v0 没有锁（无 SMP/外部中断）；阶段 5 重新定义串行化；
- 底座暂无 release/portability 检查；核心 API 出现后补。

完整过程见 [阶段 1 日志](stage-logs/stage1-base-v0.md)。
