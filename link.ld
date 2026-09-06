/* NovaOS -- kernel link script: flat binary loaded at 1 MiB */
ENTRY(_start)

SECTIONS
{
    . = 0x00100000;

    /* .text.entry must come first: stage2 jumps straight to 0x100000 */
    .text   : ALIGN(16) { *(.text.entry) *(.text .text.*) }
    .rodata : ALIGN(16) { *(.rodata .rodata.*) }
    .data   : ALIGN(16) { *(.data .data.*) }

    .bss    : ALIGN(16)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        __bss_end = .;
    }

    /* Kernel stack.
     *
     * The entry code used to hardcode esp to 0x190000, which sits INSIDE
     * .bss: with the BSS growing past 0x170580 and running to 0x1c04e0,
     * the stack was landing in the middle of the kernel's own globals and
     * then growing down over them.  Adding a few KB to the icon code was
     * enough for a 51 KB stack to corrupt a neighbouring object and send
     * the return address to 0x00000001.
     *
     * Reserving the stack here, above everything the kernel uses, makes
     * the two unable to overlap however large the BSS grows. */
    . = ALIGN(16);
    __stack_bottom = .;
    . = . + 0x40000;                 /* 256 KiB */
    . = ALIGN(16);
    __stack_top = .;

    /DISCARD/ : { *(.note*) *(.eh_frame*) *(.comment*) }
}
