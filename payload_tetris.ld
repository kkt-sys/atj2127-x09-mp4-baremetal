ENTRY(_start)
SECTIONS {
    . = 0xbfc20000;
    __image_start = .;
    .text : {
        *(.text._start)
        *(.text .text.*)
        *(.rodata .rodata.* .rodata.str1.*)
        *(.data .data.*)
    }
    .bss : {
        __bss_start = .;
        *(.sbss*)
        *(.bss .bss.*)
        __bss_end = .;
    }
    __image_end = .;
    ASSERT(__image_end - 0xbfc20000 <= 0x12000, "tetris image overflow")
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.MIPS.abiflags) *(.reginfo) *(.pdr) *(.gnu.attributes) }
}
