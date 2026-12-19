# mem-lab

`km` 是 k* 内核库生态中的内存模块：提供内存地图、物理页分配、buddy、slab、
页表/MMU、vmalloc 和页缓存接口。核心不依赖调度器、任务库或具体 host，当前版本
**0.3.0**。

## 1. k* 库与 kpm

k* 是一组面向裸机内核的独立库，公共基础类型来自 `ktypes`：

| 库 | 作用 |
|---|---|
| `ktypes` | 固定宽度整数、地址类型、属性宏和基础工具宏，不依赖 libc |
| `kb` | 早期入口、boot info、debug、AP 启动、关机/复位 |
| `km` | 本仓库；物理页分配、buddy/slab、页表/vmalloc、页缓存 |
| `kt` | 任务、调度器、锁、时间运行时 |
| `ks` | Linux syscall ABI 分发、用户指针检查、host port 边界 |

`kpm` 是 k* 的工作区/包管理器和轻量构建驱动：

- `kpackage.toml` 描述包版本、生成器、artifact、支持范围和依赖；
- `kpm.toml` 描述 workspace 和 target；`kpm.lock` 固定源码 commit、版本、产物哈希；
- `kpm sync` 生成并校验 `.kpm/vendor`；`kpm build` 编译；`kpm run` 运行；
- km 发布 `include/km.h` 单头；单头只依赖 `ktypes` 和四个 memory host port。

唯一外部依赖是 `ktypes`；`km` 不依赖 `kt`。单头由
[tools/amalgamate.py](tools/amalgamate.py) 生成，核心源码由 `include/km/`、
`kernel/` 和 `backends/` 组成。

## 2. 支持的平台

`km` 核心是架构/平台无关的，`kpackage.toml` 声明 `arch = ["any"]`、
`platform = ["any"]`。

| 项目 | 说明 |
|---|---|
| 页表后端 | x86_64 4-level/EPT、AArch64 4K 4-level/stage-2、RISC-V Sv39/Sv39x4；声明在 `include/km/backends/`，实现参考在 `backends/` |
| 参考宿主 | x86_64 QEMU；`arch/x86_64/`、`host/`、`lib/` |
| 核心能力 | 内存地图归一化、bitmap PMM、order buddy、slab、页表 walk/map/unmap/range/root、MMU 激活/TLB 接口、vmalloc、可选页缓存 |
| 必需 host port | `km_host_panic`、`km_host_log`、`km_host_phys_to_virt`、`km_host_virt_to_phys` |
| 不依赖 | 调度器、任务库、CPU 锁/IRQ 框架 |

`km` 不解析设备树；参考宿主的 boot/multiboot 信息由测试底座提供。页表格式
由后端头文件和 `km_pgtable_ops` 选择，宿主负责 TLB/IPI 和并发保护。

## 3. API

公共头在 [include/km/](include/km/)，主入口是 [include/km/km.h](include/km/km.h)。

| 层 | 主要接口 |
|---|---|
| 内存地图/PMM | `km_memmap_normalize`、`km_pmm_init`、`km_pmm_alloc_pages`、`km_pmm_free_pages`、`km_pmm_reserve` |
| Buddy | `km_buddy_init`、`km_buddy_alloc`、`km_buddy_free`、`km_buddy_reserve`、`km_buddy_check` |
| Slab | `km_slab_init`、`km_slab_alloc`、`km_slab_free` |
| 页表 | `km_pgtable_init`、`km_pgtable_walk`、`km_pgtable_map_page`、`km_pgtable_unmap_page`、`km_pgtable_map_range`、`km_pgtable_unmap_range`、`km_pgtable_update_page`、`km_pgtable_alloc_root`、`km_pgtable_destroy` |
| MMU | `km_mmu_activate`、`km_mmu_flush_range`、`km_mmu_flush_all`、`km_mmu_barrier` |
| vmalloc | `km_vmalloc_init`、`km_vmalloc_alloc`、`km_vmalloc_free` |
| 页缓存 | `km_page_cache_init`、`km_page_cache_push`、`km_page_cache_pop`、`km_page_cache_refill`、`km_page_cache_drain` |
| 配置/版本 | `include/km/config.h`、`include/km/version.h`、`km_version()` |

宿主必须实现 [include/km/host.h](include/km/host.h) 的四个 memory port；锁、TLB
和跨 CPU shootdown 由宿主提供。页表后端选择见
[include/km/backends/](include/km/backends/)，各层契约见
[docs/page-cache-contract.md](docs/page-cache-contract.md)、
[docs/vmalloc-contract.md](docs/vmalloc-contract.md) 和 `docs/stage*contract.md`。

## 4. 添加新平台与运行测试

### 添加新平台/页表后端

1. 在 `include/km/backends/<arch>.h` 声明页表几何和 ops；
2. 在 `backends/<arch>/` 实现页表 walk/map/unmap/root 等后端代码；
3. 在 `Makefile` 和 [tools/amalgamate.py](tools/amalgamate.py) 中加入新后端源文件；
4. 若需要新的参考宿主，更新 `host/`、`arch/<host>/` 和所需的 host port；
5. 增加 `tests/` 后端/激活测试，并在 `Makefile` 注册测试目标；
6. 更新 [kpackage.toml](kpackage.toml) 的支持范围（核心默认 `any`）。

原则：架构相关的页表格式放 `backends/` 或 `arch/`；可移植的内存策略放
`kernel/`；板级/宿主资源放 `host/`。不要在核心代码中解析 DTS。

### 运行测试

依赖：C 编译器、`make`、Python 3、QEMU；参考宿主测试默认使用 QEMU。

```sh
make check-core-independence   # 检查核心 include 边界
make single-header             # 生成 build/single-header/km.h
make check-single-header       # 最小 host stub + 单头独立编译/链接
make test-all                  # 核心边界 + 单头检查 + 全部 QEMU 测试

make test                      # 底座正常路径
make test-pmm                  # 内存地图 + bitmap PMM
make test-buddy                # order buddy
make test-slab                 # slab/kmalloc
make test-pgtable              # 页表 walk/map/unmap/范围/root
make test-activation           # x86_64 MMU/TLB/vmalloc 激活
make test-vmalloc              # vmalloc VA 区间
make test-page-cache           # 可选页缓存层
```

更多文档：

- [docs/MEM_LEARNING_PLAN.md](docs/MEM_LEARNING_PLAN.md)：学习路线与阶段主入口
- [docs/knowledge-map.md](docs/knowledge-map.md)：内存知识地图
- [docs/base-design.md](docs/base-design.md)：独立模块与底座设计
- [docs/memory-virtualization.md](docs/memory-virtualization.md)：stage-2/EPT/G-stage 内存侧设计
- [docs/adr/](docs/adr/)：设计决策
- [docs/stage-logs/](docs/stage-logs/)：阶段实现与测试记录

许可证：MIT，见 [LICENSE](LICENSE)。
