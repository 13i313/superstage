ENTRY(_start)
MEMORY { FLASH (rx) : ORIGIN = 0x08008000, LENGTH = 224K
         RAM (xrw)  : ORIGIN = 0x20000000, LENGTH = 32K }
SECTIONS {
  .text : { *(.text*) *(.rodata*) } > FLASH
  .ARM.exidx : { *(.ARM.exidx*) } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss : { *(.bss*) *(COMMON) } > RAM
}
