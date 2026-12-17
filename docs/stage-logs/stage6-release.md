# 阶段 6 完成与 km 0.3.0 发布记录

- 日期：2026-12-17
- 版本：`km 0.3.0`
- 标签：`km-0.3.0`
- 状态：阶段 6（6a/6b/6c/6d + vmalloc）完成

## 交付

- 激活/TLB：`km_mmu_ops` + x86_64 本地激活/TLB 宿主实现；
- 本地 TLB/BBM：`km_pgtable_update_page`、两阶段 flush、#PF 探针对应真实负向
  断言；
- 跨 CPU shootdown：kt-demo 的 IPI + ack + kt 任务验证，4/8 CPU 均通过；
- vmalloc：`km_vmalloc` VA/guard/非连续页映射层及 5 项测试；
- STB 单头：19 个公共头、1 个私有头、13 个源文件；四个必需 host port 不变；
- demo：`host/include/km.h` 更新为 km 0.3.0；新增 TLB shootdown 回归和宿主
  IPI 模块；`kt-demo` 4/8 CPU 输出 `km-tlb shootdown PASS`。

## 验证

```text
mem-lab: 8 + 15 + 13 + 12 + 16 + 5 + 4 + 5 项测试通过
  (base/pmm/buddy/slab/pgtable/page-cache/activation/vmalloc)
make check-single-header: OK (19 public, 1 private, 13 sources)
make check-core-independence: OK
kt-demo SMP=4: km 0.3.0, km-tlb shootdown PASS, kt-demo: PASS
kt-demo SMP=8: km 0.3.0, km-tlb shootdown PASS, kt-demo: PASS
```

## 发布说明

- `km` 核心仍架构无关、无 kt、无锁；激活/TLB/IPI 由宿主实现；
- 当前激活后端只覆盖 x86_64 普通 4-level；EPT/AArch64 stage-2/RISC-V G-stage
  的根寄存器激活和 IPI 仍为后续；
- PCID/ASID/VMID、用户 VMA/缺页/COW、cache 属性、大页 vmalloc 未包含；
- 上一个发布：`km-0.2.0`（page cache）；本次发布：`km-0.3.0`。
