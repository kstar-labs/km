/* SPDX-License-Identifier: MIT */

#include "arch/x86_64/mmu.h"

#include "km/backends/x86_64.h"
#include "km/page.h"

#define X86_CR4_PGE (1ULL << 7)

static km_status_t x86_native_activate(void *ctx, const struct km_page_format *format,
                                        uint64_t root_pa)
{
    (void)ctx;

    /*
     * 当前底座只激活普通 4-level 内核页表。EPT 的 EPTP、AArch64 的
     * VTTBR_EL2、RISC-V 的 hgatp 都有不同的宿主上下文，不能在这里假装
     * 用 CR3 就能激活。
     */
    if (format == NULL || format->ops != km_page_format_x86_64_4level.ops ||
        format->geometry != km_page_format_x86_64_4level.geometry)
        return KM_ERR_UNIMPLEMENTED;
    if (root_pa == 0U)
        return KM_ERR_INVALID;
    if ((root_pa & (format->geometry->root_align - 1U)) != 0U)
        return KM_ERR_ALIGN;

    /* 先确保页表写入完成，再让硬件看到新的根表。 */
    arch_mmu_barrier();
    arch_write_cr3(root_pa);
    arch_mmu_barrier();
    return KM_OK;
}

static void x86_native_flush_range(void *ctx, uint64_t va, uint64_t size)
{
    uint64_t page = va & ~((uint64_t)KM_PAGE_SIZE - 1U);
    uint64_t end;

    (void)ctx;
    if (size == 0U)
        return;
    if (size > ~(uint64_t)0 - va) {
        /* 范围溢出：退化为整 TLB 刷新，保证不漏掉任何项。 */
        km_mmu_flush_all(&arch_x86_64_native_mmu);
        return;
    }

    end = va + size;
    arch_mmu_barrier();
    while (page < end) {
        arch_invlpg(page);
        /*
         * 先判断是否已经到最后一页，再做加法，避免 last page + 4K 回绕。
         */
        if (end - page <= KM_PAGE_SIZE)
            break;
        page += KM_PAGE_SIZE;
    }
    arch_mmu_barrier();
}

static void x86_native_flush_all(void *ctx)
{
    uint64_t cr4;

    (void)ctx;
    cr4 = arch_read_cr4();
    if ((cr4 & X86_CR4_PGE) != 0U) {
        /*
         * 改 CR3 不会失效 global TLB 项；临时关闭 PGE 再恢复可以刷掉包括
         * global 在内的全部本地 TLB 项。
         */
        arch_write_cr4(cr4 & ~X86_CR4_PGE);
        arch_write_cr4(cr4);
    } else {
        arch_write_cr3(arch_read_cr3());
    }
    arch_mmu_barrier();
}

static void x86_native_barrier(void *ctx)
{
    (void)ctx;
    arch_mmu_barrier();
}

const struct km_mmu_ops arch_x86_64_native_mmu = {
    .ctx = NULL,
    .activate = x86_native_activate,
    .flush_range = x86_native_flush_range,
    .flush_all = x86_native_flush_all,
    .barrier = x86_native_barrier,
};
