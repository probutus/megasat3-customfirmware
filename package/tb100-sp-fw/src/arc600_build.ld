OUTPUT_FORMAT("elf32-littlearc")
OUTPUT_ARCH(arc600)
ENTRY(_start)

MEMORY
{
    ROM  (rx)  : ORIGIN = 0x00000000, LENGTH = 0x000089C4
    SRAM (rwx) : ORIGIN = 0xFFF00000, LENGTH = 0x00005760
}

SECTIONS
{
    .ivt 0x00000000 : {
        KEEP(*(.ivt))
    } > ROM

    .text 0x00000100 : {
        KEEP(*(.text.startup))
        *(.text*)
        . = ALIGN(4);
    } > ROM

    .rodata : {
        *(.rodata*)
        . = ALIGN(4);
    } > ROM

    /* Load address for .data (used by crt0.S) */
    __data_load = LOADADDR(.data);

    .data 0xFFF00304 : AT(ALIGN(ADDR(.rodata) + SIZEOF(.rodata), 4)) {
        __data_start = .;
        *(.data)
        *(.data*)
        . = ALIGN(4);
        __data_end = .;
    } > SRAM

    /* Command Table fixed at 0xFFF003C4 */
    .cmd_table 0xFFF003C4 : AT(ALIGN(LOADADDR(.data) + SIZEOF(.data), 4)) {
        *(.cmd_table)
    } > SRAM

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss)
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > SRAM

    __stack_top = 0xFFF04760;
}

