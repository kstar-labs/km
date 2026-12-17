/* SPDX-License-Identifier: MIT */

#include "km/cpu.h"

#include "km/host.h"

uint32_t km_cpu_id(void)
{
    uint32_t id = km_host_cpu_id();

    if (id >= KM_MAX_CPUS)
        km_host_panic("km: host returned invalid CPU id %u (max %u)", id, KM_MAX_CPUS);
    return id;
}

uint32_t km_cpu_count(void)
{
    uint32_t count = km_host_cpu_count();

    if (count == 0U || count > KM_MAX_CPUS)
        km_host_panic("km: host returned invalid CPU count %u", count);
    return count;
}
