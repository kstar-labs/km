# 阶段 5 契约：并发与 per-CPU（STB + kt-demo 集成版）

> 状态：**方向已定；STB 单头发布、kt-demo 集成和 km PMM 4 CPU 外部串行化
> 压测已完成（2026-12-17）；阶段 5 其余并发范围仍待做。**
> 旧 5a-1（在 km 内实现 CPU spinlock/IRQ/per-CPU）已从当前树撤回，git 历史保留。
> 关联：[ADR 0009](adr/0009-km-stb-kt-integration.md)、
> [日志](stage-logs/stage5-kt-stb-release.md)、
> [kt-demo](../../task_lab_demo/kt-demo/README.md)、
> [kt-demo 集成说明](../../task_lab_demo/kt-demo/km/README.md)。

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
             - host/km_impl.c 定义 KM_IMPLEMENTATION
             - host/km_host.c 提供 km_host_*（panic/log/phys<->virt）
             - host/km_demo.c 用 kt spinlock 包住 km PMM 调用
             - 后续：buddy/slab 并发、页表锁和 TLB shootdown 在这里先验证
```

km 不 include kt、不链接 kt、不使用 kt 类型；kt 也不 include km。两边只在
kt-demo 的宿主/测试代码里相遇。

task-lab/kt 的源仓库不因 km 集成而修改。若在 demo 中发现 kt 侧问题，先在
demo 中验证修法，再回写 kt；km 侧问题回 mem-lab 修复并重新发布。

## 2. 迭代流程

1. 在 mem-lab 改 `include/km` / `kernel` / `backends`，跑现有测试；
2. `make check-single-header` 生成并独立编译/链接 `build/single-header/km.h`；
3. 把新发布头覆盖到 `task_lab_demo/kt-demo/km/km.h`；
4. 在 `task_lab_demo/kt-demo` 跑 `make clean && make && make run`；
5. 在 demo 暴露问题：demo 侧临时修法后，再回 mem-lab/km 或 kt 修复并重新
   发布；不在 kt 仓库中长期保留对 km 源码的复制。

## 3. 阶段拆分

| 子步骤 | 内容 | 状态 |
|---|---|---|
| **5-kt-1** | 撤回 km 内 CPU 原语；STB 单头工具/独立检查；kt-demo 集成和烟测 | **完成** |
| **5-kt-2** | kt 外部串行化下的 SMP 压力（PMM 已完成，buddy/slab 待做） | **进行中** |
| **5-kt-3** | 远端释放/跨 CPU 释放路径；删除锁的负向验证 | 待做 |
| **5-kt-4** | 页表 map/unmap/range 的 kt 侧锁；销毁/失效路径 | 待做 |
| **5-kt-5** | per-CPU 缓存、统计、回灌或明确的“留在集成层”决策 | 待做 |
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

- `kt-demo/km/km.h`：发布头副本；`kt-demo/km/LICENSE`；
- `kt-demo/host/km_impl.c`：唯一 `KM_IMPLEMENTATION` 翻译单元，归档为
  `build/libkm.a`；
- `kt-demo/host/km_host.c`：四个 km host port；identity map 是当前
  0..1 GiB 恒等映射的假设；
- `kt-demo/host/km_demo.c`：用 kt spinlock 包住 km PMM 分配/释放，并把
  `host/km_host.c` 暴露的 PMM 测试接入现有 4 CPU worker；
- `kt-demo/host/include/km_demo.h`：控制器/worker 调用接口。

当前 PMM 测试：

- 初始化 256 页合成可用区、静态 metadata arena；
- 每个 CPU 的 worker 在 `kt_spin_lock_irqsave` 下调用
  `km_pmm_alloc_pages`/`km_pmm_free_pages`，在分配后让出 CPU 再释放；
- controller join 所有 worker 后检查 `allocated_pages==0`、初始/final free
  一致，输出 `km-pmm ops=400 free=256`。

## 6. 验证

```text
mem-lab:
  make check-single-header → OK
  make test-all            → 所有既有测试 + 单头检查通过

kt-demo x86_64, 4 CPUs:
  make                      → build/libkt.a + build/libkm.a + kt-demo.bin
  make run                  → kt-demo: km-pmm ops=400 free=256
                               kt-demo: km PASS
                               kt-demo: PASS
```

## 7. 后续验收目标

- buddy/slab 也做真实 SMP 压力，远端释放路径明确；
- 去掉串行化锁时压力测试必须失败（负向验证）；
- 页表并发和 TLB shootdown 的 kt 集成有明确锁/失效契约；
- per-CPU 缓存如进入 km，必须通过可注入 sync/CPU provider 或显式缓存对象，
  不让 km 依赖 kt，也不把 CPU 锁实现放回 km 发布面；
- 任何在 demo 中发现的修复都要能追溯回 mem-lab/km 或 kt，再重新发布。
