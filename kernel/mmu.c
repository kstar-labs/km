/* SPDX-License-Identifier: MIT */

#include "km/mmu.h"

km_status_t km_mmu_activate(const struct km_pgtable *table,
                            const struct km_mmu_ops *mmu)
{
    if (table == NULL || mmu == NULL || mmu->activate == NULL)
        return KM_ERR_INVALID;
    return mmu->activate(mmu->ctx, table->format, table->root_pa);
}

void km_mmu_flush_range(const struct km_mmu_ops *mmu, uint64_t va, uint64_t size)
{
    if (mmu == NULL || mmu->flush_range == NULL || size == 0U)
        return;
    mmu->flush_range(mmu->ctx, va, size);
}

void km_mmu_flush_all(const struct km_mmu_ops *mmu)
{
    if (mmu == NULL || mmu->flush_all == NULL)
        return;
    mmu->flush_all(mmu->ctx);
}

void km_mmu_barrier(const struct km_mmu_ops *mmu)
{
    if (mmu == NULL || mmu->barrier == NULL)
        return;
    mmu->barrier(mmu->ctx);
}
