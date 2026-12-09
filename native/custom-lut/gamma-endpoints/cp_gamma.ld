cp_rd32 = 0x126001;
cp_widths = 0x12624c;
cp_live_metadata = 0x126264;
cp_hi = 0x126504;
cp_low = 0x12650c;
pc_coeff_decode = 0x126819;
pc_matrix_domain = 0x1268af;
cp_pc_profiles = 0x126a6c;

SECTIONS {
  .cp_gamma_live 0x00126070 : {
    KEEP(*(.cp_gamma_live_entry))
    *(.cp_gamma_live_helpers)
  }
  ASSERT(. <= 0x0012610c, "cp_live_valid_part0 slot overflow")

  .cp_gamma_p6 0x001262a8 : {
    KEEP(*(.cp_gamma_p6_entry))
    *(.text*)
    *(.rodata*)
  }
  ASSERT(. <= 0x001264ec, "cp_p6n_validate_pair slot overflow")

  .cp_gamma_photo 0x00126710 : {
    KEEP(*(.cp_gamma_photo_entry))
    *(.cp_gamma_photo_helpers)
  }
  ASSERT(. <= 0x00126818, "cp_gamma_valid slot overflow")

  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.note*) *(.comment*) }
}
