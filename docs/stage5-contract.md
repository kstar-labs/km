# 阶段 5 契约与拆分：并发与 per-CPU

> 状态：**进行中。5a-1 已完成（2026-12-17）；真实 SMP 尚未实现。**
> 当前代码只有 BSP（CPU 0），锁/IRQ/per-CPU 接口已建立，下面的 5a-2 起才是
> 真正的多 CPU 正确性验证。
> 关联：[学习计划](../MEM_LEARNING_PLAN.md)、
> [5a-1 ADR](adr/0008-spinlock-host-concurrency.md)、
> [5a-1 日志](stage-logs/stage5a1-lock-percpu.md)、
> [阶段 6a](stage6a-contract.md)。

## 1. 拆分

| 子步骤 | 内容 | 状态 |
|---|---|---|
| 5a-1 | host IRQ/CPU port、spinlock、per-CPU 索引约定、BSP 自测 | **完成** |
| 5a-2 | SMP 底座：CPU 发现、LAPIC、AP trampoline、per-CPU 状态、AP online | 待做 |
| 5b-1 | PMM/buddy/slab 的锁与 SMP 压力测试；删除锁时测试应失败 | 待做 |
| 5b-2 | 页表 map/unmap/range 的并发契约与锁；远端释放/销毁 | 待做 |
| 5c | per-CPU 页缓存/slab 缓存、统计和回灌 | 待做 |
| 5d | per-CPU TLB 批次、跨 CPU shootdown 接口；真实 TLB 指令留到激活阶段 | 待做 |

备注：TLB 的真实失效指令和 break-before-make/barrier 仍属于页表激活阶段；
5d 只建立 per-CPU TLB 状态、批次和跨 CPU 通知接口，避免在未激活页表时伪造
“已经清过 TLB”的结论。

## 2. 5a-1 API

### 宿主服务

```c
uint64_t km_host_irq_save(void);
void km_host_irq_restore(uint64_t flags);
void km_host_cpu_relax(void);
uint32_t km_host_cpu_id(void);
uint32_t km_host_cpu_count(void);
```

- `irq_save` 保存调用前标志并关闭本 CPU 中断；返回后中断必须已关；
- `irq_restore` 只能与同一 CPU 的 irq_save 成对；支持嵌套由调用者保存多层
  局部 flags；
- 当前底座的实现：x86_64 `pushfq; cli; popq` / `pushq; popfq`；
- CPU id/count 目前是 BSP-only：0/1；5a-2 由 SMP 底座替换；
- 宿主 port 不提供锁，只提供中断和 CPU 身份/数量。

### Spinlock

```c
typedef struct km_spinlock {
    uint32_t value;
} km_spinlock_t;

#define KM_SPINLOCK_INIT { .value = 0U }

void km_spinlock_init(km_spinlock_t *lock);
void km_spinlock_lock(km_spinlock_t *lock);
void km_spinlock_unlock(km_spinlock_t *lock);
void km_spinlock_lock_irqsave(km_spinlock_t *lock, uint64_t *flags);
void km_spinlock_unlock_irqrestore(km_spinlock_t *lock, uint64_t flags);
```

语义：

- 非递归；锁的字段只表示 0/1；
- `km_spinlock_lock` 使用编译器原子交换（acquire）+ release store；
- 自旋时调用 `km_host_cpu_relax()`，不睡眠、不调用阻塞宿主服务；
- 不关抢占，不关中断；
- `lock_irqsave` 先保存/关闭中断再取锁；如果锁可能在 IRQ 路径里被取得，
  必须使用这一版本，否则同 CPU 的 IRQ 会在持锁时死锁；
- flags 由调用者局部保存，不放进锁对象；
- 不支持 lockdep/优先级继承/调试 owner；
- IRQ 上下文规则：本阶段的锁可在关中断的 IRQ/前半段使用；是否允许在
  真实 ISR 中使用，要等 5a-2 的中断模型和 5b 的契约确定。

### per-CPU 索引约定

```c
#define KM_MAX_CPUS KM_CONFIG_MAX_CPUS
#define KM_DEFINE_PERCPU(type, name) type name[KM_MAX_CPUS]
#define KM_THIS_CPU(name) (name[km_cpu_id()])

uint32_t km_cpu_id(void);
uint32_t km_cpu_count(void);
```

- `KM_MAX_CPUS` 当前默认 16，可由 `KM_CONFIG_MAX_CPUS` 覆盖；
- 核心子系统用固定长度数组保存每 CPU 状态，按 `km_cpu_id()` 取当前槽位；
- `km_cpu_id()` 必须 < `KM_MAX_CPUS`，`km_cpu_count()` 在 1..`KM_MAX_CPUS`；
  宿主违反时核心 panic；
- 本阶段还没有真正的 per-CPU 段/GS 数据区；5a-2 才让 AP 拥有独立状态；
- `KM_THIS_CPU` 只做索引，不负责并发保护/初始化。

## 3. 5a-1 测试与边界

新增 `make test-concurrency`，3 项：

- `lock.spinlock-basic`：初始化、加锁/解锁、重新初始化；
- `lock.irqsave`：检查 lock_irqsave 关闭 IF、unlock_irqrestore 恢复 IF；
  嵌套 host irq_save/restore 的内层恢复不提前开中断；
- `cpu.bsp-identity`：CPU id/count 合法性、per-CPU 数组当前槽位。

测试运行在单 BSP 上，短暂打开外部中断时 PIC 已屏蔽、APIC 未启用，因此只能
验证接口语义，不能验证互斥、shootdown 或多 CPU 竞态；真正的竞争验证要等
5a-2/5b。

## 4. 明确不在 5a-1 内

- 真正启动 AP、LAPIC/APIC ID、AP trampoline、CPU 发现；
- per-CPU GS/段、每 CPU 栈；
- PMM/buddy/slab 或页表的锁；
- 多 CPU/irqsave 压力、删除锁后失败的验证；
- per-CPU 缓存、统计和回灌；
- TLB 失效批次/跨 CPU shootdown。

## 5. 后续验收目标

- 多 CPU 并行 alloc/free 后不变量检查通过，无重复页/丢页；
- 远端 CPU 可以释放本地分配的页，路径和锁契约明确；
- per-CPU 缓存中的页/对象计入统计，缓存耗尽/回灌可验证；
- IRQ/任务上下文使用同一分配器的规则写清楚，irqsave 保护有测试；
- 删除锁或 irqsave 时并发压力测试应失败；
- 不引入调度器依赖；测试若需要 AP 并发，明确它是测试底座。
