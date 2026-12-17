# 阶段 5a-1 日志：撤回 km 内 CPU 原语，改为 STB 发布 + kt-demo 集成

- 日期：2026-12-17
- 状态：**5-kt-1 完成，5-kt-2 的 PMM 部分完成；阶段 5 其余部分待做**
- 关联：[学习计划](../../MEM_LEARNING_PLAN.md)、
  [阶段 5 契约](../stage5-contract.md)、
  [ADR 0009](../adr/0009-km-stb-kt-integration.md)
- 后续：demo 文件布局已调整，并实现了 per-CPU 页缓存/远端释放；见
  [per-CPU 页缓存日志](stage5-percpu-cache.md)。本文保留当时的布局和验证记录。

## 1. 用户决定

用户指出 5a-1 引入的 CPU spinlock 与内存无关、不希望发布；阶段 5 改用已有
kt 库推进，但 km 绝对不依赖 kt。随后进一步明确：不要拿 km 的代码去 kt 里
改；在 `task_lab_demo/kt-demo` 的 x86 做集成，出问题先修 demo，修好后再回
mem-lab/km 或 kt 修复、重新发布、迭代。

## 2. 本轮动作

### 撤回

- 撤回 5a-1 的 `km_spinlock`、`km_cpu`、host IRQ/CPU port、
  `test-concurrency` 和阶段文档；
- 未回写/修改 task-lab 源仓库；git 历史 tag `stage5a1-concurrency` 保留为
  被否决方案记录。

### STB 发布

- 新增 `tools/amalgamate.py`；
- `make single-header` 生成 `build/single-header/km.h`；
- `make check-single-header` 在 `-nostdinc` 下用最小 host stub 独立编译/链接；
- 生成单头不包含活动 include；
- 当前跨源 static 函数重名由生成器在单 TU 内用私有宏重命名；
- `test-all` 包含单头检查。

### kt-demo 集成

- 在 `task_lab_demo/kt-demo`：
  - `km/km.h`、`km/LICENSE`、`km/README.md`；
  - `host/km_impl.c`（唯一实现 TU）；
  - `host/km_host.c`（四个 km host port，identity map）；
  - `host/km_demo.c` + `host/include/km_demo.h`；
  - `build/libkm.a` 与 `build/libkt.a` 分开归档；
- worker 在已有 4 CPU 循环里用 kt spinlock 包住 km PMM 分配/释放，分配后
  yield 再释放，controller join 后检查统计；
- task-lab 仓库已恢复，不保留 km 集成改动。

## 3. 验证结果

mem-lab：

```text
make single-header       → 16 public headers, 1 private header, 10 sources
make check-single-header → OK
make test-all            → 既有测试和单头检查全部通过
```

kt-demo（x86_64, SMP=4）：

```text
kt-demo: km 0.1.0, pmm pages=256 free=256
kt-demo: km-pmm ops=400 free=256
kt-demo: km PASS
kt-demo: PASS
[host] kt-demo passed under QEMU
```

## 4. 发现/设计点

- 当前没有发现 km 内部必须依赖 kt 的问题；PMM 在外部 kt 锁保护下于 4 CPU
  任务中保持统计一致。
- 单头合并时不同源文件存在同名 static 辅助函数（PMM/buddy/slab 等）；
  模块化构建为不同 TU 不冲突，但单 TU 会冲突。生成器用私有宏逐个源文件
  重命名解决，未改公共 API。
- task-lab 源仓库不适合作为 km 试验场；验证位置改为独立 demo，避免污染
  kt/参考 host。
- kt-demo 里旧的任务/互斥/定时器演示仍然运行，km PMM 压测作为附加检查，
  因此不会用 km 测试掩盖 kt 自身回归。

## 5. 下一步

- 5-kt-2 余项：buddy/slab 的真实 SMP 压力；
- 5-kt-3：远端释放和删除锁的负向验证；
- 5-kt-4：页表 map/unmap/range 的 kt 侧锁；
- 5-kt-5/6：per-CPU 缓存、TLB shootdown 集成；
- 发现的问题按“demo 先复现/验证 → 回 mem-lab/km 或 kt 修复 → 重新发布”的
  流程处理。

## 6. 当前限制

- km 无内部锁，当前只在 kt-demo 外部串行化；
- 只有 PMM 完成 SMP 压力；buddy/slab 尚未；
- 没有远端释放路径和去锁负向测试；
- 页表并发、TLB shootdown、per-CPU 缓存未完成；
- task_lab_demo 不是 km 的发布源；发布源仍是 mem-lab，task-lab 保留 kt 源仓库。
