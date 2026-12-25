/*
 * ConsoleOS relocatable ARM32 .core module linker script.
 * Every libretro core is linked at base 0x0 with --emit-relocs so that
 * static system libraries (libstdc++.a, libc.a, libm.a, libgcc.a) work
 * seamlessly without requiring -fPIC multilibs. CCoreLoader relocates all
 * absolute ARM/Thumb references directly into the allocated RWX RAM arena.
 */
ENTRY(consoleos_core_entry)

PHDRS
{
    load PT_LOAD FLAGS(7); /* RWX */
}

SECTIONS
{
    . = 0;

    .text : ALIGN(16) {
        *(.text.consoleos_core_entry)
        *(.text .text.*)
        *(.stub .gnu.linkonce.t.*)
    } :load

    .rodata : ALIGN(16) {
        *(.rodata .rodata.* .gnu.linkonce.r.*)
    } :load

    .init_array : ALIGN(8) {
        __consoleos_init_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        __consoleos_init_end = .;
    } :load

    .ARM.exidx : ALIGN(4) {
        __exidx_start = .;
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
        __exidx_end = .;
    } :load

    .ARM.extab : ALIGN(4) {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } :load

    .data : ALIGN(16) {
        *(.data .data.* .gnu.linkonce.d.*)
    } :load

    .bss : ALIGN(16) {
        __consoleos_bss_start = .;
        *(.bss .bss.* .gnu.linkonce.b.*)
        *(COMMON)
        __consoleos_bss_end = .;
    } :load

    /DISCARD/ : {
        *(.note*)
        *(.comment)
    }
}
