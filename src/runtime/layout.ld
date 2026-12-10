OUTPUT_ARCH(riscv)
ENTRY(_step_start)

PHDRS {
    code PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
    tls PT_TLS FLAGS(4);
}

SECTIONS {
    .text 0x00000000 : {
        KEEP(*(.text.step_start))
        KEEP(*(.text.step_exit))
        *(.text .text.* .gnu.linkonce.t.*)
        . = ALIGN(4);
    } :code

    .rodata 0x10000000 : {
        *(.rodata .rodata.* .srodata .srodata.* .gnu.linkonce.r.*)
    } :data
    .data : {
        PROVIDE(__global_pointer$ = . + 0x800);
        *(.data .data.* .sdata .sdata.* .gnu.linkonce.d.* .gnu.linkonce.s.*)
    } :data
    .preinit_array : {
        PROVIDE_HIDDEN(__preinit_array_start = .);
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN(__preinit_array_end = .);
    } :data
    .init_array : {
        PROVIDE_HIDDEN(__init_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN(__init_array_end = .);
    } :data
    .fini_array : {
        PROVIDE_HIDDEN(__fini_array_start = .);
        KEEP(*(SORT_BY_INIT_PRIORITY(.fini_array.*)))
        KEEP(*(.fini_array))
        PROVIDE_HIDDEN(__fini_array_end = .);
    } :data
    .tdata : { *(.tdata .tdata.* .gnu.linkonce.td.*) } :data :tls
    .tbss : { *(.tbss .tbss.* .gnu.linkonce.tb.* .tcommon) } :data :tls
    __step_tls_base = SIZEOF(.tdata) ? ADDR(.tdata) : ADDR(.tbss);
    .bss ALIGN(MAX(., ADDR(.tbss) + SIZEOF(.tbss)), 16) (NOLOAD) : {
        *(.sbss .sbss.* .bss .bss.* .gnu.linkonce.b.*)
        *(COMMON)
        . = ALIGN(16);
    } :data
    __heap_start = ALIGN(., 16);
    __heap_end = 0x10100000;

    /DISCARD/ : { *(.note.GNU-stack .eh_frame .eh_frame.*) }
    ASSERT(SIZEOF(.text) <= 0x100000, "STEP: text exceeds 1 MiB")
    ASSERT(__heap_start <= __heap_end, "STEP: data and BSS exceed 1 MiB")
}
