# mem-lab

Kernel 内存管理学习与实验项目。目标是把物理页分配、slab、页表/vmalloc 和并发
保护逐个做成有契约、有测试的内容，最终把核心作为独立的内存模块（暂定名 `km`）
提供给其它裸机内核使用。

本项目**不依赖** `task-lab`/`kt`，也不会把内存模块绑在调度器上；实验底座自建，
核心由学习者实现，AI 提供知识地图、契约、测试、审查和对照分析。学习路线与
协作规则见 [`MEM_LEARNING_PLAN.md`](MEM_LEARNING_PLAN.md)。

## 当前状态（2026-12-17）

阶段 0 已完成：知识地图、学习路线、avatar-next 阅读指南、独立模块 ADR 和底座
设计提案已落盘。**还没有代码**；下一步是确认底座设计后搭阶段 1 底座，并给阶段 2
（内存地图 + bitmap PMM）写契约和测试。

## 从这里开始

1. [`MEM_LEARNING_PLAN.md`](MEM_LEARNING_PLAN.md)：目标、边界、阶段、验收、分工。
2. [`docs/knowledge-map.md`](docs/knowledge-map.md)：kernel mem 知识地图与 checkpoint。
3. [`docs/avatar-next-mm-reading.md`](docs/avatar-next-mm-reading.md)：对照 avatar-next
   内存源码的阅读路线与审查问题。
4. [`docs/base-design.md`](docs/base-design.md)：独立实验底座 v0 提案。
5. [`docs/adr/0001-standalone-module.md`](docs/adr/0001-standalone-module.md)：为什么
   独立于 `kt`，模块边界是什么。

## 范围

主线：boot 内存地图 → bitmap/buddy 物理页分配器 → slab/kmalloc → SMP/per-CPU →
页表/direct map/vmalloc。概念上会覆盖 reclaim/swap/page cache/VMA/COW/DMA，
但本轮不实现完整用户地址空间和回收体系。

非目标：调度器（task-lab 已完成）、用户态/syscall/文件系统/网络/设备驱动、Linux
内核模块、多架构移植、生产级优化。

## 参考

- avatar-next：`../avatar-next/`（内存实现与 bugfix 阅读案例）；
- task-lab：`../task-lab/`（启动/测试/库边界与学习方法的参考）；
- Linux MM 文档：<https://docs.kernel.org/mm/index.html>；
- Linux 内存分配指南：<https://docs.kernel.org/core-api/memory-allocation.html>。

## 许可

MIT，见 [`LICENSE`](LICENSE)。
