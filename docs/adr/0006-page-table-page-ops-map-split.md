# ADR 0006：页表页通过回调分配，基础页 map/unmap 拆分大页

- 日期：2026-12-17
- 状态：**采用（阶段 6b，页面粒度）**；待学习者审查
- 关联：[阶段 6b 契约](../stage6b-contract.md)、
  [阶段 6b 日志](../stage-logs/stage6b-map-unmap.md)、
  [阶段 6a ADR](0005-page-table-geometry-backends.md)

## 背景

阶段 6a 只有只读 walk 和格式后端。用户要求实现页表页分配、清零、失败
回滚、map/unmap 和大页拆分，并让 avatar-next 的所有 page walk 都能使用
统一前端。avatar-next 还包含 x86 EPT 和 AArch64 stage-2。

## 决策

1. **以基础页为 map/unmap API 的粒度。** 公共 API 是
   `km_pgtable_map_page()` / `km_pgtable_unmap_page()`；范围 API 留到后续，
   避免在没有完整事务/恢复设计前承诺大范围的原子性。
2. **页表页通过 `km_pgtable_page_ops` 注入。** 核心不绑定 PMM/buddy，也不
   假设叶子页来源；分配回调只负责提供原始表页，核心清零。这样考试/测试
   可用确定性页池，生产可接 buddy/bitmap/自定义分配器。
3. **根表由调用者拥有。** map/unmap 只分配/回收中间表；根表的分配、清零、
   对齐、销毁需要单独生命周期 API，留到下一段。
4. **map 允许拆分已有大页，但不覆盖已有基础页叶项。** 这样 VMM 可以在一
   个大页映射中安装一个 4K 特例（或把权限不同的页拆出来）；已经存在的 4K
   页则返回 `BUSY`，避免静默覆盖。拆分失败会恢复原大页叶项。
5. **unmap 回收空中间表。** 清除基础页后从低层向上检查全零表，回收后清父
   项；根表不回收。页表页回收不触碰叶页。
6. **TLB 通过回调交给调用者。** map 成功回调整体范围；unmap 清除叶后、释放
   空表前回调。真实硬件的 break-before-make、barrier、多 CPU shootdown 由
   激活阶段实现；当前只定义接口范围。
7. **补齐 EPT 和 AArch64 stage-2 格式。** EPT 按 R/W/X + large bit；AArch64
   stage-2 按 avatar-next 的 L1/L2/L3 配置（只有 L3 page 叶，IPA 32 位）。
   这样“所有页表”都在同一 geometry/decode/encode/walk/map 前端里。

## 后果

- 六种页表格式共享 page walk 和 map/unmap 核心。
- 不同格式的页大小、根表大小、索引位宽、权限模型仍由后端决定，核心只按
  geometry 操作。
- 表页分配失败和大页拆分失败可在单页 map/unmap 内回滚；跨范围的事务语义
  尚未承诺。
- 需要调用者提供 `km_pgtable_page_ops`；根表仍手工管理。
- AArch64 stage-2 遵循 avatar-next 的页映射模型，不支持 stage-2 block；
  EPT 的 cache type 字段目前只在下层 codec 做保留/默认 WB，不暴露为
  generic attrs。
- 测试可精确统计表页分配/释放、TLB 回调范围和注入 OOM，不依赖真实 PMM。

## 待定

- 范围 map/unmap 的原子性、失败日志和最大回滚量——见
  [ADR 0007](0007-range-map-unmap-root-lifecycle.md)；
- 根表创建/销毁与整棵页表树销毁——见 ADR 0007；
- page table/leaf 所有权、引用计数和 nofree/keep 标志；
- TLB shootdown 与 SMP 锁（阶段 5/6c）；
- 是否在同一 geometry 中增加 AArch64 stage-2 block 能力。
