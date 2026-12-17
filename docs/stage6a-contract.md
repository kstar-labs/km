# 阶段 6a 契约：页表几何、PTE codec 与 page walk

> 状态：**页表几何/三架构 page walk 基础已实现（2026-12-17）；6 项测试通过。**
> 这只是阶段 6 的第一段。后续 [阶段 6b](stage6b-contract.md) 已补齐 EPT/
> AArch64 stage-2 两种格式和页面粒度 map/unmap；之后 [6c](stage6c-contract.md)、
> [6d](stage6d-contract.md) 和 [`km_vmalloc`](vmalloc-contract.md) 又完成了
> 范围/根表、真实激活/TLB/BBM/shootdown 和 vmalloc。
> 关联：[学习计划](../MEM_LEARNING_PLAN.md)、
> [阶段 6 ADR](adr/0005-page-table-geometry-backends.md)、
> [内存虚拟化设计](memory-virtualization.md)、
> [阶段 6a 日志](stage-logs/stage6a-pagewalk.md)、
> [阶段 6b 契约](stage6b-contract.md)。

## 1. 范围

本段实现：

- 架构无关的**页表几何**（运行时级数、每级索引 shift/bits、叶页大小、根表）；
- 架构无关的 **PTE 分类**：`ABSENT/TABLE/LEAF` 和规范化权限位；
- 只读 **page walk**：从根表遍历到叶项，返回 PA、叶大小、层号和权限；
- 四个页表格式后端：
  - x86_64 4-level；
  - AArch64 4 KiB granule、4-level；
  - RISC-V Sv39；
  - RISC-V Sv39x4 G-stage（根表 16 KiB、2048 项）。
- 后端 PTE decode/encode，以及宿主 direct map 上的表页读取。

本段不做：

- map/unmap 修改页表、表页分配与失败回滚；
- TLB 失效、CR3/SAT P/VTTBR/hgatp 激活；
- vmalloc/VMA/缺页/COW；
- x86 EPT、AArch64 stage-2 后端（留到阶段 8）；
- 5-level/LA57、AArch64 16K/64K granule、RISC-V Sv48/Sv57（几何模型支持，
  但还没有对应的格式常量）；
- cache/memory type、no-free/keep ownership、被访问/脏页硬件更新策略。

## 2. 核心 API

```c
#define KM_PGTABLE_MAX_LEVELS 6U

struct km_page_level {
    uint8_t index_shift;
    uint8_t index_bits;
    bool can_leaf;
};

struct km_page_geometry {
    uint8_t levels;
    uint8_t page_shift;
    uint8_t entry_bits;
    uint8_t va_bits;
    uint64_t root_bytes;
    uint64_t root_align;
    struct km_page_level level[KM_PGTABLE_MAX_LEVELS];
};

struct km_pte_attrs {
    bool read;
    bool write;
    bool execute;
    bool user;
    bool global;
    bool accessed;
    bool dirty;
};

struct km_pte_decoded {
    enum km_pte_kind kind; /* ABSENT / TABLE / LEAF */
    uint64_t pa;           /* TABLE: 下一级表基址；LEAF: 叶块基址 */
    struct km_pte_attrs attrs;
};

struct km_page_backend_ops {
    km_status_t (*decode)(...);
    km_status_t (*encode)(...);
    km_status_t (*validate_va)(...);
};

struct km_pgtable {
    const struct km_page_format *format;
    uint64_t root_pa;
};

km_status_t km_pgtable_init(struct km_pgtable *table,
                            const struct km_page_format *format,
                            uint64_t root_pa);
km_status_t km_pgtable_walk(const struct km_pgtable *table, uint64_t va,
                            struct km_pgtable_walk_result *out);
```

- 逻辑级数由 `format->geometry->levels` 决定；`KM_PGTABLE_MAX_LEVELS` 只是
  固定数组上限；
- `level[0]` 是最低层（4K 叶项），`level[levels-1]` 是根层；
- 每级独立记录 `index_shift/index_bits`，以支持 Sv39x4 的 11-bit 根索引或
  未来不同 granule；
- 根表单独有 `root_bytes/root_align`；
- `km_pgtable_init` 不读页表、不分配表页、不写寄存器；只验证格式几何和根表
  对齐。

## 3. 后端格式

| 格式常量 | 架构/模式 | 级数 | 根表 | 索引宽度 | VA 宽度 | 叶项 |
|---|---|---|---|---|---|---|
| `km_page_format_x86_64_4level` | x86_64 4-level | 4 | 4 KiB, 4K align | 9/9/9/9 | 48 | 4K/2M/1G，根层不可叶 |
| `km_page_format_aarch64_4k` | AArch64 4K granule | 4 | 4 KiB, 4K align | 9/9/9/9 | 48 | 4K page/2M block/1G block，L0 不可叶 |
| `km_page_format_riscv64_sv39` | RISC-V Sv39 | 3 | 4 KiB, 4K align | 9/9/9 | 39 | 4K/2M/1G |
| `km_page_format_riscv64_sv39x4` | RISC-V Sv39x4 G-stage | 3 | 16 KiB, 16K align | 9/9/11 | 41 | 4K/2M/1G |

后端位于 `backends/`，公开格式声明位于 `include/km/backends/`；核心
`kernel/pgtable.c` 不 include 任何架构后端头，也不包含 PTE 位定义。

## 4. PTE 类型与权限

- PTE 分类由后端决定：
  - x86：present；level>0 的 PS/HUGE 位为 leaf；否则 table；
  - AArch64：valid；L3 的 page descriptor 为 leaf；上层 table/block 由 bit1
    区分；根层 block 非法；
  - RISC-V：V；R/W/X 至少一个为 leaf，否则 table；W=1 且 R=0 非法；
- 规范化权限位为 read/write/execute/user/global/accessed/dirty；
- x86/AArch64 的 read 为语义映射（没有 read-disable），RISC-V 可表达
  execute-only；
- 根层叶项、非法组合、未对齐的表/叶地址由后端或 walker 拒绝；
- 不解释缓存类型、PBMT/MAIR 等内存属性；这些后续在映射 API 中扩展。

## 5. Walk 语义

`km_pgtable_walk(table, va, out)`：

1. 调用后端 `validate_va`：
   - x86/AArch64 48-bit canonical（高位符号扩展）；
   - Sv39 39-bit canonical；
   - Sv39x4 41-bit GPA（高位必须为 0）。
2. 从 `root_pa` 开始，按几何索引读取 64-bit 表项；
3. 后端 classify：
   - `ABSENT`：返回 `KM_OK`，`mapped=false`；
   - `TABLE`：校验页对齐并进入下一级；最低层不允许 TABLE；
   - `LEAF`：校验该层 `can_leaf`、叶基址按叶大小对齐；计算最终 PA、叶大小、
     VA 基址和层号，返回 `mapped=true`；
4. 根表/子表通过 `km_host_phys_to_virt()` 访问；
5. 不修改任何页表，不做 TLB，不访问 leaf 指向的物理页。

错误：

- 空参数、非法格式/几何、非法 VA：`KM_ERR_INVALID`；
- `init` 时根表未按 `root_align` 对齐：`KM_ERR_ALIGN`；
- 非法/保留的 PTE 组合、错误叶层、非页对齐表基址：`KM_ERR_INVALID`；
- 路径中途 ABSENT 不是错误。

## 6. 测试矩阵（6 项）

| 测试 | 覆盖 |
|---|---|
| `pgtable.formats` | 四个格式的级数、根表大小/对齐、VA 宽度、Sv39x4 根索引 |
| `pgtable.x86_64` | 4K/2M 叶、table 路径、PML4/NX/PS 编码、非规范 VA |
| `pgtable.aarch64` | L3 page、L2 block、descriptor type bits、AP/UXN/PXN、非规范 VA |
| `pgtable.riscv64-sv39` | table leaf 判定、PPN 打包、W&!R 拒绝、execute-only、非规范 VA |
| `pgtable.riscv64-sv39x4` | 16 KiB/2048 项根表、11-bit 根索引、4K 与 1G 叶、41-bit GPA |
| `pgtable.invalid` | init 错误、未对齐根、非法几何、根层叶/block、W&!R、空参数 |

测试表页放在内核 BSS 的静态对齐数组中；leaf 指向的 PA 只用于验证 walk 结果，
不需要真实 backing。表页通过 `km_host_phys_to_virt` 读取，使用底座的 identity
direct map。

## 7. 后续（阶段 6 剩余）

- 表页分配（PMM/buddy/page provider）、零初始化、失败回滚；
- map/unmap/覆盖/权限冲突/范围拆分；
- TLB 失效与根表激活的宿主/后端口；
- vmalloc/VA 区域管理、guard page、泄漏检查；
- 真正的 x86_64 页表激活和映射验证；
- 5-level/其它 granule 格式、x86 EPT/AArch64 stage-2 后端（阶段 8）；
- cache/memory type 与页所有权标志。

阶段 5 的 SMP/锁/并发语义仍未实现；本轮按用户要求先完成虚拟内存的页表
几何/page walk 基础。
