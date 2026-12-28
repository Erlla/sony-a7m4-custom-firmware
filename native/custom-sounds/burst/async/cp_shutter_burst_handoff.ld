stock_admission_cont     = 0x005ddc28 | 1;
stock_begin_cont         = 0x005ddd0c | 1;
stock_app_admission_cont = 0x005dec78 | 1;
stock_reserve_cont       = 0x005df3d2 | 1;
stock_audio_poll_cont    = 0x00a55a4c | 1;

SECTIONS {
 .text 0x0011ea10 : { *(.text*) *(.rodata*) }
 ASSERT(. <= 0x0011f000, "owner page padding exceeded")
 .hooks 0x0011fb00 : { *(.hooks) }
 ASSERT(. <= 0x0011fb54, "optional hook reservation exceeded")
 .reservation 0x0011fb54 : { *(.reservation) }
 ASSERT(. <= 0x0011fc00, "reservation helper exceeded")
 .pollgate 0x00ba52e8 : { *(.pollgate) }
 ASSERT(. <= 0x00ba5300, "audio poll gate reservation exceeded")
 .gates 0x00ba55e0 : { *(.gates) }
 ASSERT(. <= 0x00ba5640, "resident gate reservation exceeded")
 .resgate 0x00ba58c0 : { *(.resgate) }
 ASSERT(. <= 0x00ba58e4, "resident reservation gate exceeded (must not touch aspect_prereview_resident @ 0xba58e4)")
 .shutter_ext 0x01045b00 : { *(.shutter_ext*) }
 ASSERT(. <= 0x01046000, "shutter_ext reservation exceeded")
 .bss 0x01564a84 (NOLOAD) : { *(.bss*) }
 ASSERT(. <= 0x01564fa0, "sound BSS collided with buffer_audit @ 0x01564fa0")
 /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.ARM.attributes) }
}
