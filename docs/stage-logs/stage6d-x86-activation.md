# 阶段 6d 日志：x86_64 单核真实激活

- 日期：2026-12-17
- 状态：**历史里程碑：6d-1 完成；后续 6d-2/3 也已完成**
- 说明：本文保留 6d-1 当时的实现与计数；最新状态见
  [阶段 6d 契约](../stage6d-contract.md) 和
  [6d-2/3 日志](stage6d-tlb-bbm-shootdown.md)。
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 6d 契约](../stage6d-contract.md)、
  [ADR 0011](../adr/0011-mmu-activation-tlb-ops.md)

## 1. 用户决定

用户要求下一阶段做“真实激活 + TLB”，并明确：

- 激活/TLB 是一个阶段，不把 CR3/根寄存器激活与
  break-before-make/barrier/shootdown 拆成不同阶段；
- 先做 x86_64 单核激活（当前底座最容易真实回归）；
- 再加本地 TLB 失效、break-before-make；
- 最后做跨 CPU shootdown。

## 2. 本轮实现

新增通用接口：

- `include/km/mmu.h`：`km_mmu_ops`、`km_mmu_activate()`、
  `km_mmu_flush_range()`、`km_mmu_flush_all()`、`km_mmu_barrier()`；
- `kernel/mmu.c`：薄封装，不依赖架构；
- `include/km/km.h` 纳入 mmu 头。

新增 mem-lab x86_64 宿主实现：

- `include/arch/x86_64/mmu.h`：CR3/CR4、INVLPG、MFENCE；
- `arch/x86_64/mmu.c`：`arch_x86_64_native_mmu`；
- 只支持普通 x86_64 4-level；EPT 等格式返回 `KM_ERR_UNIMPLEMENTED`；
- `flush_range` 逐页 INVLPG；`flush_all` 通过 PGE 临时开关或 CR3 重载；
- 没有增加 km 必需 host port，也没有修改 kt。

新增测试：

- `tests/activation_tests.c`；
- `make test-activation`，纳入 `test-all`；
- `activation.mmu-api`：接口参数检查、拒绝 EPT、失败不修改 CR3；
- `activation.x86_64-cr3`：km 构造根表、16 MiB 恒等映射、0x40000000
  非恒等测试页、真实 CR3 激活、新根下代码/栈/读写验证、TLB 原语 smoke。

## 3. 验证结果

```text
[PASS] activation.mmu-api
[PASS] activation.x86_64-cr3
mem-lab: tests passed=2 failed=0
mem-lab: PASS
```

单头检查：

```text
single header: OK
18 public headers, 1 private headers, 12 sources
```

测试结束时新根保持激活，test runner 总结和 QEMU 退出路径都通过新根执行。
这证明不是只做数据结构测试，而是真实硬件翻译路径。

## 4. 关键设计

- `km_mmu_ops` 只处理当前 CPU/宿主的根激活和本地 TLB；跨 CPU shootdown
  留到 6d-3；
- `activate` 在失败时必须不改变当前根；x86 实现先校验格式/对齐再写 CR3；
- x86 `flush_all` 在启用 PGE 时通过临时关闭 PGE 处理 global TLB 项；
- 当前 x86 实现不支持 PCID/ASID/VMID；
- 根表被激活时不能销毁，仍由宿主保证；后续需要显式激活状态/引用计数；
- 没有把架构指令放进 km 发布核心或单头。

## 5. 当前限制

- 本地 TLB 失效目前只做 smoke，没有“旧翻译必须不可见/必须触发 #PF”的负向
  测试；
- break-before-make 还没有可替换有效 PTE 的更新 API 和对应测试；
- 跨 CPU shootdown、IPI 确认、激活状态跟踪未做；
- EPT/Stage-2/G-stage 的根激活接口尚未实现；
- `km` 版本暂升为 0.3.0（开发中），尚未为 6d 打 tag。

## 6. 下一步

1. 6d-2：增加可替换映射/权限的 API 或明确宿主更新契约，用真实 #PF 探针验证
   本地 TLB 失效与 break-before-make/barrier；
2. 6d-3：在 kt-demo/SMP 宿主中实现跨 CPU shootdown，并明确页表页回收前的
   同步顺序；
3. 之后回到 vmalloc/VA 区域与更高层缺页设计。
