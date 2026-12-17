# 阶段 6d 日志：本地 TLB/BBM 与跨 CPU shootdown

- 日期：2026-12-17
- 状态：**完成**（6d-2、6d-3；阶段 6d 全部完成）
- 关联：[阶段 6d 契约](../stage6d-contract.md)、
  [ADR 0011](../adr/0011-mmu-activation-tlb-ops.md)、
  [阶段 6 发布记录](stage6-release.md)

## 6d-2：本地 TLB 与 break-before-make

### 实现

- `include/km/pgtable.h` / `kernel/pgtable.c` 新增
  `km_pgtable_update_page()`：
  - 只处理 level-0 基础页叶项；未映射返回 `KM_ERR_NOT_ALLOCATED`，大页覆盖
    返回 `KM_ERR_BUSY`；
  - 修改前先编码新叶项；
  - 顺序为：清除旧项 → `flush_tlb` → 安装新项 → 再次 `flush_tlb`；
  - 不分配/释放表页，调用者串行化；
  - 宿主 `flush_tlb` 必须包含架构要求的失效与 barrier（x86 通过
    `km_mmu_flush_range` 的 INVLPG + MFENCE）。
- `tests/activation_tests.c` 增加真实 #PF 恢复探针：
  - `trap_arm_page_fault()` / #PF trap 改 RIP；
  - `arch/x86_64/fault_probe.S` 提供可恢复读探针；
  - 用探针验证未映射宏、unmap+flush 后旧翻译消失、BBM 更新后的 A/B。
- `pgtable.update-page` 覆盖六种格式的编码/更新/walk/错误语义。
- `activation.x86_64-tlb` 验证：
  - unmap + flush 后访问必须缺页；
  - BBM callback 观察到第一次 flush 时叶项 absent、第二次 flush 时已安装 B；
  - 本地 TLB 更新后读到 B，最终仍运行在新根下。

### 结果

```text
[PASS] activation.mmu-api
[PASS] activation.x86_64-cr3
[PASS] activation.x86_64-tlb
[PASS] activation.x86_64-vmalloc
mem-lab: tests passed=4 failed=0
```

`pgtable` 测试增加到 16 项。

## 6d-3：跨 CPU TLB shootdown

### 设计

- `km` 仍不包含 IPI/锁/CPU 拓扑；shootdown 属于 kt-demo 宿主。
- demo 新增：
  - `host/tlb_shootdown.c` / `include/tlb_shootdown.h`：全局请求序号、每 CPU ack、
    IPI 发送与等待；`kt_spin_lock` 串行化，handler 不取锁；
  - `host/include/arch/x86_64/tlb.h`：CR3/CR4、INVLPG、local range/all flush；
  - `host/km_tlb_demo.c`：以 boot 根表 + 静态表页池建立 0x40000000 的测试映射；
  - trap 新向量 `0xF2` 并在 handler 后 EOI。
- **根表复用**：直接以 `boot_pml4` 为根、在未使用的 0x40000000 建映射，不切换
  所有 CPU 的 CR3，也不需要重做整个内核恒等映射。
- shootdown 协议：
  - sender 先写 va/size/all，再 release 发布序号；
  - 本地执行 `INVLPG`/all flush；
  - 向所有在线其它 CPU 发固定 IPI；
  - handler acquire 序号 → 本地 flush → release ack；sender 等到全部 ack。
- 调用约束：必须在任务上下文且本地中断开启时调用（等待期间目标 CPU 靠开启中断
  处理 IPI）；不使用 irqsave spinlock，避免并发 shooter 在等待锁时关中断导致自锁。

### 测试

AP 任务先读取 0x40000000 并发布 A；CPU0 做 `km_pgtable_update_page(A→B)`，
page_ops->flush_tlb 走 IPI broadcast；AP 再次读取必须看到 B。若漏 shootdown，
AP 会继续读到旧 A 而失败。

4/8 CPU 实测：

```text
kt-demo: km-tlb shootdown PASS (cpus=4, A->B verified)
kt-demo: km-tlb shootdown PASS (cpus=8, A->B verified)
```

## 遗留限制

- 不启用 PCID；`flush_all` 通过 PGE 临时开关/CR3 重载；
- `km_pgtable_update_page` 只处理基础页叶项，大页覆盖返回 BUSY；
- 大页拆分路径沿用原有最终 flush，不在本阶段引入额外的逐级 BBM 断言；
- shootdown 以 boot 根表的单一测试 VA 验证；通用相机地址空间/引用计数仍未做；
- 该 IPI 实现依赖调用上下文的中断状态，不能从 IRQ/关中断区调用；
- 没有用户态 VMA、缺页/COW 或换页。
