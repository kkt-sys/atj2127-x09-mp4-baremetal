ENTRY(_start)
SECTIONS {
    . = 0xbfc18000;
    __image_start = .;
    .text : {
        *(.text._start)
        *(.text .text.*)
        *(.rodata .rodata.* .rodata.str1.*)
        *(.data .data.*)
    }
    .bss : {
        *(.sbss*)
        *(.bss .bss.*)
    }
    __image_end = .;
    ASSERT(__image_end - 0xbfc18000 <= 0x2000, "adfus image overflow")
    /DISCARD/ : { *(.comment) *(.eh_frame*) *(.MIPS.abiflags) *(.reginfo) *(.pdr) *(.gnu.attributes) }
}
