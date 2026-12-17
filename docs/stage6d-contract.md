# 阶段 6d 契约：真实激活与 TLB

> 状态：**6d-1（x86_64 单核激活）完成；6d-2（本地 TLB 失效/BBM）和
> 6d-3（跨 CPU shootdown）仍待做。**
> 真实激活、本地 TLB 失效、break-before-make、跨 CPU shootdown 同属本阶段。
> 关联：[阶段 6a](stage6a-contract.md)、[阶段 6b](stage6b-contract.md)、
> [阶段 6c](stage6c-contract.md)、
> [ADR 0011](adr/0011-mmu-activation-tlb-ops.md)、
> [日志](stage-logs/stage6d-x86-activation.md)。

## 1. 目标与阶段拆分

阶段 6 的页表格式、walk、map/unmap、范围和根表生命周期已经完成；本阶段
补上“页表真正被 CPU 使用”所需的最后一段：

| 子步骤 | 内容 | 状态 |
|---|---|---|
| **6d-1** | 通用 `km_mmu_ops` 接口；x86_64 单核真实 CR3 激活 | **完成** |
| **6d-2** | 本地 TLB 失效的负向验证；break-before-make/barrier；权限/重映射契约 | 待做 |
| **6d-3** | 跨 CPU shootdown、IPI/IPI-ack、根表释放顺序、激活状态跟踪 | 待做 |

三个子步骤属于同一个阶段；不为“写 CR3/SAT P/VTTBR/hgatp”和
“break-before-make/shootdown”分别建阶段。

## 2. 架构边界

`km` 核心**不**直接写 CR3、SAT P、VTTBR、hgatp，也不直接执行 INVEPT/TLBI/
INVLPG。核心提供通用的 `km_mmu_ops` 接口：

```c
struct km_mmu_ops {
    void *ctx;
    km_status_t (*activate)(void *ctx, const struct km_page_format *format,
                            uint64_t root_pa);
    void (*flush_range)(void *ctx, uint64_t va, uint64_t size);
    void (*flush_all)(void *ctx);
    void (*barrier)(void *ctx);
};
```

- `activate`：把指定根表设为当前 CPU/宿主的翻译根；不支持的格式返回
  `KM_ERR_UNIMPLEMENTED`。
- `flush_range`/`flush_all`：只失效**本地** CPU 的 TLB；必须包含架构需要的
  排序/屏障。跨 CPU shootdown 不在本接口中。
- `barrier`：供后续 break-before-make 序列显式使用。
- km 对宿主回调和错误码做薄封装（`km_mmu_activate()` 等），但不检查宿主是否
  真的执行了正确指令；这由架构宿主实现和测试负责。
- 不增加 km 的必需 host port：旧宿主仍只需四个 host port；需要的宿主提供
  `km_mmu_ops`。
- `km` 发布核心仍不包含架构汇编；x86_64 原生实现属于 mem-lab 的
  `arch/x86_64` 宿主。

完整的 `km_mmu_ops` 细节和 root 生命周期约定见
[ADR 0011](adr/0011-mmu-activation-tlb-ops.md)。

## 3. 6d-1 实现

### 3.1 x86_64 宿主实现

新增：

- `include/arch/x86_64/mmu.h`：CR3/CR4、INVLPG、MFENCE 的 arch 封装；
- `arch/x86_64/mmu.c`：`arch_x86_64_native_mmu`；
- `include/km/mmu.h` / `kernel/mmu.c`：通用激活/TLB 接口与薄封装。

x86 宿主目前只激活普通 4-level 内核页表：

- 校验 `format` 是 `km_page_format_x86_64_4level`；EPT 等格式返回
  `KM_ERR_UNIMPLEMENTED`，不会误写 CR3；
- 校验 root 非零、按 `root_align` 对齐；
- `mfence` 排序后写 CR3，再 `mfence`；
- `flush_range` 逐 4 KiB 执行 `INVLPG`，起始/结束各一个屏障；
- `flush_all` 优先通过临时关闭/恢复 CR4.PGE 刷掉 global 项，否则重载 CR3；
- `barrier` 为 `MFENCE`。

当前 x86 实现不支持 PCID；这一点在后续若启用 PCID/ASID/VMID 时需要扩展
`km_mmu_ops` 的上下文语义和测试。

### 3.2 真实激活测试

`make test-activation` 运行：

```text
[PASS] activation.mmu-api
[PASS] activation.x86_64-cr3
mem-lab: tests passed=2 failed=0
mem-lab: PASS
```

测试做的事情是真实硬件路径，不是 mock：

1. 用 `km_pgtable_alloc_root()` 分配独立 4-level 根；
2. 用 `km_pgtable_map_range()` 以 4 KiB 页映射低 16 MiB 恒等窗口，覆盖内核
   镜像、BSS、栈、IDT、页表池和测试页；
3. 用 `km_pgtable_map_page()` 把 0x40000000 映射到低地址测试页；
4. 调用 `km_mmu_activate()` 写 CR3，并验证 CR3 指向新根；
5. 在新根下继续执行代码、使用栈/串口，读写 0x40000000 并通过恒等地址
   验证同一物理页；
6. 调用 `flush_range`/`barrier`/`flush_all` 后再验证映射；
7. 测试结束后保留新根为当前页表，让 test runner 总结和 QEMU 退出也运行在
   新根下。

`activation.mmu-api` 验证 API 参数检查，以及 x86 原生激活拒绝 EPT 且不会
修改 CR3。

## 4. 当前限制与后续

- **尚未做真正的 TLB 负向测试**：当前只验证 flush 原语不破坏映射；还没有
  “旧翻译必须消失/必须触发 #PF”的测试；
- **尚未实现 break-before-make 更新路径**：需要一个可替换有效 PTE 的更新
  API（保护属性/重映射）以及屏障/flush 顺序测试；不能只依靠
  `unmap_page` + `map_page` 的调用者顺序；
- **尚未做跨 CPU shootdown**：当前 `flush_*` 只作用于本地；后续在 kt-demo
  中用 IPI/等待确认跟踪所有使用该根的 CPU；
- 根表当前仍由调用者保证“销毁时未激活”；本阶段还没有激活引用计数/
  每 CPU 激活状态记录；
- 仅 x86_64 4-level 已实现；SAT P/VTTBR/hgatp 等后端后续按同一
  `km_mmu_ops` 边界接入；
- PCID/ASID/VMID 尚未纳入接口；
- 当前未发布新 tag；`km` 源码版本暂为 0.3.0，待阶段 6d 完成后再发版。

## 5. 验证入口

```sh
make test-activation     # x86_64 单核真实激活（2 项）
make check-single-header # 当前 18 public headers / 12 sources
make test-all            # 全部测试
```
