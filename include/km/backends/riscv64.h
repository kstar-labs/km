/* SPDX-License-Identifier: MIT */

#ifndef KM_BACKENDS_RISCV64_H
#define KM_BACKENDS_RISCV64_H

#include "km/pgtable.h"

/* Avatar 的 Sv39 stage-1 与 Sv39x4 G-stage（根表 16 KiB / 2048 项）。 */
extern const struct km_page_format km_page_format_riscv64_sv39;
extern const struct km_page_format km_page_format_riscv64_sv39x4;

#endif /* KM_BACKENDS_RISCV64_H */
