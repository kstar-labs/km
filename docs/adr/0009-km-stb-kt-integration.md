# ADR 0009：km 以 STB 单头发布，集成验证在 kt-demo x86

- 日期：2026-12-17
- 状态：**采用**；待学习者审查
- 关联：[阶段 5 契约](../stage5-contract.md)、
  [阶段 5 日志](../stage-logs/stage5-kt-stb-release.md)、
  [kt-demo](../../../task_lab_demo/kt-demo/README.md)
- 后续：[ADR 0010](0010-explicit-page-cache-layer.md) 把集成层的 per-CPU 页
  缓存提升为 km 的显式 `km_page_cache` API；本文保留 STB/宿主边界的决策。

## 背景

阶段 5 起初在 km 内核目录引入了 spinlock、IRQ save/restore、CPU id 和
per-CPU 索引。用户指出这些属于 CPU 运行时，不属于内存模块，不希望随 km
发布；并明确：

- km 绝不依赖 kt；
- 阶段 5 使用已有的 kt 库；
- 不拿 km 的代码到 kt 仓库里改；
- 在 `task_lab_demo` 的 x86 demo 中集成、使用和修问题，修好后再回到
  mem-lab/km 或 kt 修复并迭代发布。

## 决策

1. **km 保持纯内存、无锁、架构无关。** 发布面是 `include/km/`、`kernel/`、
   `backends/`；不包含 CPU spinlock、IRQ、per-CPU 或 kt 依赖。
2. **STB 单头是 km 的模块边界。** `make single-header` 生成
   `build/single-header/km.h`；`make check-single-header` 在 `-nostdinc` 下
   用最小 host stub 验证独立编译/链接。
3. **kt-demo 是集成试验场。** `task_lab_demo/kt-demo` 以 vendored 发布头
   `host/include/km.h` 使用 km；不修改 task-lab/kt 源仓库。demo 以
   `host/km_impl.c` 作为唯一 `KM_IMPLEMENTATION` TU，并以 `libkm.a` 独立归档。
4. **并发由 kt 提供，先做外部串行化，再做集成层 per-CPU 缓存。** demo 最初
   用 `kt_spin_lock_irqsave` 包住每次 km 调用；PMM 随后改为 per-CPU 页缓存：
   热路径只拿本 CPU cache lock，只有 refill/drain/满 cache 才进入中央 PMM 锁。
   km 内部仍不加锁。PMM 在 4/8 CPU 上已验证，含远端释放和缓存边界；buddy/slab、
   页表锁和 TLB shootdown 后续逐步补。
5. **5a-1 CPU 原语从当前树撤回。** git 历史/tag 作为被否决原型保留；当前
   文档与发布面不包含。
6. **回写规则。** demo 中先验证修复；如果是 km 算法/发布面的问题，回 mem-lab
   改并重新生成单头；如果是 kt/host 的问题，回对应仓库修复。不在 demo
   之外偷偷复制第二份 km 源码。

## 后果

- km 可独立在 mem-lab 测试并通过单头被其它宿主消费；
- kt 的参考 demo 能直接验证 km 与真实 SMP 任务/锁的配合，不污染 kt 发布面；
- km 当前不是内部线程安全的，调用者必须串行化；per-CPU 页缓存是 demo 集成
  层优化，不是 km 的发布 API；
- 当前中央 PMM 仍由单个外部锁串行化；per-CPU cache 把每次操作抢锁降为批量
  refill/drain 时才抢锁；
- 单头生成器需要处理跨源 file-local static 重名；未来新增 static 对象冲突
  需要扩展并对单头做编译检查；
- per-CPU 缓存若留在 km，需要可注入 sync/CPU provider 或显式缓存对象；不能
  把 CPU 锁重新塞回 km 发布面；
- TLB/per-CPU 状态和 shootdown 继续留在 kt/demo 侧。
