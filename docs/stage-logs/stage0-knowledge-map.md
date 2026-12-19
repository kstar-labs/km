# 阶段 0 日志：知识地图与学习路线

- 日期：2026-12-17
- 状态：文档阶段完成；代码阶段尚未开始
- 参与者：学习者、AI
- 关联：[学习计划](../MEM_LEARNING_PLAN.md)、[知识地图](../knowledge-map.md)、
  [avatar-next 阅读指南](../avatar-next-mm-reading.md)、
  [独立模块 ADR](../adr/0001-standalone-module.md)、
  [底座提案](../base-design.md)

## 1. 已确认的方向

- mem-lab 独立于 task-lab/kt，实验底座自建；最终模块要能提供给其它宿主，
  不与 kt 绑定。
- 先梳理知识地图/学习路线，再从物理页分配器动手。
- 核心实现由学习者写；AI 负责知识地图、契约、测试、审查、对照分析和底座脚手架。
- 当前主线：boot 内存地图 → bitmap PMM → buddy → slab → 并发/per-CPU → 页表/
  vmalloc。用户地址空间/回收等作为背景和后续可选阶段。

## 2. 本阶段读过的代码/文档

### task-lab

- `TASK_LEARNING_PLAN.md`、`README.md`；
- 最终形态：`include/kt/` + `kernel/` 自洽发布、port/host 边界、QEMU 测试、
  ADR/阶段日志、单头生成、release 静态库与最小链接检查；
- x86_64 启动/测试样板（Multiboot1、恒等映射、串口、IDT、isa-debug-exit）；
- 结论：mem-lab 学它的“契约/测试/边界”，但不继承其运行时依赖。

### avatar-next

- `include/mm/pmm.h` + `kernel/mm/pmm.c`
  - bitmap PMM、保留区表、next-fit、整笔 double free 拒绝、锁外日志、统计；
  - 上限：4 GiB @4 KiB、16 个保留区、全局单例、0 哨兵失败值。
- `include/mm/kmalloc.h` + `kernel/mm/kmalloc.c`
  - 页粒度 + 16 字节 header + magic；还不是 slab；
  - 能挡简单 double free 和非法指针，但跨复用 double free 无法检测。
- `include/mm/mm_vm.h`、`include/arch/x86_64/mmu.h`、
  `include/arch/x86_64/mem_layout.h`、`kernel/mm/x86_64/vmm.c`
  - x86_64 4 级页表遍历/映射/复制/销毁；
  - 用户 PGD 复制内核高半区；kernel root 单独记录；
  - map 失败不自动回滚，caller 必须销毁整棵；
  - 权限注释与代码不一致（`VM_PERM_KERNEL` 实际带 NX）；
  - `invlpg` 是本地的；跨 CPU shootdown 需要单独确认；
  - fork 是 eager copy，无 COW。
- `include/mm/mm_struct.h`、`kernel/mm/mm_struct.c`、
  `include/mm/vm_user.h`、`kernel/mm/vm_user.c`
  - 地址空间对象的 refcount/owns_pgd；销毁放锁外；
  - 失败路径调用完整销毁；kernel task 的 mm 不拥有用户页表。
- `include/mm/shared_page.h`、`kernel/mm/shared_page.c`
  - 固定表 + 哈希桶；表满显式失败；锁序 shared_page -> PMM；
  - 最后 unref 在锁内 free，防止账本指向已回收页；
  - 结合 bugfix 文档看：PTE_NOFREE 与 PTE_KEEP 的所有权区别、四条释放路径。
- `tests/unit-test/pmm_test.c`、`tests/unit-test/kmem_test.c`
  - 覆盖了保留区/双重释放/非法 free 等；
  - 一些测试只打印计数不 assert；stress 泄漏分配；缺 SMP/失败注入/表满；
  - 页表测试用“释放前后空闲页数对比”检查泄漏。
- 相关 bugfix 文档：
  - `docs/bugfix/DEVICE_BUFFER_MMAP_OWNERSHIP.md`；
  - `docs/bugfix/MMAP_SHARED_TABLE_OVERLAP.md`。

## 3. 关键结论

1. 分配器不是“找空闲块”，是维护可对账的所有权状态；失败路径和 happy path
   同等重要。
2. 位图一位无法区分“已分配/保留”；保留区必须有第二份状态，free 要先整笔验证
   再改账。
3. 元数据必须有来源：静态池、memblock 或宿主 arena；mem-lab 阶段 2 先选宿主
   arena，并用小实例做确定性测试。
4. slab 是页分配器之上的对象缓存，不是回收器；`kfree` 的归属证明/元数据位置是
   设计的中心。
5. 映射与所有权分离；TLB flush、页表页回滚、失败路径的清理是虚拟内存的根。
6. 并发对内存来说不是“加个锁”：per-CPU 缓存、IRQ 上下文、远端释放、统计口径
   和锁序都需要契约。

## 4. 产出

- 主入口 `docs/MEM_LEARNING_PLAN.md`：阶段 0–7、DoD、协作方式、测试协议；
- `docs/knowledge-map.md`：按地址空间/账本/页分配器/slab/页表/生命周期/
  并发/失败模式组织，附 20 个 checkpoint；
- `docs/avatar-next-mm-reading.md`：代码阅读路线、可借鉴/不可照抄清单；
- `docs/adr/0001-standalone-module.md`：独立模块边界；
- `docs/base-design.md`：实验底座 v0 提案；
- 本日志。

## 5. 未解决/待确认

- 模块名（暂定 `km`）；
- 底座 v0 的恒等映射、静态元数据 arena、单核起步是否按提案走；
- 锁/IRQ port 与 per-CPU 的具体时机（提案阶段 5）；
- x86 用户页表跨 CPU TLB shootdown 的现状/假设（作为读码问题，不是本阶段结论）；
- 阶段 2 的 API 细节（状态+out、多实例、reserve 重叠语义）。

## 6. 下一步

1. 学习者阅读知识地图/底座提案，回答 checkpoint 前 8 题；
2. 确认命名和底座选择；
3. AI 搭阶段 1 底座 + 阶段 2 契约/测试骨架；
4. 学习者实现阶段 2 核心（memmap + bitmap PMM）。
