/* SPDX-License-Identifier: MIT */

#ifndef KM_BACKENDS_AARCH64_H
#define KM_BACKENDS_AARCH64_H

#include "km/pgtable.h"

/* avatar-next AArch64 4 KiB granule、4 级页表。 */
extern const struct km_page_format km_page_format_aarch64_4k;
extern const struct km_page_format km_page_format_aarch64_stage2;

#endif /* KM_BACKENDS_AARCH64_H */
