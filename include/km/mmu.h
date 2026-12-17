/* SPDX-License-Identifier: MIT */

#ifndef KM_MMU_H
#define KM_MMU_H

#include "km/pgtable.h"
#include "km/status.h"
#include "km/types.h"

/*
 * 可选的翻译激活 / 本地 TLB 接口。
 *
 * km 核心不写 CR3/SAT P/VTTBR/hgatp，也不执行 INVEPT/TLBI/INVLPG 等指令；
 * 这些均属于架构宿主或后续翻译后端。这里只定义宿主必须提供的操作。
 *
 * 作用域约定：
 *   - activate() 只能修改调用 CPU/调用宿主的当前翻译上下文；
 *   - flush_range()/flush_all() 只失效本地 CPU 的 TLB，不负责跨 CPU shootdown；
 *   - 跨 CPU shootdown、IPI、每 CPU 的激活状态由宿主/kernel 负责；
 *   - 这些函数不检查当前 root 是否仍有效。root 只要仍被任何 CPU 使用，宿主
 *     就不能释放/销毁它；
 *   - activate 失败时不得改变当前根/上下文（如果宿主无法做到，必须在自己的
 *     契约中说明）；成功后才视新 root 为激活。
 *
 * 与 km_pgtable 的关系：
 *   - km_pgtable 继续只负责数据结构与 PTE 修改；
 *   - 宿主可以把 flush_range 接到 km_pgtable_page_ops.flush_tlb，用于 map/unmap；
 *   - 后续“更新已有映射”的 break-before-make 路径，用 barrier + flush_range
 *     在旧映射失效、新映射建立之间做正确排序；
 *   - km_mmu 不改变 km_pgtable 的 root 所有权；销毁前仍由宿主保证未激活。
 *
 * 所有回调都由宿主实现。km 不依赖 kt、CPU id、锁实现或 IRQ 模型；锁和
 * IRQ/抢占保护属于宿主。
 */

struct km_mmu_ops {
    void *ctx;

    /*
     * 把 (format, root_pa) 设为当前翻译根。
     *
     * 宿主无法激活该格式（例如普通 x86 宿主收到 EPT 表）时返回
     * KM_ERR_UNIMPLEMENTED。root_pa 非零且按格式 root_align 对齐由调用者/
     * 实现校验；本接口不隐式做页表 walk 或检查所有表项。
     */
    km_status_t (*activate)(void *ctx, const struct km_page_format *format,
                            uint64_t root_pa);

    /*
     * 失效当前上下文中 [va, va + size) 的本地 TLB。
     *
     * size 以字节计，允许非页对齐；实现必须覆盖包含首尾字节的整页（或
     * 架构规定的更大粒度）。实现必须包含该架构要求的排序/barrier，使
     * 调用返回后本 CPU 不会再用旧翻译。size == 0 时是 no-op。
     */
    void (*flush_range)(void *ctx, uint64_t va, uint64_t size);

    /*
     * 失效当前翻译上下文的全部本地 TLB 项。是否包含 global/ASID/VMID 项
     * 由实现和契约声明；x86 的实现会在需要时处理 global 项。
     */
    void (*flush_all)(void *ctx);

    /*
     * 用于 break-before-make 的排序屏障；可选。需要显式屏障的架构应实现，
     * 并在文档中说明其范围（本地 CPU、指令/数据或外部可见性）。
     */
    void (*barrier)(void *ctx);
};

/*
 * 调用 mmu->activate(table->format, table->root_pa)。
 *
 * 这是对宿主回调的薄封装：km 不检查格式是否可激活。table/mmu 或
 * mmu->activate 为 NULL 时返回 KM_ERR_INVALID；否则原样返回回调的状态。
 */
km_status_t km_mmu_activate(const struct km_pgtable *table,
                            const struct km_mmu_ops *mmu);

/* 对 mmu->flush_range 的薄封装；mmu 或回调为 NULL 时 no-op。 */
void km_mmu_flush_range(const struct km_mmu_ops *mmu, uint64_t va, uint64_t size);

/* 对 mmu->flush_all 的薄封装；mmu 或回调为 NULL 时 no-op。 */
void km_mmu_flush_all(const struct km_mmu_ops *mmu);

/* 对 mmu->barrier 的薄封装；回调可为 NULL。 */
void km_mmu_barrier(const struct km_mmu_ops *mmu);

#endif /* KM_MMU_H */
