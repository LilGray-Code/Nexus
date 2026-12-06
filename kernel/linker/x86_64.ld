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
    __nexus_kernel_requests_start = .;
    .limine_requests : {
        KEEP(*(.limine_requests_start))
        KEEP(*(.limine_requests))
        KEEP(*(.limine_requests_end))
    } :limine_requests
    __nexus_kernel_requests_end = .;
    . = ALIGN(0x1000);
    __nexus_kernel_text_start = .;
    .text : { *(.text .text.*) } :text
    __nexus_kernel_text_end = .;
    . = ALIGN(0x1000);
    __nexus_kernel_rodata_start = .;
    .rodata : { *(.rodata .rodata.*) } :rodata
    .note.gnu.build-id : { *(.note.gnu.build-id) } :rodata
    __nexus_kernel_rodata_end = .;
    . = ALIGN(0x1000);
    __nexus_kernel_data_start = .;
    .data : { *(.data .data.*) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data
    __nexus_kernel_data_end = .;
    __nexus_kernel_virtual_end = .;
    /DISCARD/ : { *(.eh_frame*) *(.note .note.*) *(.comment) *(.got .got.*) }
}
