original = 0x8fb5d7c;
SECTIONS {
    . = 0x9048e00;
    pad_anchor = .;
    .text : { *(.text.pad_shutter) *(.text*) *(.rodata*) }
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
