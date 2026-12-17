# avatar-next 内存子系统阅读指南

> 目的：把 avatar-next 当作“别人已经写过的内核内存代码”来读，训练审查能力。
> 它不是标准答案；有些地方是为了当前需求做的简化，有些注释和代码已经不一致。
>
> 先看同目录 `knowledge-map.md` 的问题框架，再按本文顺序读代码。路径以
> `../avatar-next/` 为根，且会随代码变化；引用时看符号，不要死记行号。

## 1. 先看全景

| 文件 | 角色 | 读它要回答的问题 |
|---|---|---|
| `include/mm/page.h` | 页大小唯一定义 | 为什么把 PAGE_SIZE 独立出来，不让 PMM include 整套 VM 头？ |
| `include/mm/pmm.h`、`kernel/mm/pmm.c` | 物理页分配器（bitmap） | 保留区、double free、next-fit、统计和日志的契约是什么？ |
| `include/mm/kmalloc.h`、`kernel/mm/kmalloc.c` | 页粒度 kmalloc | header 记账能解决什么，不能解决什么？为什么还不是 slab？ |
| `include/mm/mm_vm.h` | 内存管理公共接口 | 哪些是架构无关，哪些经架构头分发？`phys_to_virt` 假设了什么？ |
| `include/arch/x86_64/mmu.h` | x86_64 PTE/页表/CR3/TLB 辅助 | 标志位、walk、invlpg 在哪？哪些软件位被借用？ |
| `include/arch/x86_64/mem_layout.h`、`include/arch/x86_64/mm_vm.h` | 高半区/物理加载地址/架构接口 | 高半区和用户 PGD 的关系是什么？ |
| `kernel/mm/x86_64/vmm.c` | 页表 walk/map/copy/destroy | map 失败谁回滚？TLB 何时刷？内核映射何时复制？ |
| `include/mm/mm_struct.h`、`kernel/mm/mm_struct.c` | 进程地址空间对象 | refcount/owns_pgd 解决什么问题？销毁为什么放锁外？ |
| `include/mm/vm_user.h`、`kernel/mm/vm_user.c` | 用户地址空间创建/销毁 | 失败路径覆盖了哪些资源？kernel root 为何要记录？ |
| `include/mm/shared_page.h`、`kernel/mm/shared_page.c` | 共享页 refcount 表 | 表满为什么失败？锁序？为何最后释放要在锁内做 PMM free？ |
| `include/mm/user_layout.h` | 用户 VA 布局 | 固定的用户地址布局会带来什么耦合？ |
| `tests/unit-test/pmm_test.c` | PMM/kmalloc/shared_page 测试 | 哪些是断言，哪些只是打印？缺什么？ |
| `tests/unit-test/kmem_test.c` | AArch64 页表测试 | 测试如何检查页表/页泄漏？ |
| `docs/bugfix/DEVICE_BUFFER_MMAP_OWNERSHIP.md` | 所有权 bugfix 复盘 | 为什么只修一条释放路径不够？ |
| `docs/bugfix/MMAP_SHARED_TABLE_OVERLAP.md` | 表满 + mmap 失败重试 bugfix | 失败路径如何让同一个 VA 反复失败？ |
| `kernel/main.c`（相关行） | 初始化顺序 | kernel image 物理区间如何传给 PMM？为什么在 PMM 前记录 kernel root？ |

另外两条概念线，不要和“用户地址空间”混在一起：

- guest stage-2/EPT：`kernel/mm/aarch64/stage2.c`、`kernel/mm/riscv64/gstage.c`、
  `kernel/mm/x86_64/ept.c`；guest RAM 按缺页分配，属于内存虚拟化。
- VMM 的设备/DMA/IOMMU：`include/vmm/`、`include/npu/npu_mmu.h`、相关驱动；
  这是设备翻译，不是内核普通分配器。

## 2. PMM：`kernel/mm/pmm.c`

### 2.1 数据结构

`pmm_t` 包含：

- `spinlock_t lock`；
- `bitmap_t bitmap`；
- `start_addr`、`total_size`、`page_size`、`total_pages`、`free_pages`；
- `reserved[PMM_MAX_RESERVED_RANGES]`、`reserved_count`、`reserved_pages`；
- `alloc_hint`：next-fit 起点。

读它时要意识到：**位图只有 1 bit**。所以“已分配”和“保留”在位图上完全相同，
`reserved[]` 才是区分它们的第二份状态。任何让两者不一致的操作都会让 `free`
或分配器发错页。

### 2.2 初始化与保留

`pmm_init()`：

- 断言参数、`page_count > 0`；
- 设置范围/页数/空闲数；
- `bitmap_init(&pmm->bitmap, bitmap_buffer, pmm->total_pages)`：逻辑位图大小是
  **页数**，不是缓冲区字节容量；缓冲区必须至少 `(total_pages + 7) / 8` 字节。
- 初始化锁，打印账目。

`pmm_initialize()` 的调用顺序：

1. `pmm_init()`；
2. `pmm_reserve()` kernel image；失败就 `assert_always(0)`——内核页不能被分配；
3. 预留平台配置区间、rootfs；
4. 打印最终账目。

思考：

- `pmm_initialize()` 接受的是物理地址。调用者在 `kernel/main.c` 里用
  `virt_to_phys()` 把链接符号（高半区虚拟地址）换算成物理地址。**PMM 不知道
  KERNEL_VMA**，这是好的分层。
- `PMM_RAM_BASE/SIZE` 来自平台配置，不是解析 boot 内存地图。mem-lab 要做的是
  把这个输入来自 boot 而不是硬编码。
- 保留区表只有 16 项、位图最大 4 GiB @4 KiB；这是固定上限，mem-lab 的元数据
  arena/容量契约要显式表达这类限制。

### 2.3 分配

`pmm_alloc_pages()`：

- 锁内用 `bitmap_find_contiguous_free_from(pmm->alloc_hint)` 找，失败且 hint
  非 0 时回绕到 `bitmap_find_contiguous_free()`；
- 找到后 `bitmap_set_range`、算 PA、`free_pages -= count`、更新
  `alloc_hint = page_index + count`；
- 失败返回 0；
- 日志在解锁后打。

思考：

- next-fit 的收益是避免每次都从保留区密布的低地址扫起；代价是实现
  “回绕”和“hint 越界”的边界。hint 最终必须落在 `[0, total_pages)` 的逻辑范围内。
- 返回 0 作为失败哨兵：在什么情况下 PA 0 是合法页？契约有没有保证它永远不返回？
  如果资源来自 boot memmap 且低端可以分配，这个 API 就有歧义。mem-lab 更倾向
  显式状态 + out 参数。
- 分配没有清零页内容。`kalloc_pages()` 在虚拟地址一层清零；PMM 只负责页状态。
- 普通 `spin_lock`（不是 irqsave）：如果将来在 IRQ 上下文调用，会与同 CPU 的
  IRQ 拿同一把锁；这份代码要先定义上下文假设，不能默认“可以中断里用”。

### 2.4 释放

`pmm_free_pages()` 的顺序：

1. 锁外检查页对齐、范围；
2. 锁内先查保留区（半开区间相交），命中就整笔拒绝；
3. 再检查整段里每一页是否都已分配；只要有一页空闲，就整笔拒绝（double free）；
4. 只有全部通过才清位、加 `free_pages`；
5. 解锁后打印错误/结果。

这个顺序是重点：

- **保留检查必须在清位之前**；否则内核页被归还；
- **整笔检查必须在清位之前**；否则部分释放、部分报错，账本漂移；
- 锁外日志避免串口输出占用 PMM 这个最热锁；
- 返回 `bool`，错误路径不改变状态。

思考：如果第一次 `free` 成功，第二次 `free` 同一页，第二次既不是保留区也
“已分配状态不满足”，于是整笔拒绝。它并没有判断“这一页第一次是 alloc 得到的”
——位图无法区分“被别人分配但调用者误传”，只能验证状态。库如果要有更强的
所有权检查，需要额外元数据（tag/owner）或调试设施。

### 2.5 保留

`pmm_reserve()`：

- 空区间返回 true；
- 向外页对齐；
- 检查范围；
- 锁内检查表项容量、写表、只对 0->1 的页减 `free_pages` 并累计
  `reserved_pages`，避免重叠重复计数；
- 锁外日志。

思考：

- 重叠保留允许吗？代码允许，`reserved_pages` 只计新增页。这对“多个配置描述同一
  区域”方便，但意味着保留区表可以有重叠项；后续 free 检查会命中第一个。
- 如果 `pmm_reserve` 在表满时返回 false，调用者必须处理；`pmm_initialize` 对
  内核映像失败直接 assert，对平台/rootfs 失败只打错误日志。不同重要性的保留区
  有不同的失败策略，这是设计选择，不是统一规则。

## 3. kmalloc：`kernel/mm/kmalloc.c`

### 3.1 现在的实现

- `kalloc_pages(pages)`：PMM 分配连续页，`phys_to_virt`，清零，返回虚拟地址；
- `kmalloc(size)`：
  - size 0 返回 NULL；
  - 检查 `size + header` 溢出；
  - 向上取整到页，分配页；
  - 在第一页开头放 `kmalloc_hdr_t { magic, pages, size }`（16 字节）；
  - 返回 `base + 16`；
- `kfree(ptr)`：
  - NULL 直接返回；
  - 检查页内偏移是否恰好 16；
  - 检查 magic、pages/size 的一致性；
  - 把 magic 清零，释放页。

### 3.2 它解决了什么

- **调用者不需要传 size**：`kfree(ptr)` 靠 header 找回页数；
- **页对齐指针不能当 kmalloc 指针**：`offset == 16` 的检查把它们挡掉；
- **简单 double free 防护**：第一次 free 把 magic 清零；如果页还没有被复用，
  第二次 free 会在 magic 处失败。

### 3.3 它没有解决什么

- 这不是 slab：`kmalloc(1)` 仍然占一整页，size class/对象复用都没有；
- header 在对象旁边，越界写可能破坏 header；没有 redzone/poison；
- 页被复用为新分配后，magic 会被新 header 覆盖，跨复用 double free 仍无法
  识别；注释里明确写了这个限制；
- 错误指针只是打日志并返回（`kfree` 是 void）；库可以考虑返回错误或提供调试
  模式，但必须写清契约；
- 16 字节偏移检查依赖“所有 kmalloc 指针都在页首 +16”，这是当前实现的巧合，
  不是通用所有权证明；
- 没有 per-CPU、shrink、cache 创建/销毁、大对象 size threshold 等概念。

mem-lab 阶段 4 的任务：把这些限制变成显式设计选择，而不是“以后再补”。

## 4. 页表和地址空间

### 4.1 `mm_vm.h` 与 x86_64 头

- `include/mm/page.h`：只放 PAGE_SIZE/SHIFT/MASK，避免 PMM 为了页大小 include
  整套虚拟内存。
- `include/mm/mm_vm.h`：
  - 定义 `vm_perm_t`（USER/KERNEL/KERNEL_MMIO）；
  - 定义 `phys_to_virt`/`virt_to_phys`（通过 `KERNEL_VMA`）；
  - 分发到各架构的 `arch/.../mm_vm.h`；
  - kernel root phys 的记录接口。
- `include/arch/x86_64/mmu.h`：4 级页表索引、PTE 位、`pte_t` union、CR3/TLB
  辅助、`PTE_NOFREE`/`PTE_KEEP` 软件位。
- `include/arch/x86_64/mem_layout.h`：`X86_KERNEL_VMA_OFF`、物理加载基址。

**代码 > 注释的一个实例**：`vm_perm_t` 的注释把 `VM_PERM_KERNEL` 写成
“内核态：RWX + 普通内存”，但 `x86_perm_to_flags()` 对它有 `PTE_NX`
（kernel 映射实际不可执行）；`VM_PERM_USER` 则没有 NX，实际是 RWX。读代码时
以实际位为准，并把这类不一致当作“权限模型还没细分”的信号，而不是偶然笔误。

### 4.2 `kernel/mm/x86_64/vmm.c` 的路径

1. `x86_walk_pt(page_dir, vaddr, alloc)`：逐级找；`alloc` 时在缺表处分配清零页；
   `x86_pte_is_leaf()` 防止把大页当中间表；最后返回 PT 的项指针。
2. `x86_perm_to_flags(perm)`：把权限枚举转 PTE 位；MMIO 用 PCD/PWT。
3. `mm_vm_map_pages()`：循环映射；遇到已有 PTE 或中间表分配失败就返回 -1。
   **它不回滚已建立的映射**；caller（如 `vm_create_user_process()`）失败时应
   销毁整个地址空间。
4. `mm_vm_get_paddr()`：查映射并返回 PA（不存在返回 0）。
5. `x86_copy_pt_recursive()` / `mm_vm_copy_user_space()`：fork 时递归复制页表；
   只遍历用户半区（level 4 限制），子 PGD 预先复制好内核高半区；
   - 普通 leaf：分配新页并 memcpy（eager copy）；
   - `PTE_NOFREE`：子进程共享同一物理页，`shared_page_ref()`；失败则 copy 失败；
   - `PTE_KEEP`：只复制 PTE，不加引用也不释放（页归设备句柄）；
   - 中间表：分配新表、递归。
6. `mm_vm_init_user_pgd()`：把内核 PML4 高半区复制进用户 PGD，避免用户态
   进入内核时缺映射。
7. `mm_vm_destroy_user_space()`：只销毁用户半区；leaf 按 KEEP/NOFREE/普通三种
   决定是否释放；然后释放中间表；最后释放 PGD 自己。
8. `mm_vm_unmap_page()`：清 leaf 并按同一套所有权规则处理，然后
   `flush_tlb_single(vaddr)`。它不释放中间表。
9. `mm_vm_switch_user()`：写 CR3；没有用 PCID，所以整 TLB 刷新。

### 4.3 读的时候要问的问题

- `mm_vm_map_pages()` 映射 N 页，第 k 页失败：调用者必须回滚；有没有 API 文档
  说明？`vm_create_user_process()` 的错误路径是否覆盖所有情况（已映射页、已建
  中间表、PGD）？用失败注入怎么证明？
- 更改/撤销映射后，什么时候 flush？x86 的 `invlpg` 只作用于当前 CPU；如果同一个
  用户 mm 正在多个 CPU 上运行，有没有远端 shootdown？当前代码里搜索
  `shootdown`/`flush_tlb` 能看到什么？这是“假设”还是“缺陷”，需要合同来回答。
- x86 页表权限是否覆盖了真实需求（如只读代码、COW、NX 数据）？`VM_PERM_USER`
  的位是什么？
- 用户 PGD 复制内核高半区；销毁时只能销毁用户半区，不能把内核页表页释放掉。
- 页表页从 PMM 分配，因此 PMM 失败会影响映射创建；这条失败链如何传播？
- `phys_to_virt` 假设内核 direct map 覆盖所有 PMM 管理的物理内存；如果以后有
  highmem/未映射物理内存，它就不成立。

## 5. `mm_struct` 与 `vm_user`

- `mm_struct_t` 从 task 中拆出地址空间：refcount、owns_pgd、pgd、heap/mmap/
  interp/exe_path。CLONE_VM 共享同一 mm（refcount +1），fork 复制。
- `mm_alloc()` 从静态池取对象；`mm_share()` 加 ref；`mm_put()` 减 ref，最后一个
  引用且 `owns_pgd` 时销毁用户页表。
- 销毁时先在锁内摘走 pgd 并置 state，锁外调用 `vm_destroy_user_process()`，
  因为销毁页表是长操作，不应占着池锁。
- `owns_pgd=false` 的内核任务 mm 不能销毁用户页表；这防止把内核地址空间（启动
  时记录/共享的根表）误释放。
- `vm_create_user_process()` 创建 PGD、注入内核映射、映射代码/栈、拷贝代码；
  任何失败都走完整销毁，避免中间页表和已映射页泄漏。
- 测试：`tests/unit-test/*` 与 Avatar 的 mm/mmap 测试；fork 是 eager copy，没有
  COW。不要把 kernel task 的 mm 和用户 mm 的生命周期混为一谈。

## 6. `shared_page.c`

- 用哈希桶 + 固定表记录 paddr -> refcount；当前容量 16384、512 桶；
- `ref` 表满返回 false；`unref` 找不到记录只报错、不 free；最后一个 ref 释放时
  在锁内调用 PMM；
- 用 `spin_lock_irqsave`；
- 锁序：`shared_page` 锁 -> PMM 锁；
- 关键历史：旧实现容量 4096 会在 17 MB mmap 时满，满后调用者继续装 PTE 导致
  unmap 找不到账本；`unref` 的兜底 free 会把仍在使用的页还回去。修复：
  - 容量增大；
  - 表满时复制/映射失败并回滚；
  - 找不到账本的 unref 不再 free；
  - `mmap`/`fork`/`munmap`/进程退出四条路径都必须遵守 PTE 的 owner 标志；
  - 对设备 buffer 增加 `PTE_KEEP`，与 `PTE_NOFREE` 区分。

思考：一个 side table 的容量/失败语义会传播到 mmap/fork/unmap/进程退出四条
路径。这就是“失败路径比 happy path 更重要”的真实例子。

## 7. 测试读法

`tests/unit-test/pmm_test.c` 中的顺序：

- `test_pmm_basic`、`test_pmm_large_allocation`：分配/释放/大块；
- `test_pmm_fragmentation`：先分配多块再释放部分、再分配大块；
- `test_pmm_reserved`：free 保留区必须失败且计数/位图不变；
- `test_pmm_double_free`：位图逻辑容量 + 二次释放拒绝；
- `test_kmalloc_kfree`：header、对齐、跨页、非法指针；
- `test_shared_page_refcount`：共享页计数；
- `test_pmm_stress`：持续分配，不释放；
- `test_pmm_boundary`：对齐与非法地址。

审查角度：

- 哪些用 `assert`，哪些只是日志/打印？`test_pmm_basic` 和
  `test_pmm_large_allocation` 释放后主要打印 free 计数，没有强断言；学习时要
  改成“释放后必须 == 初始值”，否则测试通过不代表没泄漏。
- stress 测试自己注释说没有释放分配的内存；这会让后续测试看到的 free 数更少，
  且掩盖真实的泄漏检查。更好的做法是保存每次分配并释放，最后与初始账对比。
- 缺的测试：SMP 并发、失败注入（元数据表满、页表页分配失败）、随机 seed
  持久化、共享页表满、设备 buffer 的 PTE_KEEP、TLB shootdown、fork 失败回滚。
- `tests/unit-test/kmem_test.c` 是 AArch64 页表测试，里面用
  `get_available_page_count()` 前后对比验证页表泄漏；它提供了一种“对比空闲页数”
  的测试手法，但它不是 PMM/kmalloc 的完整验收套件。

## 8. 哪些可以借鉴，哪些不要照抄

可以借鉴的：

- 把保留区作为独立状态，free 前检查，失败整笔不改账；
- 日志放锁外；
- 元数据容量/逻辑大小与物理范围严格对应；
- 失败路径走完整销毁，而不是只释放一部分；
- side table 满时显式失败；
- 用“改坏保护，测试应失败”的方式审查测试有效性；
- PTE/释放路径的所有权标志分层（NOFREE/KEEP）。

不要照抄的：

- `pmm_alloc` 的 0 哨兵（需要明确契约，库更适合状态+out）；
- 位图 4 GiB/保留区 16 项这类固定静态上限（mem-lab 用显式 arena，容量可配置）；
- 平台配置提供 RAM 范围，而不是 boot 内存地图；
- 页粒度 `kmalloc` 当作 slab；
- 全局单例分配器（不利于小实例确定性测试）；
- 粗粒度权限枚举和 eager fork（mem-lab 后续按需选做）；
- 只靠注释而缺少契约/测试的 API；
- 把日志/串口放进 allocator 锁内；
- 忽略 IRQ 上下文而使用普通 spinlock。

## 9. 带着问题读完后，回答

1. PMM 的三份状态（位图、保留区表、统计）如何保持一致？哪个操作最可能破坏它们？
2. 如果 `pmm_free_pages()` 先清位再检查 double free，哪些测试会失败？症状是什么？
3. `mm_vm_map_pages()` 失败时已经装入的 PTE 还在；如果调用者忘了销毁，页表页和
   已映射页各泄漏多少？如何用测试发现？
4. `mm_vm_map_pages()` 中 `x86_walk_pt(..., true)` 分配页表页，这一步失败时返回
   NULL；它有没有可能已经分配了上层表但失败在更下层？这些表怎么回收？
5. 为什么 `mm_vm_init_user_pgd()` 不能在用户进程运行后再去复制“当前 CR3”？
6. 用户 mm 销毁时，为什么只销毁 PML4 的用户半区？如果误销毁内核半区会怎样？
7. `x86_copy_pt_recursive()` 里 `PTE_NOFREE` 和 `PTE_KEEP` 的处理为什么不同？
8. `shared_page_unref()` 为什么要在锁内调用 `pmm_free_pages()`？如果解锁后再 free，
   并发下会出什么问题？锁序是什么？
9. `shared_page` 表满时，为什么调用者不能继续装 PTE？后续哪条路径会出问题？
10. 设备 buffer 映射 unmap 时应该走哪条路径？为什么不能用 NOFREE 凑合？
11. `kmalloc` 的 16 字节 header 和页粒度分配，在什么负载下会成为问题？如果你要
    改 slab，第一步会改什么契约？
12. 当前测试里哪些只是“能跑”，哪些真正能证伪错误实现？请列出至少三个你认为
    应该补的负向测试。

## 10. 内存虚拟化（终极目标）的阅读路线

> 相关目标/契约/阶段 8 拆分见 [内存虚拟化](memory-virtualization.md) 和
> [ADR 0002](adr/0002-arch-independent-memory-virtualization.md)。
> 下面只列 avatar-next 中与二级地址翻译直接相关的入口，按问题读。

### 10.1 接口形状

- x86_64：`include/arch/x86_64/ept.h`、`kernel/mm/x86_64/ept.c`
  - 每个 VM 一个 `ept_ctx_t`；空表即全 trap；
  - EPT PTE 的 R/W/X、内存类型、2 MiB 大页、`EPTP` 编码；
  - `map_page/map_block/map_range/lookup`、`map_lock`、`INVEPT`。
- AArch64：`include/arch/aarch64/stage2.h`、`kernel/mm/aarch64/stage2.c`
  - LPAE 3 级、`VTCR_EL2`/`VTTBR_EL2`、VMID；
  - AF/S2AP/XN、软件 owner 位、`stage2_lookup/map_*/tlb_flush`。
- RISC-V：`include/arch/riscv64/gstage.h`、`kernel/mm/riscv64/gstage.c`
  - Sv39x4、16 KiB 根表、`hgatp`；
  - G-stage PTE 与 Sv39 的关系、`hfence.gvma` 语义、负向 TLB 缓存。

读三份实现时先抽共同语义：per-VM context、空表 trap、按需分页、块映射、
lookup、TLB、destroy、所有权。再看每份的格式/对齐/失效差异。

### 10.2 缺页路径

- x86_64：`kernel/vmm/x86_64/vmx.c` 的 EPT violation 分支；
- AArch64：`kernel/vmm/aarch64/el2_run.c` 的 Data Abort/stage-2 处理；
- RISC-V：`kernel/vmm/riscv64/hext_run.c` 的 guest-page fault 处理；
- 加载期显式映射：`kernel/vmm/loader/guest_mem.c`。

带着这些问题读：

- RAM 缺页为什么不能推进 guest PC？MMIO 模拟为什么必须推进？
- 先判断 RAM 还是 MMIO 的顺序如果反过来，会出现什么症状？
- `map_block()==0` 时，为什么还要 `lookup()`？误判 OOM 的后果是什么？
- 两个 vCPU 同时缺页同一 2 MiB 块时，`map_lock` 的临界区覆盖了哪些步骤？
- 映射完成后的 TLB flush 在哪里？那个位置一定在真正跑该 vCPU 的核上吗？
- `nr_premap`、`nr_fault` 统计的语义是什么？有没有可能重复计数？
- 销毁时哪些页被释放？设备 MMIO、恒等 DMA 窗口、外部 pin 页怎么区分？

### 10.3 跨架构对照（提取通用语义，不复制三份实现）

| 语义 | x86 EPT | AArch64 stage-2 | RISC-V G-stage |
|---|---|---|---|
| 根/激活 | EPTP 写 VMCS | VTTBR_EL2/VTCR_EL2 | hgatp |
| 表项格式 | EPT R/W/X + memtype | LPAE + AF/S2AP/XN | Sv39-like |
| 空表 | 全 trap | 全 trap | 全 trap |
| 根对齐 | 4 KiB 表 | VTTBR 要求 | 16 KiB 根表 |
| 常见失效 | INVEPT（当前 CPU） | TLBI（当前 VTTBR） | hfence.gvma（操作数） |
| 大块 | PD 2 MiB | L2 2 MiB | L1 2 MiB |

注意：上表是语义对照，不是可以照搬的位定义；差异必须在后端接口里表达。

### 10.4 可以借鉴的与不要照抄的

可以借鉴：

- 空表即全 trap、按需分页、RAM/MMIO 先分类再处理；
- per-VM 独立 context，多 VM 不共享表；
- 缺页路径的 VM 级锁和“lookup 才是成功判据”；
- 页内容的清零/所有权/防跨 VM 泄漏；
- 2 MiB 块映射减少 VM-exit/EL2/HS-mode 往返；
- 各架构 TLB 失效语义的差异和失效前必须满足的前提。

不要照抄：

- 三份并行模板中的大量重复编排逻辑：mem-lab 的核心应抽出架构无关的
  区域/所有权/缺页/锁/失败语义，格式交给后端；
- `EPT_MAX_VMS`、`EPT_MAX_PT_TABLES`、`S2_MAX_L3_TABLES` 等固定静态槽位：
  avatar-next 是特定产品约束；库需要参数化容量或宿主提供 arena；
- 只把“本地 INVEPT”当成跨 CPU 正确性：要先写清 vCPU 固定核/销毁前停止等
  前提，否则库必须提供 shootdown 契约；
- “map_block() 返回 0 就是失败”的判断：这是已修过的真实 bug，库的 API 应
  用显式状态；
- 只在某个 GPA 范围内猜所有权：设备恒等窗口/外部 pin 页/共享页必须由后端或
  显式 owner 信息决定。
