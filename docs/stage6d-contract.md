# 阶段 6d 契约：真实激活与 TLB

> 状态：**完成**（2026-12-17）。6d-1/6d-2/6d-3 均已完成；阶段 6 的
> vmalloc 另行实现，见 [`km_vmalloc` 契约](vmalloc-contract.md)。
> 关联：[阶段 6a](stage6a-contract.md)、[阶段 6b](stage6b-contract.md)、
> [阶段 6c](stage6c-contract.md)、
> [ADR 0011](adr/0011-mmu-activation-tlb-ops.md)、
> [6d-1 日志](stage-logs/stage6d-x86-activation.md)、
> [6d-2/3 日志](stage-logs/stage6d-tlb-bbm-shootdown.md)、
> [阶段 6 发布记录](stage-logs/stage6-release.md)。

## 1. 目标与结果

阶段 6 的页表格式、walk、map/unmap、范围和根表生命周期完成后，本阶段补上
“页表真正被 CPU 使用”所需的激活/TLB 部分。所有子步骤属于同一阶段：

| 子步骤 | 内容 | 状态 |
|---|---|---|
| **6d-1** | 通用 `km_mmu_ops`；x86_64 单核真实 CR3 激活 | 完成 |
| **6d-2** | 本地 TLB 负向验证、break-before-make/barrier、更新接口 | 完成 |
| **6d-3** | 跨 CPU shootdown、IPI+ack、演示验证 | 完成 |

## 2. 架构边界

`km` 核心**不**写 CR3、SAT P、VTTBR、hgatp，也不直接执行 INVEPT/TLBI/INVLPG、
IPI 或锁操作。核心提供可选的 `km_mmu_ops`：

```c
struct km_mmu_ops {
    void *ctx;
    km_status_t (*activate)(void *ctx, const struct km_page_format *format,
                            uint64_t root_pa);
    void (*flush_range)(void *ctx, uint64_t va, uint64_t size);
    void (*flush_all)(void *ctx);
    void (*barrier)(void *ctx);
};
```

- 回调仅作用于调用 CPU/宿主上下文；跨 CPU shootdown 由宿主/kernel 在
  `flush_tlb` 回调背后完成；
- 不增加必需的 host port；旧宿主仍只需要四个内存 host port；
- x86_64 原生实现属于 mem-lab 的 `arch/x86_64`，不在 km 发布核心；
- 根表被激活时由宿主保证不销毁；本阶段仍没有激活状态/引用计数。

## 3. 6d-1：x86_64 单核激活

- `include/arch/x86_64/mmu.h` / `arch/x86_64/mmu.c` 提供 CR3/CR4、INVLPG、
  MFENCE 和 `arch_x86_64_native_mmu`；
- 只接受普通 x86_64 4-level；EPT 等格式返回 `KM_ERR_UNIMPLEMENTED`，不写 CR3；
- `flush_range` 逐页 INVLPG；`flush_all` 在 PGE 开启时通过临时关闭 PGE 清掉
  global 项，否则重载 CR3；`barrier` 为 MFENCE；
- 测试用 km 构造低 16 MiB 恒等映射和 0x40000000 非恒等测试页，真实写 CR3
  后继续在内核/新页表下运行；
- `activation.mmu-api` 验证参数错误和不支持格式不修改 CR3。

## 4. 6d-2：本地 TLB 与 break-before-make

### 4.1 更新接口

新增 `km_pgtable_update_page()`：

```c
km_status_t km_pgtable_update_page(struct km_pgtable *table,
                                   const struct km_pgtable_page_ops *pages,
                                   uint64_t va, uint64_t pa,
                                   const struct km_pte_attrs *attrs);
```

语义：

- 只更新 level-0 基础页叶项；
- 目标未映射返回 `KM_ERR_NOT_ALLOCATED`，被大页覆盖返回 `KM_ERR_BUSY`；
- 修改前校验/编码新叶项（失败不修改页表）；
- **break**：清除旧叶项，调用 `flush_tlb(va, base_page)`；
- **make**：安装新叶项，再调用 `flush_tlb(va, base_page)`；
- 不分配/释放表页或叶页；
- 调用者串行化；`flush_tlb` 必须包含架构要求的失效与 barrier/排序。

x86 宿主将 `flush_tlb` 接到 `km_mmu_ops.flush_range`，因而两次调用都包含
INVLPG 和 MFENCE。`activation.x86_64-tlb` 用带断言的回调确认第一次 flush 时
旧叶项已 absent，第二次 flush 时新项已安装。

### 4.2 真实缺页探针

- `trap_arm_page_fault()` 允许测试指定 resume RIP；#PF 时把 trap frame 的 RIP
  改到 resume 而非 panic；
- `arch/x86_64/fault_probe.S` 提供正常返回 0、缺页恢复后返回 1 的读探针；
- 测试验证：已映射探针不缺页；未映射 VA 触发 #PF；unmap + flush 后旧翻译
  不可访问（必须缺页）；BBM A→B 后读到 B；
- `pgtable.update-page` 在六种格式上覆盖更新和错误语义。

## 5. 6d-3：跨 CPU shootdown

实现位于 kt-demo 宿主，不是 km 核心：

- `host/tlb_shootdown.c`：
  - 全局请求序号 `seq`、va/size/all、每 CPU ack；
  - sender 持 `kt_spin_lock` 串行化 shootdown；目标 handler 不取该锁；
  - sender 发布请求、刷本地 TLB、向所有在线 CPU 发固定 IPI、等待 ack；
  - handler 读取 acquire 序号，刷本地 TLB，再 release 发布 ack；
- `host/include/arch/x86_64/tlb.h`：本地 CR3/CR4/INVLPG 与 range/all flush；
- trap 新增向量 `0xF2`，handler 后 `lapic_eoi()`；
- `host/km_tlb_demo.c`：
  - 直接复用 `boot_pml4` 根表，在未使用的 0x40000000 用静态表页池建立映射；
  - AP 任务先读取 A 并发布 ready；
  - CPU0 用 `km_pgtable_update_page(A→B)`，flush 回调走 IPI shootdown；
  - AP 收到下一相位后再次读取，必须得到 B；
- 约束：shootdown 必须在任务上下文且本地中断开启时调用；不能从 IRQ/关中断
  原子上下文调用。使用不带 irqsave 的 `kt_spin_lock` 是为了让并发等待 shootdown
  lock 的 CPU 仍能处理当前 sender 的 IPI。

4/8 CPU 实测：

```text
kt-demo: km-tlb shootdown PASS (cpus=4, A->B verified)
kt-demo: km-tlb shootdown PASS (cpus=8, A->B verified)
```

## 6. 阶段 6 的 vmalloc

`km_vmalloc` 作为可选模块完成 VA 位图/first-fit、非连续页映射、guard 页、
失败回滚、释放校验、统计和真实活动根访问。详见
[`km_vmalloc` 契约](vmalloc-contract.md)、
[ADR 0012](adr/0012-explicit-vmalloc-layer.md) 和
[日志](stage-logs/stage6-vmalloc.md)。

## 7. 测试与发布

```text
make test-pgtable     : 16 项
make test-activation  : 4 项
make test-vmalloc     : 5 项
make check-single-header: 19 public headers / 1 private / 13 sources
```

`activation.x86_64-vmalloc` 在活动根下验证非连续物理页、guard #PF、释放后
VA 失效和页表页回落。`make test-all` 全部通过。

`km` 版本为 **0.3.0**，发布标签 `km-0.3.0`；上一个发布为 `km-0.2.0`。

## 8. 当前限制

- 激活后端只实现 x86_64 普通 4-level；EPT/AArch64 stage-2/RISC-V G-stage
  根激活未做；
- 未启用 PCID/ASID/VMID；
- `km_pgtable_update_page` 只支持基础页叶项，大页覆盖返回 BUSY；
- 大页拆分沿用原有最终 flush，不提供逐级 BBM 断言；
- 根表激活状态/引用计数仍由宿主保证；
- shootdown 集成在 kt-demo 的 boot 根表上验证；通用每地址空间 shootdown/
  CPU hotplug 未做；
- vmalloc 仍不支持 cache 属性、用户 VMA/缺页/COW、大页/按需分页；
- 阶段 5 余下的 buddy/slab SMP 压力、去锁负向验证、页表并发和 per-CPU slab
  缓存仍待完成。
