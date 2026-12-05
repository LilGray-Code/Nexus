OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kmain)
PHDRS {
    limine_requests PT_LOAD FLAGS(0x06);
    text PT_LOAD FLAGS(0x05);
    rodata PT_LOAD FLAGS(0x04);
    data PT_LOAD FLAGS(0x06);
}
SECTIONS {
    . = 0xffffffff80000000;
    __nexus_kernel_virtual_start = .;
    .limine_requests : {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :limine_requests
    . = ALIGN(0x1000);
    .text : { *(.text .text.*) } :text
    . = ALIGN(0x1000);
    .rodata : { *(.rodata .rodata.*) } :rodata
    .note.gnu.build-id : { *(.note.gnu.build-id) } :rodata
    . = ALIGN(0x1000);
    .data : { *(.data .data.*) } :data
    . = ALIGN(0x1000);
    __nexus_kernel_bss_start = .;
    .bss : { *(.bss .bss.*) *(COMMON) } :data
    __nexus_kernel_bss_end = .;
    __nexus_kernel_virtual_end = .;
    /DISCARD/ : { *(.eh_frame*) *(.note .note.*) *(.comment) *(.got .got.*) }
}
