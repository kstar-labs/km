# 阶段 1 日志：独立实验底座 v0

- 日期：2026-12-17
- 状态：**完成**（阶段 1）
- 参与者：学习者、AI
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、[底座设计/实现](../base-design.md)、
  [独立模块 ADR](../adr/0001-standalone-module.md)

## 1. 目标

搭一个不依赖 `kt` 的 x86_64 实验底座：能启动、能观察内存地图、能定位异常、
能用 QEMU/KVM（不可用时回退 TCG）跑显式 PASS/FAIL 测试。v0 不引入任务、调度器、
SMP、定时器或堆，也不实现 PMM/内存地图归一化。

用户已确认：模块名 `km`；底座独立自建；先落地 v0 环境。

## 2. 落地内容

### 2.1 启动 / 架构

- `arch/x86_64/boot.S`：Multiboot1 加载、32→64 位长模式、平坦 GDT、
  0..1 GiB 恒等映射（2 MiB WB 页）、LAPIC/IOAPIC 窗口 uncached、BSS 清零、
  16 KiB 启动栈；
- `arch/x86_64/exception.S`：256 个向量桩，统一压入向量号/错误码并保存
  `struct trap_frame`；
- `arch/x86_64/trap.c`：IDT 装载、#BP 返回、其他 0–31 异常打印现场后 panic；
- `arch/x86_64/link.ld`：物理/虚拟同地址布局，导出内核映像起止符号。

### 2.2 宿主底座

- `host/main.c`：启动顺序、boot 打印、测试入口、`selftest=` 分派；
- `host/boot.c`：Multiboot 信息校验、mmap 解析、`mem_upper` 回退、保留候选；
- `host/console.c` / `serial.c` / `panic.c` / `platform.c`：串口、printf、
  panic、QEMU debug-exit；
- `host/km_host.c`：`km_host_log`/`km_host_panic`/PA↔VA port；
- `lib/string.c`：最小 memset/memcpy/memmove/memcmp/str*。

### 2.3 模块边界

- `include/km/types.h`、`page.h`、`version.h`、`host.h`、`km.h`；
- `kernel/version.c`：当前唯一核心占位，用来证明 `include/km/` + `kernel/`
  可以独立参与构建；
- 核心目录没有 include `arch/`、`host/` 或 `kt/`。

### 2.4 测试

- `tests/test_runner.c`：`[PASS]`/`[FAIL]` 协议与计数；
- `tests/base_tests.c`：8 项底座自测；
- `tests/qemu_harness.py`：超时、QEMU 退出码、期望/禁止标记；
- QEMU 退出约定：PASS 写 0（QEMU 状态 1），FAIL 写 1（QEMU 状态 3）。

## 3. 实际启动结果（示例）

当前环境 QEMU 提供 Multiboot mmap，共 9 个区间，例如：

```text
boot: magic=0x2badb002 flags=0x24f info=0x9500
boot: mem_lower=639KiB mem_upper=260988KiB
boot: cmdline=".../build/kernel.bin selftest=base"
boot: map source=multiboot-mmap entries=9
memmap[0]: [0x0, 0x9fc00) available
memmap[1]: [0x9fc00, 0xa0000) reserved
memmap[3]: [0x100000, 0xffdf000) available
...
kernel: image=[0x200000, 0x221000) arena=[0x20c000, 0x21c000)
reserved[0]: kernel-image [0x200000, 0x221000)
reserved[1]: boot-info [0x9000, 0xa000)
reserved[2]: boot-mmap [0x9000, 0xa000)
reserved[3]: boot-cmdline [0x221000, 0x222000)
reserved[4]: boot-loader-name [0x221000, 0x222000)
```

- QEMU 的 cmdline 会自动加上内核文件路径前缀；内核用 `str_contains` 识别
  `selftest=` 和 `memmap=`，不依赖字符串开头；
- boot-info 与 boot-mmap、cmdline 与 boot-loader-name 目前落在同一页，所以
  保留候选会重叠；阶段 2 的 reserve 契约必须明确处理重叠；
- 地图里有 `0xfd00000000` 以上的区间，而 v0 恒等映射只覆盖 0..1 GiB；v0 只
  打印不管理，managed 范围留给阶段 2 定义。

## 4. 测试结果

```text
make test            # Multiboot mmap 路径：8 passed, 0 failed，mem-lab: PASS
make test-fallback   # memmap=fallback：2 个区间，8 passed，PASS
make test-negative   # selftest=base-fail：8 passed, 1 failed，退出 3，harness 如预期判定
make test-exception  # selftest=fatal-ud：打印 #UD 现场 + PANIC，退出 3
make test-all        # 以上四项全部通过
```

`make test-negative` 验证了失败路径本身：测试输出 `[FAIL]`、最终 `mem-lab: FAIL`、
QEMU 退出状态 3，harness 按“预期失败”判定通过。

`make test-exception` 验证了 IDT/trap frame：触发 `#UD` 后能看到
`vector/error/rip/cs/rflags/rsp/ss` 和 panic；不是静默重启。

## 5. 发现的问题与修复

### 5.1 启动栈没有真正分配（已修复）

最初 `boot.S` 把两个标签写成：

```asm
boot_stack_bottom:
boot_stack_top:
    .space 16384
```

两个符号都指向同一个地址，启动栈没有可用的下方空间。进入第一个 C 调用链后，
栈向下覆盖 BSS，表现为进入 `boot_parse` 后跳到低地址并触发异常/挂死。
修正为 `boot_stack_bottom: .space 16384; boot_stack_top:`；修复后
`boot_stack_bottom=0x21c800`、`boot_stack_top=0x220800`，所有测试恢复并通过。

这提醒：启动符号的标签顺序也是 ABI/不变量，必须用地址和测试核对，不能只看
“能编译”。

### 5.2 沙箱无法访问 KVM（环境限制，不是内核 bug）

当前环境执行 `open("/dev/kvm", O_RDWR)` 返回 EACCES，QEMU 报：

```text
Could not access KVM kernel module: Permission denied
```

Makefile 现在优先尝试 KVM，打不开就自动回退 TCG；也可以用
`make test QEMU_ACCEL=tcg` 显式选择。**功能验证在 TCG 下完成，KVM 路径未在
本环境验证通过。** 底座代码沿用 task-lab 验证过的启动/Paging 路径；在允许
KVM 的宿主上应优先用 `QEMU_ACCEL=kvm` 复验。

### 5.3 其他已明确的边界

- v0 不支持 Multiboot 模块；检测到 `mods_count != 0` 时 panic，不静默忽略；
- 没有外部中断，8259 PIC 被屏蔽；不要假设可以调用 `sti` 后等待中断；
- console 无锁；阶段 5 引入 SMP/IRQ 时必须重新定义串行化；
- 没有 release/portability 检查，等核心 API 出现后再加。

## 6. 下一步

1. 学习者审查底座代码（重点：内存地图语义、保留候选、宿主 port）并回答
   知识地图 checkpoint 的前 8 题；
2. AI 写阶段 2 契约与测试骨架：内存地图归一化、保留区/重叠、bitmap PMM、
   多实例/小内存测试；
3. 学习者实现阶段 2 核心。

## 7. 补充：架构无关与最终目标（2026-12-17）

用户补充两条要求：

1. 模块必须架构无关；
2. 最终阶段（阶段 8）要支持内存虚拟化。

本轮已落地的相关调整：

- 页大小从固定 4096 改为 `KM_CONFIG_PAGE_SHIFT`（默认 12）；当前 x86_64 底座
  仍使用 4 KiB，其它宿主可覆盖；
- 新增 `make check-core-independence`，检查 `kernel/`、`include/km/` 没有 include
  `arch/`、`host/`、`kt/` 或底座私有头；`make test-all` 会先跑该检查；
- 架构无关的核心边界、页表/TLB 后端、内存虚拟化范围/阶段 8 拆分分别记录在
  [ADR 0002](../adr/0002-arch-independent-memory-virtualization.md) 和
  [内存虚拟化](../memory-virtualization.md)；
- 这些调整不改变阶段 1 的启动/内存地图/测试行为，原有 8 项测试与负向/异常/
  回退测试仍全部通过。

后续阶段 2 的契约不需要依赖 x86 页表；阶段 6/8 开始前再确认页表后端位置与
真实验证架构。

## 8. 后续变更

- 阶段 3 为 buddy 的每页 order 标记把底座 metadata arena 从 64 KiB 扩为
  256 KiB，见 [阶段 3 日志](stage3-buddy.md) 和
  [阶段 3 ADR](../adr/0003-buddy-order-allocator.md)。
