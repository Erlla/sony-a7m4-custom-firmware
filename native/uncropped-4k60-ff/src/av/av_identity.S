#include "av_identity_base.S"
.global r323_confirmed_return
r323_confirmed_return:
    b r329_return

.global r324_joined_gate
r324_joined_gate:
    stp x29,x30,[sp,#-16]!
    mov x0,x20
    mov w1,w19
    bl r324_joined
    ldp x29,x30,[sp],#16
    b joined_continue
.global r325_pool_reset_gate
r325_pool_reset_gate:
    stp x19,x30,[sp,#-16]!
    mov x19,x0
    bl r325_pool_reset
    mov w9,w0
    mov x0,x19
    ldp x19,x30,[sp],#16
    cbz w9,1f
    sub sp,sp,#0x60
    b pool_reset_continue
1:  ret
.global r325_resume_gate
r325_resume_gate:
    stp x29,x30,[sp,#-80]!
    stp x0,x1,[sp,#16]
    stp x2,x3,[sp,#32]
    stp x4,x5,[sp,#48]
    stp x6,x7,[sp,#64]
    bl r325_resume
    ldp x0,x1,[sp,#16]
    ldp x2,x3,[sp,#32]
    ldp x4,x5,[sp,#48]
    ldp x6,x7,[sp,#64]
    ldp x29,x30,[sp],#80
    b original_resume

#include "free23_native.S" /* generated from local av-cam.bin [0x2713cc..0x2714d8, 0x2710ec..0x2711b4, 0x90e38..0x910bc] */
