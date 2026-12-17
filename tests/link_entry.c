/* SPDX-License-Identifier: MIT */

/*
 * Link-only entry point for the single-header check. It is never executed;
 * the linker only needs a defined entry to catch unresolved references.
 */
void km_link_entry(void);

void km_link_entry(void)
{
    for (;;) {
    }
}
