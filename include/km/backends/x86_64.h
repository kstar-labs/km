/* SPDX-License-Identifier: MIT */

#ifndef KM_BACKENDS_X86_64_H
#define KM_BACKENDS_X86_64_H

#include "km/pgtable.h"

/* avatar-next x86_64 4 级页表（PML4/PDPT/PD/PT，4 KiB 叶页）。 */
extern const struct km_page_format km_page_format_x86_64_4level;
extern const struct km_page_format km_page_format_x86_64_ept;

#endif /* KM_BACKENDS_X86_64_H */
