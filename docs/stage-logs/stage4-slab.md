# 阶段 4 日志：slab/kmalloc 对象分配器

- 日期：2026-12-17
- 状态：**完成**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 4 契约](../stage4-contract.md)、
  [阶段 4 ADR](../adr/0004-slab-page-provider-choice.md)

## 1. 协作方式与用户问题

延续“AI 写实现、学习者审查”的协作。用户问：“将来用户可以选择使用
buddy/slab 吗？” 本阶段将其落实为两层选择：

- 页层：`km_pmm` / `km_buddy` 可直接使用；
- 对象层：`km_slab` 可选，并通过 `km_page_provider` 选择页后端；
- 提供 buddy 和 bitmap 两个适配器，用户也可写自定义 provider。

## 2. 实现内容

- `include/km/page_provider.h`、`kernel/page_provider.c`：
  - `struct km_page_provider`（ctx、max_order、alloc_order、free_order）；
  - `km_buddy_page_provider()` / `km_pmm_page_provider()` 适配器；
- `include/km/slab.h`、`kernel/slab.c`：
  - 固定 size class 16..2048，最小 16 字节对象对齐；
  - 每 slab 一个 arena 描述符、每对象位图、freelist 后继数组；
  - partial/full slab 管理；empty slab 在最后一个对象释放时同步还页；
  - 大对象 `>2048` 按 order 回退页后端；大对象记录带 freed tombstone；
  - `kfree` 风格释放通过扫描活跃 slab/大对象元数据校验，不 dereference
    任意用户指针；
  - 分配不清零对象内容；对象页经 `km_host_phys_to_virt` 映射为返回地址；
  - 元数据布局：state + slab descriptors + bitmaps + freelist next +
    large records，16 字节对齐；
  - 12 项测试覆盖各 class、复用、空 slab 还页、错误释放、大对象、
    tombstone、两个页后端、OOM 和随机压力；
- 底座在 boot 保留候选中加入 `null-page`（PA 0），确保对象地址不为 NULL；
- 阶段 2/3 的 PMM/buddy 代码未改，只通过 provider 被 slab 复用；
- `test-slab` 纳入 `test-all`。

## 3. 测试

```text
[PASS] slab.metadata-size
[PASS] slab.init-errors
[PASS] slab.classes
[PASS] slab.empty-return
[PASS] slab.reuse
[PASS] slab.slab-capacity
[PASS] slab.free-errors
[PASS] slab.large
[PASS] slab.large-capacity
[PASS] slab.provider-pmm
[PASS] slab.oom
[PASS] slab.stress
mem-lab: tests passed=12 failed=0
mem-lab: PASS
```

回归：

- `make test`：8 项底座测试通过（新增 null-page 保留断言）；
- `make test-pmm`：15 项通过；
- `make test-buddy`：13 项通过；
- `make test-all`：包含 `test-pmm`/`test-buddy`/`test-slab`，全部通过；
- 当前沙箱 KVM 仍不可用，测试在 TCG 下完成。

## 4. 设计决定

- 对象元数据全部在调用者 arena，不放在对象页里；因此不访问对象页也能验证
  指针/位图/freelist。
- 空 slab 不缓存：阶段 4 不做 shrink/reclaim 缓存策略，最后一个对象释放即
  还页；这使“所有对象释放后页账本归零”可直接验证，但高频单对象分配会有抖动。
- 大对象释放记录保留为 tombstone；记录表满时优先回收 tombstone，页由页后端
  收回。
- 阶段 4 不提供 per-cache API；后续如果专用对象需要构造函数/析构函数，再讨论
  `kmem_cache` 风格接口。
- 对象地址依赖宿主 direct map，因此底座补 null-page 保留。
  - 如果自定义 provider 返回 PA 0，slab 在映射为 NULL 时会把页还回并返回
    NOMEM；宿主应像底座一样保留 PA 0。

## 5. 当前限制

- 单核、无锁、非 IRQ；
- 无 per-CPU 缓存、后台 shrink/reclaim、NUMA；
- 空 slab 不缓存；
- 无 per-cache API、无构造函数/析构函数、无 redzone/KASAN/KFENCE；
- 大对象的最大对齐只有页对齐；
- `kfree` 扫描与活跃 slab 数线性相关；
- double-free 跨复用不能可靠检测；大对象 tombstone 在记录槽复用后失效；
- 最后一个对象释放导致 slab 归还后，同一指针再次释放按未归属指针拒绝；
  若页已复用属于跨复用检测限制。

## 6. 下一步

阶段 5：并发与 per-CPU。先让页层/slab 在 SMP、自旋锁、关中断和远端释放下
保持账本/不变量正确，再引入 per-CPU 缓存；不能提前把并发问题藏进阶段 4。
