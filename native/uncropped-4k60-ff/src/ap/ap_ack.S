.text
.p2align 2
.global r331_record_api
.hidden r331_record_api
.type r331_record_api, %function
r331_record_api:
    adrp x8, rp_record_api_slot
    ldr x0, [x8, :lo12:rp_record_api_slot]
    ret
.size r331_record_api, .-r331_record_api

.global r334_restore_state
.hidden r334_restore_state
.type r334_restore_state, %function
r334_restore_state:
    adrp x0, r312_restore_sym
    add x0, x0, :lo12:r312_restore_sym
    ret
.size r334_restore_state, .-r334_restore_state

.global r350_frontend_state
.hidden r350_frontend_state
.type r350_frontend_state, %function
r350_frontend_state:
    adrp x0, frontend_state_sym
    add x0, x0, :lo12:frontend_state_sym
    ret
.size r350_frontend_state, .-r350_frontend_state

.global r350_rec_dirty
.hidden r350_rec_dirty
.type r350_rec_dirty, %function
r350_rec_dirty:
    adrp x0, recovery_dirty_sym
    add x0, x0, :lo12:recovery_dirty_sym
    ret
.size r350_rec_dirty, .-r350_rec_dirty

.global r350_operation
.hidden r350_operation
.type r350_operation, %function
r350_operation:
    adrp x0, operation_sym
    add x0, x0, :lo12:operation_sym
    ret
.size r350_operation, .-r350_operation

.global r350_movie_state
.hidden r350_movie_state
.type r350_movie_state, %function
r350_movie_state:
    adrp x0, movie_state_sym
    add x0, x0, :lo12:movie_state_sym
    ret
.size r350_movie_state, .-r350_movie_state

.global r354_crop_owner_ptr
.hidden r354_crop_owner_ptr
.type r354_crop_owner_ptr, %function
r354_crop_owner_ptr:
    adrp x0, crop_state_sym
    add x0, x0, :lo12:crop_state_sym
    ret
.size r354_crop_owner_ptr, .-r354_crop_owner_ptr

.global r354_model_frame_size_ptr
.hidden r354_model_frame_size_ptr
.type r354_model_frame_size_ptr, %function
r354_model_frame_size_ptr:
    adrp x0, model_frame_size_sym
    add x0, x0, :lo12:model_frame_size_sym
    ret
.size r354_model_frame_size_ptr, .-r354_model_frame_size_ptr

.global r350_on_play_exit
.hidden r350_on_play_exit
.type r350_on_play_exit, %function
r350_on_play_exit:
    stp x29, x30, [sp, #-0x50]!
    mov x29, sp
    stp x0, x1, [sp, #0x10]
    stp x2, x3, [sp, #0x20]
    stp x4, x5, [sp, #0x30]
    stp x6, x7, [sp, #0x40]
    mov w0, w4
    bl r350_rearm_on_play_exit
    ldp x6, x7, [sp, #0x40]
    ldp x4, x5, [sp, #0x30]
    ldp x2, x3, [sp, #0x20]
    ldp x0, x1, [sp, #0x10]
    ldp x29, x30, [sp], #0x50
    b native_seq_log
.size r350_on_play_exit, .-r350_on_play_exit

/* =========================================================================
 * R357 Dual-Codec FF (XAVC S 4K 0x1606/file=7 + XAVC HS 4K 0x1607/file=6)
 * ========================================================================= */

.global r357_hs_ff_desc_ptr
.hidden r357_hs_ff_desc_ptr
.type r357_hs_ff_desc_ptr, %function
r357_hs_ff_desc_ptr:
    adrp x0, r357_menu34_array
    add  x0, x0, :lo12:r357_menu34_array
    add  x0, x0, #0x80
    ret
.size r357_hs_ff_desc_ptr, .-r357_hs_ff_desc_ptr

/* 1. mf_um_get tail @ 0x93066e4 (w0 = native_get(), stack has [sp]=[x29, x30])
 *    Placed in .text.r359_ext (post-r357_menu34_array) to keep r357_menu34_array pinned at 0x09382de0.
 *    In True S&Q when rs->loaded && rs->wanted==1 (even with fs->applied==0 at 1..30fps),
 *    keep highlighting 0x60003504/0x70003504 for native_get() in {6,7}. */
.section .text.r359_ext,"ax",%progbits
.p2align 2
.global r357_mf_um_get_tail
.hidden r357_mf_um_get_tail
.type r357_mf_um_get_tail, %function
r357_mf_um_get_tail:
    adrp x8, frontend_state_sym
    add  x8, x8, :lo12:frontend_state_sym
    ldp  w9, w8, [x8]           /* w9 = phase, w8 = applied */
    cmp  w9, #3
    b.eq .Lget_ret
    cbnz w8, .Lget_map
    cmp  w0, #7
    b.eq .Lget_chk_sq
    cmp  w0, #6
    b.ne .Lget_ret
.Lget_chk_sq:
    adrp x8, r312_restore_sym
    add  x8, x8, :lo12:r312_restore_sym
    ldp  w9, w8, [x8]           /* w9 = rs->loaded, w8 = rs->wanted */
    cbz  w9, .Lget_ret
    cmp  w8, #1
    b.ne .Lget_ret
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w0, [sp, #0x10]
    bl   r359_is_sq_movie_mode
    mov  w8, w0
    ldr  w0, [sp, #0x10]
    ldp  x29, x30, [sp], #0x20
    cbz  w8, .Lget_ret
.Lget_map:
    cmp  w0, #7
    b.ne .Lget_chk6
    mov  w0, #0x3504
    movk w0, #0x7000, lsl #16
    b    .Lget_ret
.Lget_chk6:
    cmp  w0, #6
    b.ne .Lget_ret
    mov  w0, #0x3504
    movk w0, #0x6000, lsl #16
.Lget_ret:
    b    mf_um_get_epilogue
.size r357_mf_um_get_tail, .-r357_mf_um_get_tail
.text
.p2align 2

/* 2. old_commit @ 0x930d1b0 (w0 = alias): 0x1606 -> (1,7,0,0x89), 0x1607 -> (1,6,0,0x88) */
.global r357_old_commit
.hidden r357_old_commit
.type r357_old_commit, %function
r357_old_commit:
    mov  w8, #0x1606
    cmp  w0, w8
    b.ne .Lcommit_chk_hs
    mov  w0, #1
    mov  w1, #7
    mov  w2, wzr
    mov  w3, #0x89
    b    mf_request_entry
.Lcommit_chk_hs:
    mov  w8, #0x1607
    cmp  w0, w8
    b.ne mf_um_commit_ordinary
    mov  w0, #1
    mov  w1, #6
    mov  w2, wzr
    mov  w3, #0x88
    b    mf_request_entry
.size r357_old_commit, .-r357_old_commit

/* 3. mf_um_set @ 0x9306880 (w0 = val): 0x70003504 -> (1,7,1,7), 0x60003504 -> (1,6,1,6) */
.global r357_mf_um_set
.hidden r357_mf_um_set
.type r357_mf_um_set, %function
r357_mf_um_set:
    mov  w8, #0x3504
    movk w8, #0x7000, lsl #16
    cmp  w0, w8
    b.ne .Lset_chk_hs
    mov  w0, #1
    mov  w1, #7
    mov  w2, #1
    mov  w3, #7
    b    mf_request_entry
.Lset_chk_hs:
    mov  w8, #0x3504
    movk w8, #0x6000, lsl #16
    cmp  w0, w8
    b.ne mf_um_set_ordinary
    mov  w0, #1
    mov  w1, #6
    mov  w2, #1
    mov  w3, #6
    b    mf_request_entry
.size r357_mf_um_set, .-r357_mf_um_set

/* 4. request_valid @ 0x9307544 (x19 = req, w8 = req->source in {0,1}) */
.global r357_request_valid_check
.hidden r357_request_valid_check
.type r357_request_valid_check, %function
r357_request_valid_check:
    ldr  w9,  [x19, #8]         /* native */
    ldr  w10, [x19, #0x10]      /* arg */
    cmp  w9, #7
    b.ne .Lrv_chk6
    cmp  w8, #0
    mov  w8, #7
    mov  w9, #0x89
    csel w8, w9, w8, eq
    cmp  w10, w8
    b.eq request_valid_ok
    b    request_valid_fail
.Lrv_chk6:
    cmp  w9, #6
    b.ne request_valid_fail
    cmp  w8, #0
    mov  w8, #6
    mov  w9, #0x88
    csel w8, w9, w8, eq
    cmp  w10, w8
    b.eq request_valid_ok
    b    request_valid_fail
.size r357_request_valid_check, .-r357_request_valid_check

/* 5. r312_commit hooks:
 *   5a. 0x930cbd4: recognize w20<=0xc OR w19==0x1606 OR w19==0x1607
 *   5b. 0x930cc14: clear explicit_choice (w8=0) if w19==0x1606 OR w19==0x1607
 *   5c. 0x930cc80: already-applied save_intent(1) for (0x1606 & file==7) OR (0x1607 & file==6)
 */
.global r357_r312_commit_gate1
.hidden r357_r312_commit_gate1
.type r357_r312_commit_gate1, %function
r357_r312_commit_gate1:
    cmp  w20, #0xc
    b.ls r312_commit_gate1_pass
    mov  w8, #0x1606
    cmp  w19, w8
    b.eq r312_commit_gate1_pass
    mov  w8, #0x1607
    cmp  w19, w8
    b.eq r312_commit_gate1_pass
    b    r312_commit_gate1_skip
.size r357_r312_commit_gate1, .-r357_r312_commit_gate1

.global r357_r312_commit_clear_explicit
.hidden r357_r312_commit_clear_explicit
.type r357_r312_commit_clear_explicit, %function
r357_r312_commit_clear_explicit:
    mov  w11, #0x1606
    cmp  w19, w11
    b.eq .Lrc_is_priv
    mov  w11, #0x1607
    cmp  w19, w11
    b.ne .Lrc_store
.Lrc_is_priv:
    mov  w8, wzr
.Lrc_store:
    str  wzr, [x10]
    str  w8,  [x10, #0x20]
    b    r312_commit_gate1_skip
.size r357_r312_commit_clear_explicit, .-r357_r312_commit_clear_explicit

.global r357_r312_commit_already
.hidden r357_r312_commit_already
.type r357_r312_commit_already, %function
r357_r312_commit_already:
    cbnz w11, r312_commit_done
    cbz  w8,  r312_commit_done
    cbnz w10, r312_commit_done
    cbz  w9,  r312_commit_done
    mov  w12, #0x1606
    cmp  w19, w12
    b.eq .Lrc_expect7
    mov  w12, #0x1607
    cmp  w19, w12
    b.ne r312_commit_done
    bl   native_get
    cmp  w0, #6
    b.ne r312_commit_done
    b    r312_commit_save1
.Lrc_expect7:
    bl   native_get
    cmp  w0, #7
    b.ne r312_commit_done
    b    r312_commit_save1
.size r357_r312_commit_already, .-r357_r312_commit_already

/* 6. r312_flush @ 0x930d0ec (w0 = native_get(), must set x20 = 0x9314ba0 before jumping to 0x930d114!) */
.global r357_r312_flush_dispatch
.hidden r357_r312_flush_dispatch
.type r357_r312_flush_dispatch, %function
r357_r312_flush_dispatch:
    cmp  w0, #7
    b.eq .Lrf_set7
    cmp  w0, #6
    b.ne r312_flush_skip
    mov  w0, #0x3504
    movk w0, #0x6000, lsl #16
    b    .Lrf_call
.Lrf_set7:
    mov  w0, #0x3504
    movk w0, #0x7000, lsl #16
.Lrf_call:
    adrp x20, r312_restore_sym
    add  x20, x20, :lo12:r312_restore_sym
    add  x20, x20, #0x10        /* 0x9314b90 + 0x10 = 0x9314ba0 (&restore.attempts) */
    ldr  w8, [x20]
    add  w8, w8, #1
    str  w8, [x20]
    bl   mf_um_set_entry
    b    r312_flush_after_set
.size r357_r312_flush_dispatch, .-r357_r312_flush_dispatch

/* 7. actions() hooks:
 *   7a. 0x9301188: bl r357_call_file_tramp (passes w1 = r357_target_file() to np_call_file)
 *   7b. 0x9301198 / 0x93011c8 / 0x9301200: check w8 == r357_target_file()
 *   7c. 0x93011b8 / 0x93011d4 / 0x930120c: R352 frame trampolines (uses updated r352_target_frame())
 */
.global r357_call_file_tramp
.hidden r357_call_file_tramp
.type r357_call_file_tramp, %function
r357_call_file_tramp:
    stp  x29, x30, [sp, #-0x30]!
    mov  x29, sp
    stp  x0, x2, [sp, #0x10]
    bl   r357_target_file
    mov  w1, w0
    ldp  x0, x2, [sp, #0x10]
    ldp  x29, x30, [sp], #0x30
    b    native_np_call_file
.size r357_call_file_tramp, .-r357_call_file_tramp

/* Placed in .text.r359_ext to keep r357_menu34_array pinned at 0x09382de0.
 * In True S&Q, skip np_call_frame (0x52f/0x530) & np_call_record (0x537/0x53a)
 * so activating 4KFF in S&Q never clobbers Normal Movie FPS/bitrate PRMs! */
.section .text.r359_ext,"ax",%progbits
.p2align 2
.global r357_check_file_1
.hidden r357_check_file_1
.type r357_check_file_1, %function
r357_check_file_1:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r357_target_file
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    b.ne .Lcf1_mismatch
    bl   r359_is_sq_movie_mode
    cbnz w0, .Lcf1_sq_done
    ldp  x29, x30, [sp], #0x20
    b    actions_after_file_ok
.Lcf1_sq_done:
    ldp  x29, x30, [sp], #0x20
    b    actions_after_rec60_ok
.Lcf1_mismatch:
    ldp  x29, x30, [sp], #0x20
    b    actions_mismatch
.size r357_check_file_1, .-r357_check_file_1
.text
.p2align 2

.global r357_check_file_2
.hidden r357_check_file_2
.type r357_check_file_2, %function
r357_check_file_2:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r357_target_file
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    ldp  x29, x30, [sp], #0x20
    b.ne actions_mismatch
    b    actions_check2_ok
.size r357_check_file_2, .-r357_check_file_2

.global r357_check_file_3
.hidden r357_check_file_3
.type r357_check_file_3, %function
r357_check_file_3:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r357_target_file
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    ldp  x29, x30, [sp], #0x20
    b.ne actions_mismatch
    b    actions_check3_ok
.size r357_check_file_3, .-r357_check_file_3

.global r352_call_frame_tramp
.hidden r352_call_frame_tramp
.type r352_call_frame_tramp, %function
r352_call_frame_tramp:
    stp  x29, x30, [sp, #-0x30]!
    mov  x29, sp
    stp  x0, x2, [sp, #0x10]
    bl   r352_target_frame
    mov  w1, w0
    ldp  x0, x2, [sp, #0x10]
    ldp  x29, x30, [sp], #0x30
    b    native_np_call_frame
.size r352_call_frame_tramp, .-r352_call_frame_tramp

.global r352_check_after_frame
.hidden r352_check_after_frame
.type r352_check_after_frame, %function
r352_check_after_frame:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r352_target_frame
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    ldp  x29, x30, [sp], #0x20
    b.ne actions_mismatch
    b    actions_after_frame_ok
.size r352_check_after_frame, .-r352_check_after_frame

.global r352_check_after_record
.hidden r352_check_after_record
.type r352_check_after_record, %function
r352_check_after_record:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r352_target_frame
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    ldp  x29, x30, [sp], #0x20
    b.ne actions_mismatch
    b    actions_after_record_ok
.size r352_check_after_record, .-r352_check_after_record

/* Main 6.03: Preserve user-chosen 4K 60/50p bitrate (0x53a / 0x537) in np_apply_actions:
 * - r359_call_record_tramp @ 0x93011f0: sets w1 = r359_target_rec60() and tail-branches to 0x930234c
 *   (preserving the exact frame-pointer chain expected by po_notify_prepare).
 * - r359_check_after_rec60 @ 0x9301214: verifies post-write rec60 matches r359_target_rec60(). */
.global r359_call_record_tramp
.hidden r359_call_record_tramp
.type r359_call_record_tramp, %function
r359_call_record_tramp:
    stp  x29, x30, [sp, #-0x30]!
    mov  x29, sp
    stp  x0, x2, [sp, #0x10]
    bl   r359_target_rec60
    mov  w1, w0
    ldp  x0, x2, [sp, #0x10]
    ldp  x29, x30, [sp], #0x30
    b    native_np_call_record
.size r359_call_record_tramp, .-r359_call_record_tramp

.global r359_check_after_rec60
.hidden r359_check_after_rec60
.type r359_check_after_rec60, %function
r359_check_after_rec60:
    stp  x29, x30, [sp, #-0x20]!
    mov  x29, sp
    str  w8, [sp, #0x10]
    bl   r359_target_rec60
    ldr  w8, [sp, #0x10]
    cmp  w8, w0
    ldp  x29, x30, [sp], #0x20
    b.ne actions_mismatch
    b    actions_after_rec60_ok
.size r359_check_after_rec60, .-r359_check_after_rec60

/* 8. np_call_frame (0x930231c) & np_call_record (0x9302368):
 *    Pure leaf inline check of frontend_state_sym using ONLY x8, x9 (preserves x0, x1, x2, x30!).
 */
.global r357_np_frame_prm
.hidden r357_np_frame_prm
.type r357_np_frame_prm, %function
r357_np_frame_prm:
    adrp x9, frontend_state_sym
    add  x9, x9, :lo12:frontend_state_sym
    ldr  w8, [x9]               /* phase */
    cbz  w8, .Lnpf_s
    ldr  w8, [x9, #0x10]        /* private_mode */
    cmp  w8, #1
    b.ne .Lnpf_s
    ldr  w8, [x9, #0x14]        /* native */
    cmp  w8, #6
    b.ne .Lnpf_s
    mov  w8, #0x52f
    b    np_frame_store
.Lnpf_s:
    mov  w8, #0x530
    b    np_frame_store
.size r357_np_frame_prm, .-r357_np_frame_prm

.global r357_np_record_prm
.hidden r357_np_record_prm
.type r357_np_record_prm, %function
r357_np_record_prm:
    adrp x9, frontend_state_sym
    add  x9, x9, :lo12:frontend_state_sym
    ldr  w8, [x9]
    cbz  w8, .Lnpr_s
    ldr  w8, [x9, #0x10]
    cmp  w8, #1
    b.ne .Lnpr_s
    ldr  w8, [x9, #0x14]
    cmp  w8, #6
    b.ne .Lnpr_s
    mov  w8, #0x537
    b    np_record_store
.Lnpr_s:
    mov  w8, #0x53a
    b    np_record_store
.size r357_np_record_prm, .-r357_np_record_prm

/* 9. po_notify_prepare hooks:
 *   9a. 0x9301d80: handle w9 in {0x52f, 0x530} (frame stack) and {0x537, 0x53a} (record stack),
 *       preserving exact stack-chain checks without clobbering x0, x8, x9, x10.
 *   9b. 0x9301cd0: set w12 (step bit: 1 for 0x52c, 2 for 0x52f/0x530, 4 for 0x537/0x53a) and
 *       validate [x10+0x30] value (6/7 for 0x52c, <=1 for frame, 8 for record) -> 0x9301d04 or reject!
 */
.global r357_po_dispatch_prm
.hidden r357_po_dispatch_prm
.type r357_po_dispatch_prm, %function
r357_po_dispatch_prm:
    cmp  w9, #0x530
    b.eq .Lpo_is_frame
    cmp  w9, #0x52f
    b.eq .Lpo_is_frame
    cmp  w9, #0x53a
    b.eq .Lpo_is_rec
    cmp  w9, #0x537
    b.ne po_notify_reject
.Lpo_is_rec:
    /* Record PRM stack chain: [x0+8]==0x264ade0, [x10+8]==0x264e160, [x13]==x10+0x80, [x13+8]==0x264e1f4, [x11+8]==0x930238c */
    ldr  x15, [x0, #8]
    adrp x16, po_ret_rec0
    add  x16, x16, :lo12:po_ret_rec0
    cmp  x15, x16
    b.ne po_notify_reject
    ldr  x14, [x10, #8]
    adrp x13, po_ret_rec1
    add  x13, x13, :lo12:po_ret_rec1
    cmp  x14, x13
    b.ne po_notify_reject
    ldr  x13, [x10]
    add  x10, x10, #0x80
    cmp  x13, x10
    b.ne po_notify_reject
    ldr  x10, [x13, #8]
    adrp x11, po_ret_rec2
    add  x11, x11, :lo12:po_ret_rec2
    cmp  x10, x11
    b.ne po_notify_reject
    ldr  x11, [x13], #0x20
    cmp  x11, x13
    b.ne po_notify_reject
    ldr  x13, [x11, #8]
    adrp x12, po_ret_rec3
    add  x12, x12, :lo12:po_ret_rec3
    cmp  x13, x12
    b.eq po_notify_chain_ok
    b    po_notify_reject
.Lpo_is_frame:
    /* Frame PRM stack chain: [x0+8]==0x2649f74, [x10+8]==0x264e080, [x13]==x10+0x90, [x13+8]==0x264e114, [x11+8]==0x9302340 */
    ldr  x15, [x0, #8]
    adrp x16, po_ret_frm0
    add  x16, x16, :lo12:po_ret_frm0
    cmp  x15, x16
    b.ne po_notify_reject
    ldr  x14, [x10, #8]
    adrp x13, po_ret_frm1
    add  x13, x13, :lo12:po_ret_frm1
    cmp  x14, x13
    b.ne po_notify_reject
    ldr  x13, [x10]
    add  x10, x10, #0x90
    cmp  x13, x10
    b.ne po_notify_reject
    ldr  x10, [x13, #8]
    adrp x11, po_ret_frm2
    add  x11, x11, :lo12:po_ret_frm2
    cmp  x10, x11
    b.ne po_notify_reject
    ldr  x11, [x13], #0x20
    cmp  x11, x13
    b.ne po_notify_reject
    ldr  x13, [x11, #8]
    adrp x12, po_ret_frm3
    add  x12, x12, :lo12:po_ret_frm3
    cmp  x13, x12
    b.eq po_notify_chain_ok
    b    po_notify_reject
.size r357_po_dispatch_prm, .-r357_po_dispatch_prm

.global r357_po_step_and_value
.hidden r357_po_step_and_value
.type r357_po_step_and_value, %function
r357_po_step_and_value:
    ldr  w15, [x10, #0x30]
    cmp  w9, #0x52c
    b.ne .Lpos_chk_frm
    mov  w12, #1
    cmp  w15, #7
    b.eq po_notify_value_ok
    cmp  w15, #6
    b.eq po_notify_value_ok
    b    po_notify_reject
.Lpos_chk_frm:
    cmp  w9, #0x530
    b.eq .Lpos_frm_ok
    cmp  w9, #0x52f
    b.ne .Lpos_chk_rec
.Lpos_frm_ok:
    mov  w12, #2
    cmp  w15, #1
    b.ls po_notify_value_ok
    b    po_notify_reject
.Lpos_chk_rec:
    cmp  w9, #0x53a
    b.eq .Lpos_rec_s4k
    cmp  w9, #0x537
    b.ne po_notify_reject
.Lpos_rec_hs4k:
    mov  w12, #4
    cmp  w15, #8
    b.eq po_notify_value_ok
    cmp  w15, #12
    b.eq po_notify_value_ok
    cmp  w15, #16
    b.eq po_notify_value_ok
    cmp  w15, #21
    b.eq po_notify_value_ok
    cmp  w15, #26
    b.eq po_notify_value_ok
    b    po_notify_reject
.Lpos_rec_s4k:
    mov  w12, #4
    cmp  w15, #8
    b.eq po_notify_value_ok
    cmp  w15, #13
    b.eq po_notify_value_ok
    cmp  w15, #14
    b.eq po_notify_value_ok
    cmp  w15, #23
    b.eq po_notify_value_ok
    cmp  w15, #25
    b.eq po_notify_value_ok
    b    po_notify_reject
.size r357_po_step_and_value, .-r357_po_step_and_value

/* 10. po_observer_match (0x930131c) & r_po_observer_match (0x930acf4) */
.global r357_po_obs_count
.hidden r357_po_obs_count
.type r357_po_obs_count, %function
r357_po_obs_count:
    cmp  w8, #0x53a
    b.eq .Lobs4
    cmp  w8, #0x537
    b.eq .Lobs4
    mov  w9, #5
    b    po_obs_count_cont
.Lobs4:
    mov  w9, #4
    b    po_obs_count_cont
.size r357_po_obs_count, .-r357_po_obs_count

.global r357_r_po_obs_rec
.hidden r357_r_po_obs_rec
.type r357_r_po_obs_rec, %function
r357_r_po_obs_rec:
    cmp  w8, #0x53a
    b.eq r_po_obs_is_rec
    cmp  w8, #0x537
    b.eq r_po_obs_is_rec
    b    r_po_obs_not_rec
.size r357_r_po_obs_rec, .-r357_r_po_obs_rec

/* 11. movie_after @ 0x930ab08 (w0 = nu_native_file_get()):
 *     Normal Movie: check file == target_file, active frame_rate <= 1, active rec60 == r359_target_rec60().
 *     True S&Q: check file == target_file & r359_is_ff_frame_rate() (PRM 0x055c in {4,5}), never reading Normal PRMs!
 *     Placed in .text.r359_ext to keep r357_menu34_array pinned at 0x09382de0.
 */
.section .text.r359_ext,"ax",%progbits
.p2align 2
.global r357_movie_after_check
.hidden r357_movie_after_check
.type r357_movie_after_check, %function
r357_movie_after_check:
    mov  w20, w0
    bl   r357_target_file
    cmp  w20, w0
    b.ne movie_after_fail
    bl   r359_is_sq_movie_mode
    cbnz w0, .Lma_sq
    bl   r357_snapshot_frame_get
    cmp  w0, #1
    b.hi movie_after_fail
    bl   r357_snapshot_rec60_get
    mov  w20, w0
    bl   r359_target_rec60
    cmp  w20, w0
    b.ne movie_after_fail
    b    movie_after_pass
.Lma_sq:
    bl   r359_is_ff_frame_rate
    cbz  w0, movie_after_fail
    b    movie_after_pass
.size r357_movie_after_check, .-r357_movie_after_check
.text
.p2align 2

/* 12. Rollback file checks (0x9308360, 0x9308424, 0x930860c, 0x9308650): accept file 6 or 7 */
.global r357_rb_check1
.hidden r357_rb_check1
.type r357_rb_check1, %function
r357_rb_check1:
    sub  w9, w8, #6
    cmp  w9, #1
    b.ls rb1_eq
    b    rb1_ne
.size r357_rb_check1, .-r357_rb_check1

.global r357_rb_check2
.hidden r357_rb_check2
.type r357_rb_check2, %function
r357_rb_check2:
    sub  w9, w8, #6
    cmp  w9, #1
    b.ls rb2_eq
    b    rb2_ne
.size r357_rb_check2, .-r357_rb_check2

.global r357_rb_check3
.hidden r357_rb_check3
.type r357_rb_check3, %function
r357_rb_check3:
    sub  w9, w8, #6
    cmp  w9, #1
    b.ls rb3_eq
    b    rb3_ne
.size r357_rb_check3, .-r357_rb_check3

.global r357_rb_check4
.hidden r357_rb_check4
.type r357_rb_check4, %function
r357_rb_check4:
    sub  w9, w8, #6
    cmp  w9, #1
    b.ls rb4_eq
    b    rb4_ne
.size r357_rb_check4, .-r357_rb_check4

/* 13. AP->MPR lineage stamper @ 0x930b6c0 (placed in .text.r359_ext post-menu34_array):
 *     - is_sq [x3+0x3c] == 0 (Normal Movie): unchanged 10 (vpc, vq) profiles x {7=60p, 5=50p}.
 *     - is_sq [x3+0x3c] == 1 (True S&Q): require cap_fps [x3+0x198] in {50, 60},
 *       rec_fps [x3+0x180] in {0, 2, 3, 5, 7}, and verified S&Q 4K (vpc, vq) tuples.
 *     - is_sq >= 2 (Timelapse): strictly reject (ap_lineage_miss).
 *     Uses ONLY w11, w14 (both dead at 0x930b6c0!).
 */
.section .text.r359_ext,"ax",%progbits
.p2align 2
.global r357_ap_lineage_match
.hidden r357_ap_lineage_match
.type r357_ap_lineage_match, %function
r357_ap_lineage_match:
    ldr  w11, [x3, #0x3c]       /* is_sq: 0=Normal, 1=S&Q, 2=Timelapse */
    cbnz w11, .Lapl_sq
    ldr  w11, [x3, #0x180]      /* fps */
    cmp  w11, #7
    b.eq .Lapl_fps_ok
    cmp  w11, #5
    b.ne ap_lineage_miss
.Lapl_fps_ok:
    ldr  w11, [x3, #0x178]      /* vpc */
    ldr  w14, [x3, #0x17c]      /* vq */
    cmp  w11, #2
    b.ne .Lapl_vpc0
    cmp  w14, #0x16             /* 200M 4:2:2 10bit */
    b.eq ap_lineage_hit
    cmp  w14, #0x25             /* 140M 4:2:2 10bit (Main 6.08) */
    b.eq ap_lineage_hit
    cmp  w14, #0x0e             /*  50M 4:2:2 10bit (Main 6.08) */
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.Lapl_vpc0:
    cbnz w11, .Lapl_vpc7
    cmp  w14, #0x0d             /* 150M 4:2:0 8bit */
    b.eq ap_lineage_hit
    cmp  w14, #0x0e             /*  50M 4:2:0 8bit (Main 6.08) */
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.Lapl_vpc7:
    cmp  w11, #7
    b.ne .Lapl_vpc5
    cmp  w14, #0x16
    b.eq ap_lineage_hit
    cmp  w14, #0x0c
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.Lapl_vpc5:
    cmp  w11, #5
    b.ne ap_lineage_miss
    cmp  w14, #0x0d
    b.eq ap_lineage_hit
    cmp  w14, #0x23
    b.eq ap_lineage_hit
    cmp  w14, #0x2c
    b.eq ap_lineage_hit
    b    ap_lineage_miss

.Lapl_sq:
    cmp  w11, #1
    b.ne ap_lineage_miss
    ldr  w11, [x3, #0x198]      /* cap_fps: 50 or 60 ONLY */
    cmp  w11, #60
    b.eq .Lapl_sq_cap_ok
    cmp  w11, #50
    b.ne ap_lineage_miss
.Lapl_sq_cap_ok:
    ldr  w11, [x3, #0x180]      /* rec_fps in {0, 2, 3, 5, 7} */
    cbz  w11, .Lapl_sq_rec_ok
    cmp  w11, #2
    b.eq .Lapl_sq_rec_ok
    cmp  w11, #3
    b.eq .Lapl_sq_rec_ok
    cmp  w11, #5
    b.eq .Lapl_sq_rec_ok
    cmp  w11, #7
    b.ne ap_lineage_miss
.Lapl_sq_rec_ok:
    ldr  w11, [x3, #0x178]      /* vpc */
    ldr  w14, [x3, #0x17c]      /* vq */
    cmp  w11, #2
    b.eq .Lapl_sq_vpc27
    cmp  w11, #7
    b.ne .Lapl_sq_vpc0
.Lapl_sq_vpc27:
    cmp  w14, #0x16             /* 200M */
    b.eq ap_lineage_hit
    cmp  w14, #0x25             /* 140M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0c             /* 100M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0e             /*  50M */
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.Lapl_sq_vpc0:
    cbnz w11, .Lapl_sq_vpc5
    cmp  w14, #0x0d             /* 150M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0c             /* 100M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0a             /*  60M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0e             /*  50M */
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.Lapl_sq_vpc5:
    cmp  w11, #5
    b.ne ap_lineage_miss
    cmp  w14, #0x0d             /* 150M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0c             /* 100M */
    b.eq ap_lineage_hit
    cmp  w14, #0x23             /*  75M */
    b.eq ap_lineage_hit
    cmp  w14, #0x0e             /*  50M */
    b.eq ap_lineage_hit
    cmp  w14, #0x2c             /*  45M */
    b.eq ap_lineage_hit
    cmp  w14, #0x29             /*  30M (PRM 0x0561 raw=27 -> vq=0x29) */
    b.eq ap_lineage_hit
    b    ap_lineage_miss
.size r357_ap_lineage_match, .-r357_ap_lineage_match
.text

.section .note.GNU-stack,"",%progbits
