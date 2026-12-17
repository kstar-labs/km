> 注：本文记录 page-cache API 发布时的状态；后续阶段 6 已增加 TLB/BBM、shootdown、vmalloc 和跨 CPU 集成，当前计数/版本以 README 与最新契约/发布记录为准。

# 阶段 5 日志：`km_page_cache` API、锁序与 OOM 回收

- 日期：2026-12-17
- 状态：**PMM page-cache API 已实现并接入 demo；per-CPU slab 待做**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [页缓存契约](../page-cache-contract.md)、
  [阶段 5 契约](../stage5-contract.md)、
  [ADR 0010](../adr/0010-explicit-page-cache-layer.md)、
  [上一轮日志](stage5-percpu-cache.md)

## 1. 用户决定

用户确认采用“显式 `km_page_cache`，宿主负责 CPU/锁/回收”的方案，并要求把
锁序问题在注释里写清楚。

## 2. km 侧实现

新增：

- `include/km/page_cache.h`、`kernel/page_cache.c`；
- 公共头 `km/km.h` 纳入 page_cache；
- `KM_ERR_EMPTY`、`KM_ERR_FULL` 状态码；
- 5 项 `page_cache.*` 测试；
- `make test-page-cache`，并加入 `test-all`。

API 能力：

- 固定 `provider`/`order`/`capacity`/`refill_batch`，宿主提供 storage；
- `pop/push` 是本地快路径；
- `refill/drain` 调用 provider，要求调用者同时串行化 cache 和 provider；
- cache 无内部锁，不使用 CPU id，不依赖 kt；
- 统计包含 cached/refill/drain/empty/full miss；
- page cache 使用 `km_page_provider`，PMM/buddy 可以共享后端。

公共头和源实现里都详细写了锁序：

```text
快路径：cache lock -> pop/push -> cache unlock
慢路径：cache lock 先释放 -> central lock -> cache lock -> refill/drain
```

另外禁止 cache -> central，避免和 OOM 时 central -> other cache 回收路径
形成 ABBA 死锁。

## 3. demo 接入调整

`task_lab_demo/kt-demo`：

- 删除手写 `km_demo_pcache`，改为 `km_page_cache` + `km_page_provider`；
- 每个 CPU 有 32 块 storage，refill batch 16；
- fast path 只锁当前 CPU cache；
- alloc/free 的慢路径先释放 cache lock，再按 central -> cache 取锁；
- `km_demo_reclaim_other_caches()` 在 central lock 下逐个锁其它 cache，
  drain 后重试本地 refill；
- `km_demo_verify()` 也用 central -> cache 顺序读统计；
- 新增真实 OOM 测试：填满其它 CPU cache，拿走中央 PMM 全部剩余页，在
  CPU0 cache 为空时分配，确认能回收其它 cache 并成功分配；
- OOM 测试最后归还全部页，检查 provider 统计恢复。

没有修改 kt 单头；宿主继续用 kt 的 per-CPU/index/lock/preempt 接口。

## 4. 验证结果

mem-lab：

```text
make test-page-cache  → 5 项 page_cache.* 通过
make test-all         → 全部测试 + 单头检查通过
make check-single-header → OK (17 public headers, 1 private, 11 sources)
```

任务 demo，km 0.2.0：

```text
SMP=1:
  kt-demo: km-pmm ops=148 free=1024 refills=3 central_calls=7 remote_free=1
  kt-demo: km-oom skipped (single CPU)
  kt-demo: PASS

SMP=4:
  kt-demo: km-pmm ops=592 free=1024 refills=12 central_calls=25 remote_free=4
  kt-demo: km-oom held=928 PASS
  kt-demo: PASS

SMP=8:
  kt-demo: km-pmm ops=1184 free=1024 refills=24 central_calls=49 remote_free=8
  kt-demo: km-oom held=800 PASS
  kt-demo: PASS
```

## 5. 设计点

- `km_page_cache` 不提供任何 CPU/锁回调，保持 km 纯内存、无锁边界；
- 慢路径的 central -> cache 锁序是后续 OOM 回收和页表/TLB 并发的共同基础；
- cache 统计与 provider 统计分离，页面总数需要宿主汇总；
- OOM 回收的策略（回收哪个 CPU、回收多少）属于宿主，km 只提供 drain/count；
- `refill` 部分成功时返回 `KM_OK`，完全没补到才返回 provider 错误；
- `refill` 在 cache 满时返回 `KM_ERR_FULL`，并且不访问 provider。

## 6. 当前限制与下一步

- 只做页缓存；per-CPU slab 对象缓存未做；
- 中央 PMM 仍由宿主单锁串行化，但批量 refill/drain 才进入；
- 页表 map/unmap/range 并发、TLB 和 per-CPU TLB 批次仍待做；
- 下一步：buddy/slab 的 cache 接入、删中央锁负向验证、页表并发；
- 若后续需要 turnkey MP API，可在外层加适配器，不把 CPU/lock 语义塞回 km。
