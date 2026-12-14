.syntax unified
.arch armv7-a
.thumb
.section .gates,"ax"
.macro gate name,target,stock
.global \name
.thumb_func
\name:
 push {r0,lr}
 ldr r0,=0x1565f08
 ldr r0,[r0]
 cmp r0,#1
 pop {r0,lr}
 bne 1f
 b.w \target
1:b.w \stock
.endm
gate admission_gate,admission_hook,admission_original
gate begin_gate,begin_hook,begin_original
gate app_admission_gate,app_admission_hook,app_admission_original
.global admission_original,begin_original,app_admission_original
.thumb_func
admission_original:
 push {r4,r5,r6,r7,lr}
 add r7,sp,#12
 b.w stock_admission_cont
.thumb_func
begin_original:
 push {r4,r5,r6,r7,lr}
 add r7,sp,#12
 b.w stock_begin_cont
.thumb_func
app_admission_original:
 push {r4,r5,r6,r7,lr}
 add r7,sp,#12
 b.w stock_app_admission_cont
.ltorg

.section .hooks,"ax"
.macro hook name,begin,stock
.global \name
.thumb_func
\name:
 push {r0-r3,ip,lr}
 movs r3,#\begin
 bl sound_handoff_admit
 cmp r0,#0
 pop {r0-r3,ip,lr}
 bne 1f
 movs r3,#\begin
 b.w sound_admission_guard
1:movs r0,#0
 bx lr
.endm
hook admission_hook,0,admission_original
hook begin_hook,1,begin_original
hook app_admission_hook,2,app_admission_original

.section .resgate,"ax"
gate reserve_gate,reserve_guard,reserve_original
.global reserve_original
.thumb_func
reserve_original:
 push {r4,r5,r6,r7,lr}
 add r7,sp,#12
 b.w stock_reserve_cont
.ltorg

/* 24-byte resident gate at 0xba52e8..0xba5300 for 0xa55a48 -> sound_audio_poll_hook.
 * Preserves bad_sound fallback: when 0x1565f08 != 1, branches straight to stock 0xa55a4c.
 * Note: push {r0}/pop {r0} are 16-bit Thumb instructions and pop does not alter APSR flags.
 * Local label 2f ensures 16-bit bne.n; stock_audio_poll_cont is a linker symbol for exact VA. */
.section .pollgate,"ax"
.global audio_poll_gate,audio_poll_original
.thumb_func
audio_poll_gate:
 push {r0}
 ldr.n r0,1f
 ldr r0,[r0]
 cmp r0,#1
 pop {r0}
 bne.n 2f
 b.w sound_audio_poll_hook
.thumb_func
audio_poll_original:
2:
 b.w stock_audio_poll_cont
.balign 4
1: .word 0x01565f08
