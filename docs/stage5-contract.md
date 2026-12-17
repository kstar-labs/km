# 阶段 5 契约：并发与 per-CPU（STB + kt-demo 集成版）

> 状态：**STB 单头、kt-demo 集成、PMM per-CPU 页缓存（4/8 CPU）、远端释放和
> 缓存边界压力已完成（2026-12-17）；buddy/slab、页表并发、TLB 等仍待做。**
> 旧 5a-1（在 km 内实现 CPU spinlock/IRQ/per-CPU）已从当前树撤回，git 历史保留。
> 关联：[ADR 0009](adr/0009-km-stb-kt-integration.md)、
> [STB/集成日志](stage-logs/stage5-kt-stb-release.md)、
> [per-CPU 页缓存日志](stage-logs/stage5-percpu-cache.md)、
> [kt-demo](../../task_lab_demo/kt-demo/README.md)。

## 1. 边界

```text
             km（发布模块，纯内存）
             - 不依赖 kt
             - 无 CPU spinlock / IRQ / per-CPU / scheduler 代码
             - 无锁：调用者负责串行化
                         │
                         │ STB 单头 km.h
                         ▼
          task_lab_demo/kt-demo（x86_64 SMP 演示宿主）
             - kt 提供 SMP、spinlock/preempt、per-CPU、IPI、时间
             - host/include/km.h 是 vendored STB 发布头
             - host/km_impl.c 定义 KM_IMPLEMENTATION
             - host/port/x86_64/km_host.c 提供 km_host_*（panic/log/phys<->virt）
             - host/demo_main.c 用 kt 做 per-CPU 页缓存和中央 PMM 外部锁
             - 后续：buddy/slab 并发、页表锁和 TLB shootdown 在这里先验证
```

km 不 include kt、不链接 kt、不使用 kt 类型；kt 也不 include km。两边只在
kt-demo 的宿主/测试代码里相遇。

task-lab/kt 的源仓库不因 km 集成而修改。若在 demo 中发现 kt 侧问题，先在
demo 中验证修法，再回写 kt；km 侧问题回 mem-lab 修复并重新发布。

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
| **5-kt-2** | kt 宿主中的 PMM SMP 压力；per-CPU 页缓存、远端释放、缓存边界 | **PMM 完成；buddy/slab 待做** |
| **5-kt-3** | 删除中央锁的负向验证（确认压力测试真的能抓到错误） | 待做 |
| **5-kt-4** | 页表 map/unmap/range 的 kt 侧锁；销毁/失效路径 | 待做 |
| **5-kt-5** | per-CPU slab 缓存、统计口径，或提升为 km 可选 API 的决策 | 待做（PMM demo 原型已有） |
| **5-kt-6** | per-CPU TLB 批次、跨 CPU shootdown 的 kt 集成 | 待做 |

5a-1 的 spinlock/cpu/IRQ 实现已被撤回；它没有接入 kt 的抢占语义，也不属于
内存发布面。

## 4. STB 单头发布

- 生成器：`tools/amalgamate.py`；
- 输出：`build/single-header/km.h`；
- `make check-single-header` 在 `-nostdinc` 下用一个最小 host stub 编译并链接；
- 生成单头包含 16 个公共头（含 host/backends 声明）、1 个内部头、10 个源文件；
- 生成器拒绝非模块 include，并用私有 `KM_AMALGAM_*` 宏处理单 TU 下的部分
  file-local static 函数重名；模块化构建不受影响；
- km 的宿主服务仍是四个内存相关函数；
- STB 用法：

```c
/* 恰好一个翻译单元 */
#define KM_IMPLEMENTATION
#include "km.h"

/* 其它翻译单元 */
#include "km.h"
```

## 5. kt-demo 当前集成

当前文件布局（用户整理后的位置）：

- `kt-demo/host/include/km.h`：vendored STB 发布头；
- `kt-demo/host/include/kt.h`：vendored kt STB 单头；
- `kt-demo/host/km_impl.c`：唯一 `KM_IMPLEMENTATION` 翻译单元，归档为
  `build/libkm.a`；
- `kt-demo/host/port/x86_64/km_host.c`：四个 km host port；identity map 是
  当前 0..1 GiB 恒等映射的假设；
- `kt-demo/host/demo_main.c`：kt demo 与 km 集成测试（原 `km_demo.c` 已并入）；
- `kt-demo/host/include/km_demo.h`：控制器/worker 调用接口。

当前 PMM 测试（per-CPU 页缓存原型）：

- 初始化 1024 页合成可用区、静态 metadata arena；
- 每个 CPU 32 页本地 cache，每次向中央 km PMM 补 16 页；
- 热路径只拿本 CPU cache 的 kt spinlock；只有 cache 空/满、远端释放准备和
  最终 drain 才进入 `km_demo_central_lock`；
- 锁序为 `local cache lock -> central lock`，无反向路径；
- BSP 预分配每个 CPU 一页，worker 在自己的 CPU 上释放，覆盖远端释放；
- 主循环 100 次后额外持有 48 页再释放，覆盖 refill、满 cache drain、空 cache；
- controller join 后检查 cache 清空、远端页全部消费、中央 PMM 统计恢复；
- 中央 km PMM 仍然无内部锁，仍由单个外部锁串行化；本地 cache 中的页不在
  `km_pmm_get_stats()` 中，demo 单独统计。

4 CPU 输出：

```text
kt-demo: km-pmm ops=592 free=1024 refills=12 central_frees=196 central_calls=25 remote_free=4
```

8 CPU 输出：

```text
kt-demo: km-pmm ops=1184 free=1024 refills=24 central_frees=392 central_calls=49 remote_free=8
```

`central_calls` 是进入中央锁的次数；4 CPU 下 592 次本地 alloc 和 592 次本地
free 只有 25 次进入中央锁。当前 per-CPU 页缓存属于 demo 集成层，尚未成为
km 的发布 API；若要提升，需要先设计 kt-independent 的 CPU/sync 提供者或显式
cache 对象。

## 6. 验证

```text
mem-lab:
  make check-single-header → OK
  make test-all            → 所有既有测试 + 单头检查通过

kt-demo x86_64, 4 CPUs:
  make clean && make SMP=4       → build/libkt.a + build/libkm.a + kt-demo.bin
  make run SMP=4                 → kt-demo: km-pmm ops=592 free=1024 ...
                                   kt-demo: km PASS
                                   kt-demo: PASS

kt-demo x86_64, 8 CPUs:
  make clean && make SMP=8
  make run SMP=8                 → kt-demo: km-pmm ops=1184 free=1024 ...
                                   kt-demo: km PASS
                                   kt-demo: counter=800, workers=8 ...
                                   kt-demo: PASS
```

注意：`run.sh` 默认 `SMP=4`；直接运行 `sh run.sh` 时必须自己传入与内核编译一致
的 `SMP`，否则会出现“内核编译 8 CPU、QEMU 只给 4 vCPU”的假失败。应使用
`make run SMP=8`。

## 7. 后续验收目标

- buddy/slab 也做真实 SMP 压力和 per-CPU 缓存设计；
- 去掉中央锁时压力测试必须失败（负向验证）；
- 页表并发和 TLB shootdown 的 kt 集成有明确锁/失效契约；
- 决定 per-CPU 页缓存是否提升为 km 的可选 API；如提升，必须通过可注入
  sync/CPU provider 或显式缓存对象，不让 km 依赖 kt，也不把 CPU 锁实现放回
  km 发布面；
- 任何在 demo 中发现的修复都要能追溯回 mem-lab/km 或 kt，再重新发布。
