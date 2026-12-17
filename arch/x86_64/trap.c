/* SPDX-License-Identifier: MIT */

#include "trap.h"

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/io.h"
#include "console.h"
#include "panic.h"

#define KERNEL_CODE_SELECTOR 0x10U
#define IDT_INTERRUPT_GATE   0x8EU

struct idt_gate {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} KM_PACKED;

struct idtr {
    uint16_t limit;
    uint64_t base;
} KM_PACKED;

KM_STATIC_ASSERT(sizeof(struct idt_gate) == 16, "IDT gate must be 16 bytes");
KM_STATIC_ASSERT(sizeof(struct idtr) == 10, "IDTR descriptor must be 10 bytes");
KM_STATIC_ASSERT(KM_OFFSETOF(struct trap_frame, vector) == 120,
                 "trap_frame layout must match exception.S");
KM_STATIC_ASSERT(KM_OFFSETOF(struct trap_frame, error_code) == 128,
                 "trap_frame layout must match exception.S");
KM_STATIC_ASSERT(KM_OFFSETOF(struct trap_frame, rip) == 136,
                 "trap_frame layout must match exception.S");
KM_STATIC_ASSERT(sizeof(struct trap_frame) == 176,
                 "trap_frame layout must match exception.S");

static struct idt_gate idt[256] KM_ALIGNED(16);
static struct idtr idtr;
static volatile uint64_t g_breakpoint_hits;
static volatile bool g_page_fault_armed;
static volatile bool g_page_fault_hit;
static volatile uint64_t g_page_fault_resume;

extern const uintptr_t isr_stub_table[256];

static const char *const exception_names[32] = {
    "#DE divide error",
    "#DB debug",
    "NMI",
    "#BP breakpoint",
    "#OF overflow",
    "#BR bound range",
    "#UD invalid opcode",
    "#NM device not available",
    "#DF double fault",
    "coprocessor segment overrun",
    "#TS invalid TSS",
    "#NP segment not present",
    "#SS stack-segment fault",
    "#GP general protection",
    "#PF page fault",
    "reserved",
    "#MF x87 FPU error",
    "#AC alignment check",
    "#MC machine check",
    "#XM SIMD FP exception",
    "#VE virtualization exception",
    "#CP control protection",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "reserved",
    "#VC VMM communication",
    "#SX security exception",
    "reserved",
};

static void idt_set_gate(uint32_t vector, uintptr_t handler)
{
    struct idt_gate *gate = &idt[vector];

    gate->offset_low = (uint16_t)(handler & 0xFFFFU);
    gate->selector = KERNEL_CODE_SELECTOR;
    gate->ist = 0;
    gate->type_attr = IDT_INTERRUPT_GATE;
    gate->offset_mid = (uint16_t)((handler >> 16) & 0xFFFFU);
    gate->offset_high = (uint32_t)(handler >> 32);
    gate->zero = 0;
}

void idt_init(void)
{
    for (uint32_t vector = 0; vector < 256U; vector++)
        idt_set_gate(vector, isr_stub_table[vector]);

    idtr.limit = (uint16_t)(sizeof(idt) - 1U);
    idtr.base = (uint64_t)(uintptr_t)&idt[0];
    __asm__ volatile("lidt %0" ::"m"(idtr) : "memory");

    arch_irq_disable();

    /* 不使用传统 8259 PIC 的 IRQ。 */
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
}

static KM_NORETURN void exception_fatal(struct trap_frame *frame)
{
    uint32_t vector = (uint32_t)frame->vector;
    const char *name = vector < 32U ? exception_names[vector] : "unknown";

    console_printf("\nEXCEPTION: %s (vector %lu, error=0x%lx)\n", name, frame->vector, frame->error_code);
    console_printf("  rip=0x%lx cs=0x%lx rflags=0x%lx\n", frame->rip, frame->cs, frame->rflags);
    console_printf("  rsp=0x%lx ss=0x%lx\n", frame->rsp, frame->ss);
    if (vector == 14U)
        console_printf("  cr2=0x%lx\n", arch_read_cr2());
    panic("fatal CPU exception");
}

void trap_dispatch(struct trap_frame *frame)
{
    uint32_t vector = (uint32_t)frame->vector;

    if (vector == TRAP_VECTOR_BREAKPOINT) {
        g_breakpoint_hits++;
        return;
    }

    if (vector == 14U && g_page_fault_armed) {
        g_page_fault_armed = false;
        g_page_fault_hit = true;
        frame->rip = g_page_fault_resume;
        return;
    }

    if (vector < 32U)
        exception_fatal(frame);

    panic("unexpected interrupt vector=0x%x", vector);
}

uint64_t trap_breakpoint_hits(void)
{
    return g_breakpoint_hits;
}

void trap_arm_page_fault(uint64_t resume_rip)
{
    g_page_fault_hit = false;
    g_page_fault_resume = resume_rip;
    g_page_fault_armed = true;
}

void trap_disarm_page_fault(void)
{
    g_page_fault_armed = false;
}

bool trap_page_fault_hit(void)
{
    return g_page_fault_hit;
}
