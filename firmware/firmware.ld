/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Linker script for the rc_bridge nRF firmware (Cortex-M4, no FPU).
 * Flash runs at 0x1000 (the Nordic MBR occupies 0x0..0x1000); binary[0] == 0x1000.
 * .bss buffers live in RAM (EasyDMA requires RAM addresses) and are NOBITS, so
 * llvm-objcopy -O binary does NOT emit them -> the flashed binary stays tiny.
 */
ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x1000,      LENGTH = 0x22000  /* stop before the settings page at 0x23000 */
    RAM   (rwx) : ORIGIN = 0x20000000,  LENGTH = 0x6000   /* 24K window, N3 SP at the end */
}

SECTIONS
{
    .isr_vector :
    {
        . = ALIGN(4);
        KEEP(*(.isr_vector))
    } > FLASH

    ASSERT(SIZEOF(.isr_vector) == 192, "incomplete exception table")

    .text :
    {
        . = ALIGN(4);
        *(.text)
        *(.text*)
    } > FLASH

    .rodata :
    {
        . = ALIGN(4);
        *(.rodata)
        *(.rodata*)
        . = ALIGN(4);
    } > FLASH

    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        __bss_start__ = .;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    /* Check against the lower of the two board stack pointers. */
    ASSERT(__bss_end__ + 0x400 <= 0x20005678, "insufficient stack headroom")

    /DISCARD/ :
    {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
    }
}
