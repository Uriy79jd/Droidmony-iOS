PHDRS { ro PT_LOAD FILEHDR PHDRS FLAGS(4); rw PT_LOAD FLAGS(6); rx PT_LOAD FLAGS(5); dyn PT_DYNAMIC FLAGS(6); }
SECTIONS {
  . = SIZEOF_HEADERS;
  .dynsym : { *(.dynsym) } :ro
  .gnu.hash : { *(.gnu.hash) } :ro
  .hash : { *(.hash) } :ro
  .dynstr : { *(.dynstr) } :ro
  .rela.dyn : { *(.rela.dyn) } :ro
  .rela.plt : { *(.rela.plt) } :ro
  .relr.dyn : { *(.relr.dyn) } :ro
  .rodata : { *(.rodata .rodata.*) } :ro
  .eh_frame_hdr : { *(.eh_frame_hdr) } :ro
  .eh_frame : { *(.eh_frame) } :ro
  . = ALIGN(4096);
  .data.rel.ro : { *(.data.rel.ro .data.rel.ro.*) } :rw
  .dynamic : { *(.dynamic) } :rw :dyn
  .got : { *(.got) } :rw
  .got.plt : { *(.got.plt) } :rw
  .data : { *(.data .data.*) } :rw
  .bss : { *(.bss .bss.* COMMON) } :rw
  . = ALIGN(4096);
  .plt : { *(.plt) } :rx
  .text : { *(.text .text.*) } :rx
}
