/* linker script for test/asm/overlap.S
   lays out three 4096-byte aligned PT_LOAD segments (RX, R, RW) so
   that they all share a single host page when blink runs on a system
   with a larger page size (e.g. 16kb on apple m1, 64kb on some arm64) */

ENTRY(_start)

PHDRS {
  text PT_LOAD FILEHDR PHDRS FLAGS(5);
  rodata PT_LOAD FLAGS(4);
  data PT_LOAD FLAGS(6);
}

SECTIONS {
  . = 0x400000 + SIZEOF_HEADERS;
  .text : { *(.text) } :text
  . = ALIGN(0x1000);
  .rodata : { *(.rodata) } :rodata
  . = ALIGN(0x1000);
  .data : { *(.data) } :data
  .bss : { *(.bss) } :data
  /DISCARD/ : { *(.note*) *(.comment) }
}
