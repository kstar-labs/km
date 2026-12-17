# 阶段 6 日志：`km_vmalloc` VA 区域管理

- 日期：2026-12-17
- 状态：完成，随 km 0.3.0 发布
- 关联：[`km_vmalloc` 契约](../vmalloc-contract.md)、
  [ADR 0012](../adr/0012-explicit-vmalloc-layer.md)、
  [阶段 6 发布记录](stage6-release.md)

## 实现

- 新增 `include/km/vmalloc.h`、`kernel/vmalloc.c`，加入 `km/km.h` 与 STB 单头；
- 宿主提供 root、`page_ops`、order-0 `provider`、attrs、VA 范围/guard、
  metadata 位图；vmalloc 不拥有这些对象；
- first-fit 分配连续 VA，逐页申请非连续物理页，map_page 建立映射；
- guard 页始终不映射，也不计入返回 size；
- 分配失败（provider/页表）回滚已建映射、归还叶页、清位图；
- free 校验位图、起始边界、数据页映射和 guard 未映射后逐页 unmap；
  `flush_tlb` 返回后才归还叶页；
- 统计 allocations/frees/live/mapped/reserved/failed；
- 测试框架新增 `selftest=vmalloc` 和 `make test-vmalloc`。

## 测试（5 项）

```text
[PASS] vmalloc.init-errors
[PASS] vmalloc.alloc-guard
[PASS] vmalloc.rollback
[PASS] vmalloc.reuse
[PASS] vmalloc.stress
mem-lab: tests passed=5 failed=0
```

`activation.x86_64-vmalloc` 进一步在活动 x86 根下验证：

- vmalloc 映射的物理页不连续；
- 通过虚拟地址读写 provider 页；
- guard 页触发 #PF；
- free 后数据页和 guard 页均不可访问；
- 页表页释放回池，metadata 清零。

## 已知边界

- 仅 order-0 叶页；无大页；
- free 需要与 alloc 相同的 va/size；
- 无根表所有权、无 destroy、无大页 vmalloc；
- 无 cache 属性/NUMA/按需分页/用户 VMA。
