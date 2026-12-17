/*
 * x86_64 恒等映射内核布局。
 *
 * Multiboot1 头（位于 .text.boot）向 QEMU 提供这些物理地址，
 * 因此 ELF 虚拟地址与物理地址相等。_skernel 必须是裸二进制的
 * 第一个字节。
 */

OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

SECTIONS
{
    . = 0x200000;
    _skernel = .;

    .text : ALIGN(4096)
    {
        KEEP(*(.text.boot))
        *(.text .text.*)
        . = ALIGN(4096);
        _etext = .;
    }

    .rodata : ALIGN(4096)
    {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4096)
    {
        _sdata = .;
        KEEP(*(.data.boot))
        *(.data .data.*)
        . = ALIGN(4096);
        _edata = .;
    }

    .bss : ALIGN(4096)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end = .;
        _ebss = .;
        . = ALIGN(4096);
        _ekernel = .;
    }

    __kernel_image_start = _skernel;
    __kernel_image_end = _ekernel;

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame .eh_frame_hdr)
        *(.note.GNU-stack)
    }
}
