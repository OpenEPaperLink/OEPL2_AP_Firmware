/* STAGE2_ADDR and RAM_END come from the build script; the first 256 bytes of RAM are the Gecko bootloader's mailbox */
MEMORY {
    FLASH (rx) : ORIGIN = STAGE2_ADDR, LENGTH = 8K
    RAM (rwx) : ORIGIN = 0x20000100, LENGTH = RAM_END - 0x20000100
}
ENTRY(stage2)
SECTIONS {
    .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) } > FLASH
    .ARM.exidx : { *(.ARM.exidx*) } > FLASH
    .bss (NOLOAD) : { _bss = .; *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
    .data : { *(.data*) } > RAM
    ASSERT(SIZEOF(.data) == 0, "stage2 has no initialised data")
    _stack = ORIGIN(RAM) + LENGTH(RAM);
}
