# ADR 0010：用显式、调用者同步的 `km_page_cache` 提供 per-CPU 页缓存

- 日期：2026-12-17
- 状态：**采用并实现**；待学习者审查
- 关联：[页缓存契约](../page-cache-contract.md)、
  [阶段 5 契约](../stage5-contract.md)、
  [实现日志](../stage-logs/stage5-page-cache-api.md)

## 背景

阶段 5 的 demo 最初用 kt 全局 spinlock 包住每一次 `km_pmm` 调用；随后在
demo 集成层加入了 per-CPU 页缓存，把全局锁降为 refill/drain 才获取。
用户指出串行路径太慢，并确认继续把这块设计推进为 km 的正式能力。

约束仍然是：

- km 不依赖 kt，不包含 CPU spinlock/IRQ/per-CPU 实现；
- km 不知道当前 CPU，也不应该强迫宿主实现某一种锁；
- 发现的问题先在 demo 验证，再回写 km/kt；
- 锁序必须有明确注释，避免以后 OOM 回收引入 ABBA 死锁。

## 决策

1. **km 提供显式缓存对象，不提供 CPU/lock provider。**
   新增可选的 `km_page_cache`，由调用者负责同步；km 不查 CPU、不拿锁。
   每个宿主可以为每个 CPU 放一个 cache，也可以单核使用。
2. **缓存后端使用现有 `km_page_provider`。**
   PMM 通过 `km_pmm_page_provider()` 接入，buddy 也能复用；cache 只缓存
   固定 `order` 的连续页块。
3. **存储由宿主提供。** cache 不引入隐藏分配器，也不依赖 km 堆；宿主负责
   `uint64_t storage[capacity]` 的生命周期。
4. **慢路径锁序固定为 central -> cache。**
   快路径只持 cache lock；慢路径先释放 cache lock，再取 central lock，
   再取 cache lock，调用 `refill/drain`。OOM 回收同样是 central -> cache。
   禁止 cache -> central。
5. **OOM 回收归宿主。** provider 耗尽时，宿主在 central lock 下按统一锁序
   回收其它 CPU 的 cache，再重试。km 只提供 count/drain 操作，不替宿主
   决定 CPU 拓扑或回收策略。
6. **增加 `KM_ERR_EMPTY` / `KM_ERR_FULL`。** cache miss/full 是正常快路径
   信号，需要和 provider 的 `NOMEM` 或参数错误区分。
7. **不采用宿主 CPU/sync provider 的 turnkey 方案。** 那会把 CPU、抢占和
   锁语义重新带进 km 发布面，破坏“km 纯内存、无锁”的边界。将来如需
   turnkey API，可以作为独立适配层，而不是核心。

## 备选方案

- **宿主 CPU/lock provider + km 内部 per-CPU 数组**：宿主代码更少，但 km
  需要理解当前 CPU、锁嵌套和 IRQ 语义，且每个宿主必须实现复杂 port；
  与之前“CPU 锁不进 km”的决定冲突，不采用。
- **继续留在 demo 集成层**：无法复用到其他宿主，也无法为页面缓存建立
  统一测试/统计口径，不采用。
- **per-CPU PMM 分片/完全无锁**：当前中央锁只在批量 refill/drain 时获取，
  4 CPU 的 1184 次本地操作只有 25 次中央锁调用；暂不需要为消除最后的批量
  锁而引入分片或原子分配器的复杂度。

## 后果

- km 仍只有四个内存 host port，不依赖 kt/CPU；
- 宿主可以为每个 CPU 配置一个 cache，并能选择自己的锁和 OOM 策略；
- 慢路径必须遵守 central -> cache；这一点对后续页表/TLB 集成同样重要；
- cache 中的页不在 provider 统计中，宿主必须自行汇总；
- 新增 API 需要版本推进：km 从 0.1.0 到 0.2.0；
- per-CPU slab 对象缓存尚未设计，继续留到后续步骤。
