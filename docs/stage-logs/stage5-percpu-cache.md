> 注：本文是阶段 5 per-CPU 页缓存原型的当时快照；后续 TLB/BBM/shootdown 已在阶段 6 完成。

# 阶段 5 日志：kt-demo per-CPU 页缓存、远端释放与缓存边界

- 日期：2026-12-17
- 状态：**PMM per-CPU 页缓存原型完成；buddy/slab、页表并发、TLB 仍待做**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 5 契约](../stage5-contract.md)、
  [上一轮日志](stage5-kt-stb-release.md)、
  [ADR 0009](../adr/0009-km-stb-kt-integration.md)
- 后续：集成层的 per-CPU cache 已按
  [ADR 0010](../adr/0010-explicit-page-cache-layer.md) 提升为 km 的
  `km_page_cache` API，demo 慢路径改为 central -> cache 并增加 OOM 回收；
  见 [page-cache API 日志](stage5-page-cache-api.md)。

## 1. 用户输入

用户移动整理了 `task_lab_demo` 的文件，并要求先把 demo 编译过，然后在 demo 中
开始实现 SMP 需求，理由是“串行太慢了”。demo 用来测试 kt/km 库；发现库的问题
可以直接在 demo 的单头里修，修好后再回 kt/km 工程修改。

## 2. 文件布局调整

`task_lab_demo/kt-demo` 当前布局：

```text
host/include/kt.h              kt STB 单头（原 kt/kt.h）
host/include/km.h              km STB 单头（原 km/km.h）
host/kt_impl.c                 KT_IMPLEMENTATION
host/km_impl.c                 KM_IMPLEMENTATION
host/port/x86_64/km_host.c     km host port（原 host/km_host.c）
host/demo_main.c               kt demo + km per-CPU cache 测试（原 host/km_demo.c 已并入）
host/include/km_demo.h         km 测试接口
```

Makefile、`make update-km` 和 include 路径已随上布局调整；之前错误地把
`host/km_demo.c` 和旧的 `host/km_host.c` 留在构建里，已修正。
`make update-km` 现在把新单头覆盖到 `host/include/km.h`。

## 3. 从外部全局锁到 per-CPU 页缓存

原实现每次 `km_pmm_alloc_pages()` / `km_pmm_free_pages()` 都在
`km_demo_lock` 全局锁内执行。新实现把这个策略换成：

- 每个 CPU 一个 32 页的本地 cache；每次从中央 km PMM 补 16 页；
- 本地 cache 有独立的 kt spinlock；热路径只锁本 CPU cache；
- 只有 cache 空、cache 满、远端释放准备/最终 drain 才进入
  `km_demo_central_lock`；
- 锁序固定为 `local cache lock -> central lock`，且没有任何反向获取；
- 取 CPU 索引前先 `kt_preempt_disable()`，确保读 `kt_port_this_cpu()` 与加
  本地锁之间不迁移；
- 中央 km PMM 仍然无内部锁，仍由外部 `km_demo_central_lock` 串行化。

测试覆盖：

- **远端释放**：BSP 初始化时向中央 PMM 申请每个 CPU 一页；各 CPU 的 worker
  启动时先释放对应页（SMP>1 时这些页由别的 CPU 分配）。
- **cache 空/满**：主循环 100 次 alloc/free 后，每个 worker 额外持有 48 页再
  释放，覆盖 refill、满 cache drain 和空 cache。
- **最终 drain**：worker 退出前归还本地 cache；controller join 后检查每个
  cache 清空、远端页全部消费、中央 PMM 的 free/allocated 统计恢复。
- **统计边界**：本地 cache 中的页单独计数；中央 PMM 统计只在 drain 后恢复。
  `km_pmm_get_stats()` 本身仍不知道集成层 cache 中的页。

没有改动 kt 或 km 的单头；当前没有发现需要回写 kt/km 库的 bug。
`km` 的单头仍然没有 CPU/spinlock/per-CPU 代码。

## 4. 验证结果

`task_lab_demo/kt-demo`（x86_64, QEMU/KVM）：

```text
SMP=4:
  kt-demo: km 0.1.0, pmm pages=1024 free=1024
  kt-demo: km-pmm ops=592 free=1024 refills=12 central_frees=196 central_calls=25 remote_free=4
  kt-demo: km PASS
  kt-demo: counter=400, workers=4, timer_oneshot=1
  kt-demo: PASS

SMP=8:
  kt-demo: km-pmm ops=1184 free=1024 refills=24 central_frees=392 central_calls=49 remote_free=8
  kt-demo: km PASS
  kt-demo: counter=800, workers=8, timer_oneshot=1
  kt-demo: PASS
```

`central_calls` 是进入中央锁的次数。4 CPU 下 592 次本地分配和 592 次释放只
触发 25 次中央锁获取；如果每个 alloc/free 都抢全局锁，则是约 1184 次。

## 5. 发现与当前限制

- 8 CPU 的一次失败实际上是测试命令没有把 `SMP=8` 传给 `run.sh`，QEMU 仍按
  默认 4 vCPU 启动；正确传参后 8 CPU 通过，不是 kt/km 的 bug。
- 中央 km PMM 仍然由单个外部锁串行化；当前优化的是把全局锁从每次操作降到
  批量 refill/drain。真正内部并发的 PMM 或更大的分布式策略仍待设计。
- per-CPU cache 仍是 demo 集成层实现，不是 km 发布 API；若要提升为 km 可选
  cache，需要先设计 kt-independent 的 CPU/sync 提供者或显式 cache 对象。
- buddy/slab、页表并发、TLB shootdown 未做；删掉中央锁的负向验证未做。

## 6. 下一步

- buddy/slab 的 SMP 压力和 per-CPU cache 设计；
- 中央锁删除/错误实现负向验证；
- 评估是否把页缓存提升为 km 的可选 API；
- 页表 map/unmap/range 的 kt 侧锁和 TLB shootdown。

## 7. 本轮文件

- `task_lab_demo/kt-demo/host/demo_main.c`（km 测试与 per-CPU cache）
- `task_lab_demo/kt-demo/host/include/km_demo.h`
- `task_lab_demo/kt-demo/host/port/x86_64/km_host.c`
- `task_lab_demo/kt-demo/Makefile`、`run.sh`、`README.md`
