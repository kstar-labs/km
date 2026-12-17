# 阶段 5 契约：并发与 per-CPU（STB + kt-demo + `km_page_cache`）

> 状态：**`km_page_cache` API 已实现（km 0.2.0）；kt-demo 已接入并验证
> per-CPU 页缓存、远端释放、缓存边界和 OOM 回收（4/8 CPU）。跨 CPU TLB
> shootdown 已在阶段 6d-3/0.3.0 完成；buddy/slab、去锁负向验证和页表并发
> 仍待做。**
> 旧 5a-1（在 km 内实现 CPU spinlock/IRQ/per-CPU）已从当前树撤回，git 历史保留。
> 关联：[ADR 0009](adr/0009-km-stb-kt-integration.md)、
> [ADR 0010](adr/0010-explicit-page-cache-layer.md)、
> [页缓存契约](page-cache-contract.md)、
> [STB/集成日志](stage-logs/stage5-kt-stb-release.md)、
> [per-CPU cache 原型日志](stage-logs/stage5-percpu-cache.md)、
> [page-cache API 日志](stage-logs/stage5-page-cache-api.md)、
> [kt-demo](../../task_lab_demo/kt-demo/README.md)。

## 1. 边界

```text
             km（发布模块，纯内存）
             - 不依赖 kt；无 CPU spinlock / IRQ / per-CPU / scheduler 代码
             - km_page_cache 无内部锁、不知道当前 CPU
             - 调用者负责 cache 和 provider 的串行化
                         │
                         │ STB 单头 km.h
                         ▼
          task_lab_demo/kt-demo（x86_64 SMP 演示宿主）
             - kt 提供 SMP、spinlock/preempt、per-CPU、IPI、时间
             - host/include/km.h 是 vendored STB 发布头
             - host/km_impl.c 定义 KM_IMPLEMENTATION
             - host/port/x86_64/km_host.c 提供四个 km host port
             - host/demo_main.c 管理 CPU->cache 映射、锁、中央 PMM lock、
               OOM 回收和 kt 任务/锁集成
             - 后续：buddy/slab、页表锁和 TLB shootdown 在这里先验证
```

km 不 include kt、不链接 kt、不使用 kt 类型；kt 也不 include km。两边只在
kt-demo 的宿主/测试代码里相遇。task-lab/kt 的源仓库不因 km 集成而修改。

## 2. 迭代流程

1. 在 mem-lab 改 `include/km` / `kernel` / `backends`，跑现有测试；
2. `make check-single-header` 生成并独立编译/链接 `build/single-header/km.h`；
3. 把新发布头覆盖到 `task_lab_demo/kt-demo/host/include/km.h`（demo 中可直接
   `make update-km`）；
4. 在 `task_lab_demo/kt-demo` 跑 `make clean && make && make run`；
5. 在 demo 暴露问题：demo 侧临时修法后，再回 mem-lab/km 或 kt 修复并重新
   发布；不在 kt 仓库中长期保留对 km 源码的复制。

## 3. 阶段拆分

| 子步骤 | 内容 | 状态 |
|---|---|---|
| **5-kt-1** | 撤回 km 内 CPU 原语；STB 单头工具/独立检查；kt-demo 集成和烟测 | **完成** |
| **5-kt-2** | PMM per-CPU 页缓存、远端释放、缓存边界、OOM 回收；4/8 CPU | **完成（PMM）** |
| **5-kt-3** | 删除中央锁的负向验证（确认压力测试真的能抓到错误） | 待做 |
| **5-kt-4** | 页表 map/unmap/range 的 kt 侧锁；销毁/失效路径 | 待做 |
| **5-kt-5** | per-CPU slab 对象缓存；PMM page-cache 已提升为 km API | **PMM API 完成；slab 待做** |
| **5-kt-6** | per-CPU TLB 批次、跨 CPU shootdown 的 kt 集成 | **部分：6d-3 已做单 VA 跨 CPU shootdown；批次/更广地址空间仍后续** |

buddy/slab 的 per-CPU 缓存设计仍待做；本阶段的 `km_page_cache` 是页/页块缓存，
不是 slab 对象缓存。

## 4. STB 单头发布

- 生成器：`tools/amalgamate.py`；
- 输出：`build/single-header/km.h`；
- 当前生成 19 个公共头、1 个内部头、13 个源文件；
- `make check-single-header` 在 `-nostdinc` 下用最小 host stub 编译并链接；
- 生成器拒绝非模块 include，并用私有 `KM_AMALGAM_*` 宏处理单 TU 下的部分
  file-local static 函数重名；模块化构建不受影响；
- km 的宿主服务仍是四个内存相关函数；`km_page_cache` 不增加 host port；
- STB 用法：

```c
/* 恰好一个翻译单元 */
#define KM_IMPLEMENTATION
#include "km.h"

/* 其它翻译单元 */
#include "km.h"
```

## 5. `km_page_cache` 与 kt-demo 集成

`km_page_cache` 是阶段 5 新增的可选层，详细契约见
[页缓存契约](page-cache-contract.md) 和 [ADR 0010](adr/0010-explicit-page-cache-layer.md)。

- 一个 cache 绑定一个 `km_page_provider`、一个 `order`；
- 宿主提供 `uint64_t storage[capacity]`；
- cache 无内部锁、无 CPU id；
- 快路径 `pop/push` 只要求串行化 cache；
- 慢路径 `refill/drain` 要求同时串行化 cache 和 provider；
- 快路径只拿 cache lock；慢路径固定 **central -> cache**，禁止
  cache -> central，以避免 OOM 回收时 ABBA 死锁；
- 中央 PMM 耗尽时，宿主在 central lock 下回收其它 CPU cache，再重试本地
  refill；OOM 策略属于宿主，不属于 km。

kt-demo 当前布局：

- `host/include/km.h`：vendored STB 发布头；
- `host/include/kt.h`：vendored kt STB 单头；
- `host/km_impl.c`：唯一 `KM_IMPLEMENTATION` 翻译单元，归档为
  `build/libkm.a`；
- `host/port/x86_64/km_host.c`：四个 km host port；identity map；
- `host/demo_main.c`：kt demo、per-CPU cache 映射、锁、OOM 回收与测试；
- `host/include/km_demo.h`：controller/worker 调用接口。

当前测试：

- 每个 CPU 32 块 cache，refill batch 16，order 0；
- 快路径只锁当前 CPU cache；慢路径 `central -> cache`；
- BSP 预分配每个 CPU 一页；worker 在自己的 CPU 上释放，覆盖远端释放；
- 主循环 100 次后额外持有 48 页再释放，覆盖 refill、满 cache drain、空 cache；
- controller 在 join 后检查 cache 清空、远端页全部消费、中央 PMM 统计恢复；
- OOM 测试填满 CPU1..N-1 cache、拿走中央 PMM 剩余页，在 CPU0 cache 为空时
  分配，验证 `km_demo_reclaim_other_caches()` 走 central -> cache 顺序回收
  并成功分配，最后归还所有页；
- OOM 测试在单 CPU 上跳过。

4 CPU 输出（km 0.2.0）：

```text
kt-demo: km-pmm ops=592 free=1024 refills=12 central_calls=25 remote_free=4
kt-demo: km-oom held=928 PASS
```

8 CPU 输出（km 0.2.0）：

```text
kt-demo: km-pmm ops=1184 free=1024 refills=24 central_calls=49 remote_free=8
kt-demo: km-oom held=800 PASS
```

`central_calls` 是进入中央锁的次数。4 CPU 下 592 次本地 alloc 和 592 次本地
free 只有 25 次进入中央锁：1 次初始远端页准备 + 每 CPU 的 3 次 refill、
2 次满 cache drain 和 1 次 finish drain，共 4 × 6 = 24 次。

## 6. 验证

```text
mem-lab:
  make test-page-cache     → 5 项 page_cache.* 通过
  make check-single-header → OK (19 public, 1 private, 13 sources)
  make test-all            → 全部测试 + 单头检查通过

kt-demo x86_64, 4 CPUs:
  make clean && make SMP=4
  make run SMP=4           → km-pmm ops=592 free=1024 refills=12 central_calls=25 ...
                             km-oom held=928 PASS
                             kt-demo: PASS

kt-demo x86_64, 8 CPUs:
  make clean && make SMP=8
  make run SMP=8           → km-pmm ops=1184 free=1024 refills=24 central_calls=49 ...
                             km-oom held=800 PASS
                             kt-demo: PASS
```

注意：`run.sh` 默认 `SMP=4`；直接运行 `sh run.sh` 时必须传入与内核编译一致的
`SMP`，否则会出现“内核编译 8 CPU、QEMU 只给 4 vCPU”的假失败。应使用
`make run SMP=8`。

## 7. 后续验收目标

- buddy/slab 的 SMP 压力与 per-CPU 缓存设计；
- 去掉中央锁时压力测试必须失败（负向验证）；
- 页表并发和 TLB shootdown 的 kt 集成有明确锁/失效契约；
- per-CPU slab 对象缓存、统计口径和回灌策略；
- 任何在 demo 中发现的修复都要能追溯回 mem-lab/km 或 kt，再重新发布。
