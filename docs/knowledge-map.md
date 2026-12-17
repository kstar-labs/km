# Kernel 内存管理知识地图

> 配套 `MEM_LEARNING_PLAN.md` 使用。这里按“问题”组织，不按数据结构目录组织。
> 目标是建立能写代码、能审查代码、能解释失败模式的心智模型。
>
> 代码引用以 avatar-next（`../avatar-next/`）为主，Linux 为对照。未特别标注时，
> `include/...`、`kernel/...`、`docs/bugfix/...` 等路径都相对于 avatar-next 根目录；
> mem-lab 的文档路径相对于项目根。代码会变，引用时优先看符号/文件，不要依赖
> 行号。**当前代码和测试优先于这份文档。**

## 0. 学什么、学到什么程度

| 类别 | 内容 | 目标 |
|---|---|---|
| 主线（要自己实现） | boot 内存地图、物理页分配器（bitmap/buddy）、slab、页表与 vmalloc、并发保护、内存虚拟化（阶段 8） | 能写出契约、能解释每个失败路径、能测试 |
| 支撑（要能解释） | 元数据与所有权、失败回滚、TLB、锁/中断/IRQ、per-CPU 状态 | 知道放错会怎样，能设计测试暴露问题 |
| 背景（能定位问题即可） | page cache、LRU、reclaim、swap、OOM、NUMA、DMA/IOMMU、KASAN、大页 | 遇到相关代码能知道它在哪一层、解决什么问题 |

先不要陷进 `reclaim`、`cgroup`、`NUMA` 的细节。没有上面主线的账本和所有权
概念，读这些会变成背术语。

模块是**架构无关**的：这里讲的是通用的地址空间/翻译/所有权模型；x86 EPT、
AArch64 stage-2、RISC-V G-stage 只作为三个后端实例出现，格式和指令细节见
[内存虚拟化](memory-virtualization.md)。

## 1. 地址空间与三个“不是一回事”

### 1.1 五种地址

| 地址 | 谁使用 | 是什么 |
|---|---|---|
| 物理地址（PA） | CPU 关闭分页时、DMA 设备（直连时）、分配器描述 | 内存控制器上的实际位置 |
| 内核虚拟地址（KA） | CPU 运行内核代码 | 内核页表翻译后的地址；内核通常有 direct map，也有只靠页表存在的区域 |
| 用户虚拟地址（UA） | CPU 运行用户程序 | 每进程自己的页表翻译；内核也能通过页表访问 |
| 设备地址（IOVA） | 设备通过 IOMMU 发起的访问 | IOMMU 翻译到 PA；没有 IOMMU 时通常就是 PA |
| guest 物理地址（IPA/GPA） | guest 里的代码 | stage-2 页表翻译到宿主 PA；不是宿主 PA |

这些概念混在一起会写错释放逻辑。例如：传给设备的是 PA/IOVA，不是内核 VA；
unmap 掉一个用户 VA 不代表页没人用；分配器返回 PA 不代表能把它当指针解引用。

avatar-next 的 `phys_to_virt()`/`virt_to_phys()` 是“内核 direct map 偏移”的
特例（`include/mm/mm_vm.h`）。在 x86_64 上内核在高半区，用户 PGD 必须复制内核
高半区映射，否则 syscall/中断进入内核时页表会缺内核代码
（`mm_vm_init_user_pgd()`）。

实验底座初期用恒等映射（PA == VA），但这只是底座实现，**不能让模块核心依赖它**。
以后底座切换成高半区/direct map 时，模块的物理页接口不应该改。

### 1.2 分配、映射、所有权

三件事必须分开：

1. **分配**：从页分配器拿一个物理页，PMM 把它标为已用。
2. **映射**：在页表里建立 VA -> PA 的翻译。映射本身通常不拥有页。
3. **所有权**：谁负责最终释放这块物理页（页分配器对象、page cache、设备的
   dma_buf、共享页引用计数……）。

常见错误是把三者合并：在 `unmap` 里无条件 `free` 页；在 fork 时复制页表却没有
处理共享页引用；在设备 mmap 里用“共享页”语义去释放别人拥有的页。

记住问题：**unmap 之后，这块页还归谁？** 这个问题的答案必须写在 PTE 标志或
映射 API 的契约里，而不是靠调用者猜。

### 1.3 page / PFN / order

- 页是分配器的基本单位，常见 4 KiB；`PFN = PA >> PAGE_SHIFT`。
- 页表项通常存 PFN + 权限/标志，不存页的内容。
- buddy 的 `order` 表示 `2^order` 个连续页；order 0 是一页，order 1 是两页，
  依此类推。
- 大页（huge page）是更低层页表项直接映射大块，不是“分配了一个很大的普通页”
  的同义词；它涉及 TLB、页表项格式和分解/合并。先把普通页和 order 学清楚。

## 2. 内存账本与初始化

### 2.1 boot 内存地图不是“总内存减已用”

固件/bootloader 给的是多个区间，常见类型：

- 可用 RAM；
- 固件保留、ACPI、BIOS 区域；
- MMIO 空洞（物理地址存在，但不是可分配的 RAM）；
- 模块/initrd/内核映像/设备树等需要保留的区域。

QEMU Multiboot 会提供 `mem_lower`/`mem_upper`，也可能提供内存地图（取决于
flags）。不能只看 `mem_upper` 就假设 `[0, mem_upper)` 全是可用 RAM；真实机器上
有空洞和保留区。实验底座要保存原始区间，再做归一化：

- 半开区间 `[start, end)`；
- 页对齐（包含端向下/向上要明确）；
- 去掉不可用区间、裁剪到可管理范围；
- 合并相邻区间、排序、处理重叠；
- 保留内核映像、boot info、模块、元数据 arena。

要定义的量（不要只写名字，要写语义）：

- `present`：物理上存在且被固件报告的页/区间；
- `managed`：分配器实际接管的页/区间；
- `reserved`：被接管但永远不能分配出去的部分；
- `free`：当前可分配；
- `allocated`：当前已分配。

### 2.2 三个“账”与一个保留区表

`free + allocated + reserved = managed` 是基本等式（口径可以按实现调整，但必须
唯一、每次操作后成立）。位图只有一位时，“已分配”和“保留”都表现为 1；如果不
另存保留区信息，误把内核页 free 时你无法知道它不该被释放。

avatar-next 的做法：

- `pmm->bitmap` 存页状态；
- `pmm->reserved[]` 存半开区间和 tag；
- `pmm_free_pages()` 先查保留区，命中就整笔拒绝，一个 bit 都不动；
- `pmm_reserve()` 记录区间并统计“新标 1”的页数，重叠不重复计数。

`../avatar-next/include/mm/pmm.h` 和 `kernel/mm/pmm.c` 是这部分的好例子。也要
注意它的边界：固定 `PMM_MAX_RESERVED_RANGES=16`，位图上限 4 GiB @ 4 KiB 页。

### 2.3 元数据从哪来：bootstrap problem

你要管理内存，但管理内存本身需要内存（位图、free list、`struct page`、页表）。
这是 boot 阶段的核心问题：

- **静态数组**：简单、无需分配，容量固定。avatar 用 128 KiB 静态位图和固定
  保留区表。task-lab 也偏静态池。
- **早期 boot allocator**：Linux 的 memblock 先管理 boot 内存，再把空闲部分
  交给 buddy；它要能 reserve 物理区间、分配对齐块、记录 boot 期保留区。
- **宿主提供 arena**：mem-lab 推荐的方式——调用者给一块内存，模块只负责记账；
  模块初始化时检查容量，容量不足就失败。
- **自举后自管理**：等页分配器可用后，再从它那里拿页放元数据；这时必须处理
  递归、失败和初始化顺序，复杂度高。

mem-lab 的阶段 2 采用“宿主提供元数据 arena”。好处：可以用很小的假内存做
确定性测试，也可以让不同宿主选择静态池或 boot allocator；代价：arena 的大小和
对齐要求成为契约的一部分。

### 2.4 初始化的顺序

一个典型顺序（具体依赖架构，但概念相通）：

1. 早期页表/内核运行环境；
2. 从 boot info 取内存地图；
3. 保留内核映像、boot info、早期元数据；
4. 初始化页分配器，把可管理区间的空闲页交给它；
5. 初始化内核堆（slab）；
6. 初始化虚拟内存分配器（vmalloc/VA 区间）；
7. 之后再启动更多 CPU、建立每 CPU 状态。

avatar-next 的 `pmm_initialize()` 在 `kernel/main.c` 早期调用：先
`pmm_init`，再预留 kernel-image，再预留平台保留区和 rootfs，最后打印账目。
内核代码页被分配出去是很严重的错误，所以 kernel image reserve 失败就直接
`assert_always(0)`，而不是继续启动。

## 3. 物理页分配器

### 3.1 所有页分配器都要回答的七个问题

1. **分配单位**：一页？2^order？多大对齐？
2. **元数据在哪**：位图？空闲链表节点放在空闲页里？独立的 `struct page` 数组？
3. **如何记录空闲**：位、链表、树、buddy 的 `free_area`？
4. **如何找到合适块**：first-fit、next-fit、best-fit、buddy 拆分？
5. **失败时返回什么**：0 哨兵？显式状态 + out 参数？错误码？
6. **并发与上下文**：单核？需要锁？能否在 IRQ 中分配？关中断吗？
7. **所有权与检查**：free 怎样判断“这页确实是我分配的”？保留区怎么识别？
   double free 怎么处理？部分失败怎么做？

之后才是“性能/锁粒度/缓存”等优化。

### 3.2 bitmap 分配器

位图用 1 位表示一页的占用状态，查找连续 N 页需要扫描。优点：

- 实现直接，状态和区间操作容易验证；
- 天然支持“任意连续页数”请求（这也是 avatar-next 的选择）；
- 容易做保留区、double free、统计和调试检查。

代价：

- 扫描是 O(页数)，大内存/频繁分配需要 hint；
- 没有 order 概念，无法表达“需要 8 页但允许内部碎片”的 buddy 策略；
- 长期运行后的碎片模式不可控，查找策略要自己设计；
- “已分配/保留”需要额外表或第二位来区分。

avatar-next 用 `alloc_hint` 做 next-fit：从上次落点开始找，失败回绕。它还专门
处理了“位图逻辑容量 = `total_pages`”而不是“缓冲区字节数”，否则 hint 越过
`total_pages` 后会把 RAM 之外的页当空闲页发出去
（`bitmap_init` 的参数和 `tests/unit-test/pmm_test.c` 里的断言都值得看）。

### 3.3 空闲链表

把空闲页串成链表，分配时摘头，释放时插回。单页分配可以 O(1)。但：

- 节点放在空闲页本身，需要能访问这个页（direct map / 临时映射）；
- 找连续 N 页困难，通常需要扫描或额外结构；
- 无额外检查时，double free 会破坏链表或造成重复节点；
- 并发和调试都比位图更刺眼。

它是理解“元数据放哪里”的好例子，但 mem-lab 主线会做 bitmap → buddy。

### 3.4 buddy

buddy 把空闲块按 `order` 放到 `free_area[order]`：

- 分配 order N：从 order N 找；没有就从更高 order 拆，拆下来的 buddy 放回对应的
  低 order 列表；
- 释放：看自己的 buddy 是否也空闲，是就合并，直到不能合并；
- 一个 order N 的块包含 `2^N` 个连续页，起始物理地址需要 `2^N` 页对齐；
- buddy 块内不能跨越保留区/zone 边界。

> mem-lab 阶段 3 的实际实现没有用 `free_area[order]` 链表，而是用“每页 1 字节
> order/分配标记 + used/reserved 位图”表示自由块和已分配块；语义仍是 buddy 的
> 拆分/合并，`km_buddy_check()` 检查标记、位图、计数和最大合并。见
> [阶段 3 契约](stage3-contract.md) 和
> [阶段 3 ADR](adr/0003-buddy-order-allocator.md)。

常见实现要素：

- `free_area[order]` 链表的节点如何放在空闲页里（或放元数据表）；
- 如何从页反查 order/buddy（通常靠每页的 order 元数据或位图）；
- 如何判断 buddy 是否空闲、是否同一 zone；
- 如何统计每 order 空闲块数、分配/释放次数；
- 内部碎片（分配块大于请求，多余部分留在块内）与外部碎片（空闲总够但找不到
  连续块）。buddy 把外部碎片限制在可合并的块结构内，但不能消除。

Linux 的 buddy 还叠加了 zone、per-CPU pageset、watermark、migratetype、compaction
和 reclaim。先做“单 zone、无回收、无 per-CPU”的 buddy，把拆分/合并/边界/失败
路径和 invariant checker 做对，再谈这些扩展。

测试要点：

- 分配 order N 返回 `2^N` 页对齐块；
- 只有高 order 时能拆出低 order，多余 buddy 能正确入表；
- 相邻 buddy 都空闲时必须合并（递归）；
- 跨越保留区/管理边界不能合并；
- 同一块不能同时在两个 free list；
- 每次随机 alloc/free 后用独立 invariant checker 验证；
- 用小型实例制造 high-order OOM，再释放低 order 块验证恢复。

### 3.5 每 CPU 页缓存与“隐藏的页”

Linux 的页面分配器先看 per-CPU pageset（PCP），需要时从 buddy 批量补充、批量
归还。它减少了对 zone lock 的竞争，但带来新问题：

- 页在 PCP 里时，`free` 统计和 watermark 的账怎么保持准确？
- 一个 CPU 释放另一个 CPU 上缓存的页怎么办？
- CPU 进入 IRQ / 被迁移时，如何保证不访问错误的 per-CPU 状态？
- 缓存里的页对 OOM/compaction/reclaim 来说是不是“可用但不可见”？

mem-lab 把 per-CPU 放到阶段 5：先单核做对，再显式加并发和缓存。并发阶段要能
回答：缓存里的页谁拥有、如何 drain、统计如何对账、删除锁/关中断保护后测试怎么
失败。

### 3.6 Linux 的 zone / watermark / GFP（了解）

Linux 根据物理地址限制和用途划分 node/zone：

- `ZONE_DMA`/`ZONE_DMA32`：老设备/32 位设备寻址限制；
- `ZONE_NORMAL`：内核可直接访问的普通内存；
- `ZONE_HIGHMEM`：32 位系统上无法常驻内核 direct map 的部分，需要临时映射；
- `ZONE_MOVABLE`：内容可迁移，用于减少不可搬迁页造成的碎片；
- `ZONE_DEVICE`：设备内存。

watermark（min/low/high）：空闲页低于 low 唤醒 kswapd，低于 min 可能触发直接
回收；分配器根据 GFP flags 决定能否回收/睡眠/使用保留页。这些机制的共同目标
是“在压力和碎片下继续分配或可控失败”。mem-lab 本轮不实现它们，但要知道：

- 分配 API 的上下文（能否睡眠）往往决定它用哪类 flags；
- `GFP_KERNEL` 可能触发 reclaim，不能在 IRQ 上下文用；
- `GFP_ATOMIC`/`GFP_NOWAIT` 更可能失败，调用者必须处理失败；
- “分配失败”是正常契约的一部分，不是“内核出 bug”。

参考：[Memory Allocation Guide](https://docs.kernel.org/core-api/memory-allocation.html)、
[Physical Memory](https://docs.kernel.org/mm/physical_memory.html)。

### 3.7 返回地址还是状态？

用 0 表示失败在物理地址语境下有一个潜在歧义：数值上的物理地址 0 并不天然
“非法”，它是否可分配取决于平台的保留策略。如果 page 0 被保留（很多平台如此），
这个哨兵可能恰好可用；但库的契约最好**不依赖**这种假设。mem-lab 倾向于显式
结果（成功/失败）加 out 参数，或者明确的错误码；如果为了简洁使用 sentinel，
必须在契约里写清哪类地址永远不会返回。这个选择会在阶段 2 的接口审查中定下来。

## 4. 内核堆：slab/kmalloc

### 4.1 为什么需要 slab

页分配器最小单位是 4 KiB。如果内核只需要 64 字节对象，一页一对象会浪费 98%
以上，并且每个对象释放都要还一页。slab 把页切成固定大小的对象：

- **cache**：一种对象大小/对齐/构造函数；
- **slab**：从一个或多个物理页切出来的对象集合；
- **object**：cache 中的一项。

通用 `kmalloc` 是一组按 2 的幂（或特定大小表）组织的通用 cache；`kfree` 需要
能从指针找到对象属于哪个 cache/slab。专用对象可以用 `kmem_cache` 风格接口。

### 4.2 生命周期

```text
cache 创建
  -> 需要对象：优先从当前 slab 的 freelist 取
     -> freelist 空：从 partial slab 取
     -> 还没有：向页分配器要页，初始化 slab，切对象
  -> 释放对象：放回 freelist；slab 变空后按策略归还或缓存
  -> cache 销毁（必须先释放对象）
```

关键决定：

- 一个 slab 多少页/多少对象（内部碎片、外部碎片、锁竞争）；
- 如何记录 freelist（对象内嵌、slab 头、独立元数据）；
- `kfree(ptr)` 如何定位 cache/slab（按页对齐/页元数据/header）；
- 空 slab 是立即还页还是保留一批（缓存收益 vs 压力）；
- 大对象是否回退到页分配器，以及 `kfree` 如何识别；
- 对齐、清零、构造/析构、debug 元数据放哪。

> mem-lab 阶段 4 的选择：固定的 16..2048 字节 class；slab 元数据（描述符、
> 每对象位图、freelist 后继数组）在宿主 arena 中；empty slab 立即归还页
> 后端；大对象按 order 回退；slab 通过 `km_page_provider` 选择 buddy 或
> bitmap 作为页后端。见 [阶段 4 契约](stage4-contract.md) 和
> [ADR 0004](adr/0004-slab-page-provider-choice.md)。

### 4.3 元数据位置与 `kfree` 的难点

- **对象内嵌 header**：avatar-next `kmalloc` 在页首放 16 字节 header
  （magic + pages + size），返回 header 之后。这样 `kfree(ptr)` 不依赖 size；
  header 里 magic 在释放前置 0，能挡住一次简单 double free。
  - 好处：实现简单，pointer 的归属/大小校验集中；
  - 代价：小对象固定开销；header 与对象在同一页，越界可能破坏它；
  - 限制：页被重新分配后 magic 可能被新对象覆盖，跨复用的 double free 仍难
    检测（avatar 的注释明确承认这一点）。
- **独立 slab 元数据**：页首或页元数据数组记录 `struct slab`、cache、inuse、
  freelist；对象指针通过页框找到元数据。Linux 走这条路（`struct page`/`struct
  slab`/folio 等），适合通用和大量对象，也需要更完整的页所有权模型。
- **side table**：用哈希表记录特殊对象（avatar 的 `shared_page` 记录共享页的
  refcount）。容量有限、查找有成本，失败必须显式返回。

mem-lab 阶段 4 可以先用一种简单策略，但必须回答：`kfree` 怎么知道指针从哪来、
错误指针（页对齐指针、别人 cache 的对象、已释放对象）怎么处理、哪些情况能检测、
哪些只能靠调试设施。不要把“猜一个 header”当成完整的所有权证明。

### 4.4 边界与上下文

- `kmalloc(0)`：返回 NULL 还是唯一指针？契约必须明确；
- 最大 size：超过阈值回退页分配器/失败；`size + header` 是否溢出；
- 对齐：至少多少？是否保证更大对齐？页对齐需求应走页分配 API；
- 清零：`kmalloc` 是否清零？Linux 用 `kzalloc` 显式表达；avatar 的 kmalloc
  总是清零，这是安全选择但不是通用惯例；
- 可睡眠：slab 的慢路径可能向页分配器要页；如果页分配器会睡眠/回收，slab 就
  不能在 IRQ 里走慢路径。mem-lab 本阶段不实现回收，但仍要写清上下文；
- 并发：先单核；阶段 5 再加 per-CPU freelist 和锁。per-CPU 缓存让“对象释放到
  另一个 CPU 的 cache”成为一个必须定义的路径。

参考：[Memory Allocation Guide](https://docs.kernel.org/core-api/memory-allocation.html)、
Linux `mm/slub.c`、`mm/slab_common.c`。

### 4.5 调试面和“看起来对”的陷阱

- 对象越界写可能正好写到相邻对象的 freelist 指针或 slab 元数据；
- 释放后使用（use-after-free）在压力下可能表现为“随机另一个对象的数据”；
- double free 在对象被复用后，header 法很难识别；slab 元数据可以维护 freelist
  状态，但也需要额外信息；
- 计数器（inuse、free objects、slab 数）要与真实 freelist 一致；
- 测试必须释放所有对象后再检查页/qcache 账，不能只测“分配不崩”。

Linux 的 KASAN/KFENCE/SLUB debug/redzone/poison 是这类问题的防护网，本轮不需要
实现，但知道它们依赖什么（paint、侧表、边界、延迟释放等）有助于你想清 slab
元数据设计。

## 5. 虚拟内存、页表与 vmalloc

### 5.1 为什么内核也需要页表

- **direct map**：把全部（或大部分）物理 RAM 映射到一段内核虚拟地址，便于
  内核用指针访问页、位图、slab freelist、页表页。内核里 `phys_to_virt` 通常就是
  这个映射的偏移。
- **非连续映射**：`vmalloc` 让虚拟地址连续，背后可以由不连续的物理页拼成；
  适合不要求物理连续、体积大或使用稀疏的对象。
- **保护和隔离**：只读、不可执行、用户/内核权限；用户地址空间和内核地址空间的
  地址范围隔离；MMIO 使用非缓存属性。
- **guard page**：在映射边缘留不可访问页，越界会 fault 而不是静默破坏邻接对象。
- **大页**：减少页表和 TLB 压力，但需要对齐/拆合，且对碎片敏感。

页表本身的存储必须来自页分配器。这会形成递归：要映射页，先要页表页；而页表页
又要被映射才能填写。内核的 direct map（或早期的恒等映射）就是解决这个问题的
关键基础设施。

### 5.2 x86_64 四级页表

48 位虚拟地址拆成 PML4/PDPT/PD/PT 各 9 bit + 12 bit 页内偏移（每级 512 项）。
遍历时：

- 某一级 entry 不存在且需要映射：分配一节页表（清零），在父项装表项；
- 到达最后一级 PT：装 leaf PTE（PFN + 标志）；
- 大页可以在更高级 leaf（PS=1），跳过后续层；
- 权限在各级都要正确（比如用户页要求沿途 USER，否则用户访问 fault）；
- 页表的物理页需要能被 CPU/内核访问，通常通过 direct map 访问其内容。

> mem-lab 阶段 6 的 page walk 采用几何驱动：`levels`/每级索引 shift/bits/
> 根表 bytes+align 由后端提供；核心只理解 ABSENT/TABLE/LEAF。当前支持
> x86_64 4-level/EPT、AArch64 4K/stage-2、RISC-V Sv39/Sv39x4 G-stage；
> Sv39x4 根表 16 KiB/2048 项、11-bit 根索引。阶段 6b 增加了基础页
> map/unmap、表页分配/清零/回滚、大页拆分；阶段 6c 又加了范围事务、
> 根表 alloc/destroy 和整树销毁。阶段 6d 已完成真实激活、本地 TLB/BBM 和跨
> CPU shootdown，`km_vmalloc` 提供 VA/guard/非连续页映射。阶段 5 进行中：
> STB 单头 + kt-demo 的 PMM per-CPU 页缓存/远端释放/缓存边界已在 4/8 CPU
> 通过；中央 PMM 仍由单锁串行化。buddy/slab 和页表并发仍待做。
> 见 [阶段 6a 契约](stage6a-contract.md)、
> [阶段 6b 契约](stage6b-contract.md)、
> [阶段 6c 契约](stage6c-contract.md)、
> [阶段 6d 契约](stage6d-contract.md)、
> [`km_vmalloc` 契约](vmalloc-contract.md)、ADR 0005/0006/0007/0011/0012。

avatar-next 提供了一个可读的 walk/map 实现：

- `include/arch/x86_64/mmu.h`：PTE 位、索引宏、walk 辅助、TLB 操作；
- `kernel/mm/x86_64/vmm.c`：`x86_walk_pt()`、`mm_vm_map_pages()`、
  `mm_vm_get_paddr()`、`mm_vm_copy_user_space()`、`mm_vm_destroy_user_space()`。

读的时候注意：

- `x86_walk_pt()` 的 `alloc` 参数决定“只查”还是“必要时建中间表”；
- `mm_vm_map_pages()` 在失败时**不会自动撤销**前面已装的 PTE；调用者要回滚。
  `vm_user.c` 的 `vm_create_user_process()` 在错误路径调用整棵销毁，是这种契约
  的一个例子；
- 中间页表页的释放只在销毁整棵地址空间时做；`mm_vm_unmap_page()` 通常只拆/
  清 leaf，留下空表，避免频繁分配释放；
- `mm_vm_unmap_page()` 清 PTE 后调用 `flush_tlb_single()`。**顺序很重要**；
- 用户 PGD 需要复制内核高半区，否则中断/异常进入内核会坏；
- `mm_vm_kernel_root_phys()` 在启动时保存内核根表，因为用户进程运行时 CR3 已
  指向用户 PGD，不能再去“读当前 CR3”找内核根表。

### 5.3 TLB 失效是正确性的一部分

TLB 缓存 VA -> PA 翻译。只改页表而不使 TLB 失效，CPU 可能继续使用旧翻译：

- 把 VA 改映射到新页：旧翻译让你访问/写入旧页；
- 撤销映射后把页还给分配器：别的对象可能已经拿到这个页，旧翻译仍指向它，
  造成 use-after-free；
- 修改权限：旧 TLB 项可能仍允许访问；
- 释放页表页：页表页本身的旧翻译也可能还在 TLB；
- 多 CPU 上其他核心的 TLB 也要失效（TLB shootdown），只清本地不够。

x86 可用 `invlpg` 清单页、写 CR3 清整 TLB（未用 PCID 时）；现代系统用 PCID/
INVPCID 避免全刷。设计 unmap API 时要写清：谁负责 flush、在释放页之前还是
之后、跨 CPU 怎么通知、批量 unmap 时是否合并 flush。

### 5.4 vmalloc 与 direct map 的选择

- `kmalloc`/页分配器：物理连续；可快速得到 direct map 地址；适合需要物理连续
  的对象（DMA、页表、硬件队列）。
- `vmalloc`：虚拟连续，物理不连续；需要额外映射和 TLB 成本；适合大缓冲区、
  稀疏对象、内核模块/大结构体数组；不能用于需要物理连续的场景。
- 二者的分配器不同：vmalloc 先分配 VA 区间（VA 空间本身也是一种资源），再从
  页分配器拿页并逐页映射。`vfree` 要撤销映射、TLB flush、释放物理页、释放 VA。
- Linux 的 `kvmalloc` 会先尝试 `kmalloc`，失败再 `vmalloc`；调用者必须知道返回的
  内存不一定物理连续。mem-lab 以后可选做。

### 5.5 用户地址空间（概念）

Linux 用户进程有 `mm_struct` + VMA（`vm_area_struct`，现代内核用 maple tree
管理），VMA 描述一段虚拟地址范围的权限、文件/匿名、共享/私有等。缺页时：

- 匿名页：分配零页/新页；
- 文件页：从 page cache 找/读；
- 写只读 COW 页：复制，改 PTE 权限，refcount 减旧减新；
- 访问越界/权限不符：SIGSEGV。

avatar-next 目前的边界（用来对照“还缺什么”）：

- 有 `mm_struct_t`（refcount + owns_pgd + pgd）；
- `vm_create_user_process()` 创建页表并映射代码/栈；
- fork 目前是**eager copy**（复制每个 leaf 物理页），不是 COW
  （`../avatar-next/docs/EXECUTION_MODEL.md` 明确写了）；
- 没有完整 VMA 模型；`sys_mprotect` 也只在 PROT_NONE/非 NONE 之间做简化处理；
- guest 的 stage-2/EPT 有按需缺页分配（`kernel/mm/*/stage2.c`、`ept.c`），那是
  内存虚拟化路径，不是用户进程 COW 路径；
- `shared_page` 处理共享页引用计数，`PTE_NOFREE` 表示“unmap 不释放，交给共享
  页引用计数”；`PTE_KEEP` 表示“这个页根本不属于此映射，只拆表项”。

不要把“guest 按需分页”误当成“用户进程有完整 VMA/COW”。这是两条线。

### 5.6 内存虚拟化：二级翻译（终极目标，阶段 8）

内存虚拟化是在普通虚拟内存之上再叠一层翻译：

```text
GVA --guest 页表--> GPA --stage-2/EPT/NPT/G-stage--> HPA
```

- guest 操作系统控制第一级（GVA→GPA）；宿主/VMM 控制第二级（GPA→HPA）。
- guest 物理地址空间通常由 RAM 窗口 + MMIO/空洞组成；初始二级页表可以为空，
  访问任何未映射 GPA 都触发 fault（空表即全 trap）。
- RAM 缺页时，VMM 让模块分配宿主页并装二级映射，然后让 guest 重试原指令
  （**不推进 PC**）；MMIO 模拟则替 guest 完成访问（**推进 PC**）。顺序和
  PC 处理都很容易写反。
- 多 vCPU 会同时缺页同一页/同一 2 MiB 块；必须串行化“查找→分配→装表”，
  并保证“兄弟 vCPU 已装好”被视为成功，而不是 OOM。
- leaf 页的所有权必须显式：设备 MMIO、DMA 恒等窗口、外部 pin 的页不能被
  VM 销毁释放；模块自己从页分配器拿的页才归它释放。
- 不同架构的二级页表格式/TLB 指令不同：x86 EPT、AArch64 stage-2、RISC-V
  G-stage（`hgatp` 根表 16 KiB、`INVEPT`/`TLBI`/`hfence.gvma` 的作用域也不同），
  但它们的**内存侧语义**（按需映射、查询、失效、销毁、并发）是同一套问题。
- 模块的架构无关核心只应包含这套通用语义；格式、根表对齐、表项编码和 TLB
  指令由翻译后端/port 提供。

详细边界、各架构差异、阶段 8 拆分、失败/所有权/TLB/并发契约以及 avatar-next
的 EPT/stage-2/G-stage 阅读路线见
[内存虚拟化](memory-virtualization.md) 和 [ADR 0002](adr/0002-arch-independent-memory-virtualization.md)。

## 6. 页生命周期、共享与回收

### 6.1 refcount 与 mapcount

- **refcount**：有多少个“所有者/引用”持有这个页（页缓存、映射、DMA pin、
  内核对象等）；最后一个引用释放才归还分配器。
- **mapcount**：有多少个页表映射指向它。一个页可以只有一个 refcount 但有多个
  映射（例如共享映射），也可以被内核持有但暂时没有映射。

卸载一个映射不一定减少引用；释放一个引用不一定需要卸载映射（但要先确认没有
别的人还能访问）。这两个计数混用会造成泄漏或提前释放。

### 6.2 共享页的账本

avatar-next `kernel/mm/shared_page.c` 是一个很好的小模型：

- `shared_page_ref(paddr)` / `shared_page_unref(paddr)` 用哈希表记录 refcount；
- 表容量有限（当前 16384 项、512 桶），满时 `ref` 返回 false；调用方必须先处理
  失败再装 PTE，否则 unmap 时找不到账本；
- `unref` 找不到记录时只报错，不释放页（旧实现会兜底 free，导致“页还别人在用”）；
- 最后引用释放时，在**持有 shared_page 锁**的时候调用 `pmm_free_pages()`，锁序
  是 shared_page -> PMM；否则“摘账本 → 解锁 → free”之间另一个 CPU 可能为同一
  paddr 新建记录，随后页被释放，账本指向已回收的页；
- 表的锁用 `spin_lock_irqsave`；容量和哈希是为了 fork/mmap 大量共享页不退化。

这些细节说明：**共享不是“多个人指同一个地址”**，而是有明确的引用计数、失败
路径和锁序。

### 6.3 Linux：page、folio、page cache、LRU、reclaim

（本轮只要求能定位和解释，不要求实现。）

- 物理页由 `struct page` 描述；为了支持多页对象/大页/页缓存，现代内核大量使用
  `struct folio`（一个或多个连续页的头部页）。
- 文件内容缓存在 page cache；页可被映射到多个进程；dirty/writeback 状态；
- 内存压力时，kswapd/直接回收扫描 LRU，尝试回收可回收页；匿名页可能 swap；
- 无法回收时可能 OOM；页面可被 pin（DMA/GUP）阻止回收；
- highmem（32 位）需要 kmap，这是页表/direct map 不够用的历史场景。

理解重点：**slab 里的空闲对象是“可释放的缓存”还是“内核必须持有的对象”，决定
了它是否可回收**。通用 kmalloc 对象通常由调用者负责 free，不是回收器自动回收；
page cache 页是另一种生命周期。不要把 reclaim 当万能的“内存释放器”。

### 6.4 DMA/IOMMU（了解）

- 设备通过 DMA 读写内存；设备看到的是 PA 或 IOMMU 翻译后的 IOVA，不是内核 VA。
- CPU cache 和 DMA 的一致性：x86 通常有硬件一致性；一些 ARM 平台需要显式
  cache 维护。Linux 的 coherent/streaming DMA API 处理这些差异。
- 有 IOMMU 时，设备只能用被映射到它的 IOVA；这提供隔离，也需要额外的页表/
  对象生命周期。
- DMA buffer 的页可能被 pin 住；用户 mmap 设备 buffer 时，**页归驱动/dma-buf
  所有**，unmap 只能拆用户映射，不能 free 页。avatar-next 的
  `docs/bugfix/DEVICE_BUFFER_MMAP_OWNERSHIP.md` 讲的就是这个所有权问题。

## 7. 并发、锁、IRQ 与 per-CPU

内存分配器是并发热点：很多 CPU 同时 alloc/free，同一个 CPU 也可能在任务上下文
和 IRQ 上下文之间切换。需要回答：

- 哪些数据是全局共享的（位图、free_area、统计、slab partial list）；
- 哪些是 per-CPU 的（local cache、当前 CPU 指针）；
- 一个 CPU 修改另一 CPU 的 per-CPU 数据需要什么锁/中断保护；
- 分配器锁被持有的时间是否包含日志、页清零、页表操作等长操作；
- 分配器是否会在 IRQ 中被调用；如果是，普通 spinlock 不够，要 irqsave/关本地
  中断，且不能在 IRQ 里睡眠；
- 失败路径是否释放锁、是否回滚。

task-lab 已经学过的经验可以直接迁移：

- per-task/per-CPU/全局状态放错会留下不可抢占的 CPU 或覆盖另一个 CPU 的状态；
- 持锁不能睡眠；IRQ handler 不能调度/睡眠；
- IRQ flags 保存在调用点局部变量，不放在共享锁对象里；
- 锁的获取顺序必须固定并写出来；死锁通常不是“锁不够多”，而是“顺序错了”或
  “持锁去做长事”。

内存特有的例子：

- 释放页到 per-CPU 缓存时，如果 CPU 被抢占/迁移，可能把页放进错误 CPU 的缓存；
- 一个 CPU 释放另一个 CPU 持有的页（远端释放）必须回到 owner 的 per-CPU 或其他
  安全路径；
- 统计（free pages）如果只在全局锁下更新，per-CPU 缓存的页会让视图滞后；
- 锁被持有期间不能调用可能再次进入分配器的东西，否则递归/死锁；
- `shared_page` 的锁序、PMM 锁内的操作、日志在锁外的原因都值得读。

mem-lab 在阶段 2–4 明确单核，阶段 5 才引入这一整块；这是一次引入一种复杂度的
安排，不是遗忘并发。当前采用的方式是：**km 保持无锁、纯内存**，阶段 5 的
SMP/per-CPU/TLB 验证放在 `task_lab_demo/kt-demo` 中。PMM 使用 km 的可选
`km_page_cache` + `km_page_provider`；宿主负责 CPU 映射、锁和 OOM 回收，
慢路径锁序固定为 central -> cache。阶段 6d 已把 CR3/INVLPG 这类激活/TLB
操作放到宿主的 `km_mmu_ops` 上，核心仍不直接写寄存器；x86_64 单核真实激活、
本地 #PF 负向、BBM 和跨 CPU shootdown 均已通过。`km_vmalloc` 作为可选 VA 层
提供 guard/非连续页映射。回写顺序是 demo 复现/验证 → mem-lab/km 或 kt 修复 →
重新发布 STB 单头。

## 8. 失败模式清单

| 症状/风险 | 根因 | 最小测试 |
|---|---|---|
| partial free：部分页释放成功、部分失败，统计漂移 | 先清位记账、后做合法性检查 | 请求中包含一个空闲页/保留页，检查所有页状态和统计 |
| 释放内核/保留页 | 位图只有“已用”一位，无法区分保留 | 对保留区 free，要求整笔拒绝 |
| double free 破坏账本 | 不做状态检查或只检查一部分 | 同页 free 两次；free 一块含空闲页的区间 |
| OOM 时留下半映射/半分配 | 失败路径不回滚 | 注入中间页分配失败，检查页/页表/VA 账 |
| 释放后仍可访问 | unmap 未 flush TLB；地址空间切换/页表页释放遗漏 | 重映射同 VA 到新页，验证看到新数据；跨 CPU 验证 |
| 共享页被提前释放 | unmap 当 free；refcount 表满/silent 失败 | 引用计数表满、fork/munmap 组合 |
| 设备页被 munmap 释放 | 映射所有权与页所有者混淆 | 用户 unmap 一个“只借映射”的设备页，检查驱动仍拥有 |
| slab double free 未检测 | header magic 被新对象覆盖/没有 freelist 状态 | 释放再分配同页，验证可检测边界 |
| 统计读不一致/underflow | 并发更新无锁/半更新 | 并发分配/释放，统计检查；删锁做负向验证 |
| 日志导致死锁/性能灾难 | 在热点锁内做串口输出 | 读 avatar pmm.c 的“日志放锁外”注释，审查 |
| 模块递归/自举死锁 | 元数据分配调用自己的分配器 | 小内存实例、元数据来自独立 arena，检查初始化失败路径 |
| 越界/溢出 | `size + header` 溢出；区间合并溢出 | 极大 size、`end < start`、页对齐边界测试 |
| per-CPU 缓存“藏页” | 统计不含缓存/缓存不回灌 | drain、OOM、远端释放测试 |
| 失败接口返回成功 | void 函数吞错、日志代替返回 | 负向测试检查返回值与状态 |

## 9. 读 avatar-next 的源码路线

按这个顺序读，每次带一个具体问题：

1. `include/mm/pmm.h` + `kernel/mm/pmm.c`
   - 问题：保留区、double free、整笔拒绝、next-fit、锁内/锁外日志分别由哪个函数、
     什么顺序保证？`pmm_init` 的 bitmap 逻辑容量为什么重要？
2. `include/mm/kmalloc.h` + `kernel/mm/kmalloc.c`
   - 问题：header 里放了什么？`kfree` 怎么拒绝非法指针？为什么它还不能叫 slab？
     跨复用 double free 为什么检测不到？
3. `include/mm/page.h` + `include/mm/mm_vm.h` + `include/arch/x86_64/mmu.h`
   - 问题：页大小/PTE 标志在哪里唯一定义？`phys_to_virt` 假设了什么？
4. `kernel/mm/x86_64/vmm.c`
   - 问题：map 失败时谁回滚？TLB 何时 flush？table 页何时回收？用户 PGD 为什么
     要复制内核高半区？
5. `include/mm/mm_struct.h` + `kernel/mm/mm_struct.c` + `include/mm/vm_user.h` +
   `kernel/mm/vm_user.c`
   - 问题：地址空间对象的 refcount/owns_pgd 解决什么问题？销毁为什么放到锁外？
     `vm_create_user_process` 的失败路径覆盖了哪些资源？
6. `include/mm/shared_page.h` + `kernel/mm/shared_page.c`
   - 问题：为什么需要 side table？表满为什么必须返回失败？为什么最后释放要在锁
     内调用 PMM？锁序是什么？
7. `tests/unit-test/pmm_test.c`、`tests/unit-test/kmem_test.c`
   - 问题：哪些断言在验证不变量？哪些测试只是打印没有判定？哪些场景没覆盖
     （SMP、失败注入、随机种子、表满、页表回滚）？
8. `docs/bugfix/DEVICE_BUFFER_MMAP_OWNERSHIP.md`、
   `docs/bugfix/MMAP_SHARED_TABLE_OVERLAP.md`
   - 问题：真实 bug 的根因是什么？修复为什么要同时改多条路径？如果只修一条，
     症状是什么？

更细的说明见同目录的 `avatar-next-mm-reading.md`。

## 10. Linux 对照阅读（按问题找，不要通读）

| 问题 | Linux 入口 |
|---|---|
| boot 内存地图、早期 reserve、把内存交给 buddy | `mm/memblock.c`、`mm/page_alloc.c` 的初始化 |
| 物理页/zone/NUMA/统计 | `include/linux/mmzone.h`、`mm/page_alloc.c` |
| buddy 拆分/合并、PCP、watermark、压缩/回收 | `mm/page_alloc.c` |
| slab cache、per-CPU freelist、partial slabs | `mm/slub.c`、`include/linux/slab.h` |
| 内核虚拟地址、vmalloc、映射/TLB | `mm/vmalloc.c` |
| 页表遍历、缺页、COW、mmap | `mm/memory.c`、`mm/mmap.c`、`mm/huge_memory.c` |
| `struct page`/folio、refcount、page cache、LRU | `include/linux/mm_types.h`、`mm/filemap.c`、`mm/swap.c` |
| DMA/IOMMU 生命周期 | `kernel/dma/`、`drivers/iommu/`（概念了解） |

官方文档入口：

- [Linux MM 文档索引](https://docs.kernel.org/mm/index.html)
- [Memory Allocation Guide](https://docs.kernel.org/core-api/memory-allocation.html)
- [Physical Memory](https://docs.kernel.org/mm/physical_memory.html)
- 注意：截至本文编写时，`Boot Memory`、`Page Allocation` 等章节还是空 stub；
  文档不完整，API 参考和源码是更可靠的依据。

## 11. Checkpoint：进入阶段 2 之前，用自己的话回答

先自己答，再让 AI 追问；回答不出的回到对应章节或源码。重点不是背术语，而是能
指出“哪个不变量、哪个测试、删掉保护会怎样”。

1. PA、内核 VA、用户 VA、IOVA、guest IPA 的区别是什么？为什么“分配了一页”不等于
   “内核可以用指针对它读写”？
2. 内存地图里“存在/被管理/空闲/保留”分别是什么意思？为什么不能只看
   `mem_upper`？
3. `pmm_init()` 的位图逻辑容量为什么必须等于 `total_pages`，而不是位图缓冲区
   大小的 8 倍？
4. 为什么保留区需要单独的记录？如果只在位图里把保留页标 1，会发生什么？
5. “double free 整笔拒绝”比“发现一页就报错并停止”多保证了什么？如果先释放
   一半再报错，账本会怎样漂移？
6. 为什么占住 PMM 锁时不应打日志？avatar-next 把日志移到解锁之后，代价和收益
   分别是什么？
7. 用 0 作为 `pmm_alloc` 失败哨兵，什么时候会有歧义？如何设计一个没有歧义的
   接口？
8. buddy 的 order 是什么？只有 order 3 空闲块时，申请 order 0 会发生什么？
   释放 order 0 时什么时候能合并？为什么块起始地址必须对齐？
9. buddy 和 slab 各自产生哪种碎片（内部/外部）？为什么 slab 适合小对象？
10. 只用对象内嵌 header，`kfree` 能检测哪些错误指针、不能检测哪些？如果对象被
    重新分配给新调用者后再 double free，会发生什么？
11. 为什么 kmalloc 的返回内存物理连续，而 vmalloc 不保证？各自适合什么场景？
    什么时候会用 `kvmalloc` 这类接口？
12. 修改/撤销页表映射后，为什么必须处理 TLB？为什么要在把页还给分配器之前
    处理，而不是“等下次分配时再说”？
13. 页表遍历中途分配中间页表失败时，已经建立的映射和页表页该怎么处理？你如何
    用确定性失败注入测试这条路径？
14. `PTE_NOFREE` 与 `PTE_KEEP` 的语义区别是什么？为什么设备 buffer 不能简单地
    标成 `NOFREE`？
15. 共享页引用计数表满了时，为什么必须让 `mmap`/fork 失败？如果静默继续装
    PTE，后续 unmap 会出什么问题？
16. avatar-next 的 fork 是 eager copy，它和 COW 在所有权/refcount 上有什么区别？
    “按需分页的 guest stage-2”为什么不能当成用户 COW 的例子？
17. per-CPU 页缓存里的页在统计上算 free 还是 allocated？如果另一个 CPU 要分配
    内存或 OOM 回收，怎么把它们算进去？
18. 把单核分配器改成 SMP 安全，需要在哪里加锁或关中断？举一个“删掉保护后应该
    失败”的测试。
19. 为什么用小型假内存 + 可实例化的 allocator 做 OOM/边界测试，比在 256 MiB
    真实内存上填满更好？测试要断言哪些账？
20. 选一个 avatar-next 的 bugfix 文档，用自己的话复述：根因、失效链、修复点、
    回归测试分别是什么。
21. 为什么需要 GVA→GPA→HPA 两级翻译？guest 和宿主各自控制哪一级？为什么
    guest 的 GPA=0 不能直接映射到宿主 PA=0？
22. 为什么 guest RAM 缺页时通常不推进 guest PC，而 MMIO 模拟要推进？两条路
    走反了会分别出现什么症状？
23. `map_block()` 返回值 0 可能同时表示“兄弟 vCPU 已装好”和“PMM 没页”；
    为什么？怎样设计 API/成功判据才能避免这个歧义？
24. 多 vCPU 同时访问同一 GPA/同一 2 MiB 块时会发生什么？锁要保护什么？
    `lookup()` 在并发 fault 的成功判据中起什么作用？
25. 为什么 stage-2 页表不能直接复用普通 x86/AArch64/RISC-V PTE 的格式/位定义？
    至少说出 EPT 和普通 x86 PTE 的一个差异。
26. 解除二级映射后为什么必须处理 TLB？x86 INVEPT、AArch64 TLBI、RISC-V
    hfence.gvma 的作用域/前提有什么不同？
27. 销毁一个 VM 的地址空间时，哪些 leaf 页可以释放，哪些不能？设备 MMIO、
    DMA 恒等窗口、外部 pin 的页各自归谁？
28. 如果核心要架构无关，二级翻译后端接口至少要暴露哪些几何/操作/TLB 语义？
    哪些工作应留在宿主/VMM，而不是塞进核心？

## 12. 一句话总结

**分配器不是“找一块空闲内存”，而是“在可验证的所有权、上下文和失败语义下，
维护一份永远能对上账的页/对象状态”。** 这是所有 kernel 内存代码的地基；
架构无关的二级翻译则在“GPA→HPA”这层重复同一套问题，并额外引入 guest/宿主
两级控制、并发缺页和跨架构 TLB 语义。
