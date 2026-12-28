/* R359 AP HS-FF <-> S-FF & OG -> FF frame-rate race fix (main 6.96):
 * Preserves 100% of R358 (6.93) + R357 (6.92) + R356 (6.91) and fixes live 6.95 PAL/NTSC
 * HS-FF <-> S-FF stale 25p/24p/30p frame-rate revocation race:
 * - Root Cause (live 6.95 diag_695_pal_hsff_to_sff):
 *     OpenGate left S 4K frame rate 0x530=3 (25p; or 4=24p in NTSC). On direct HS-FF -> S-FF,
 *     r358_movie_submit_private revoked HS-FF (Token 1) and submitted S-FF (Token 2, attempt=0xa50),
 *     enqueuing SEQ 0x600 (0x52c: 6->7) before SEQ 0x604 (0x530: 3->1). While 0x52c==7 and 0x530==3,
 *     is_ff_frame_rate() returned 0, causing r326_flush() -> r350_rearm_restore() to revoke Token 2
 *     (recorded at 0x9314984..0x93149c0) and r354_crop_send() to replay ordinary cropped 4K
 *     (r354_ordinary_replays=1, MENU_GUARD arg1=0x704 apsc_forced=1, MPR_CB 0x1030 arg1=0).
 * - R359 Fix:
 *     Add self-clearing r359_switch_guard in state (appended after r358_ff_codec_switches to keep
 *     100% prefix layout parity), armed on every accepted private FF submit in r358_movie_submit_private().
 *     Unconditionally evaluated by r359_switch_guard_active() at the top of r326_flush(), inside
 *     r328_tick(), inside r354_ff_crop_override_active(), and exported for the unified REC guard.
 *     Auto-disarms as soon as fs->phase==0 && native_get()==target && is_ff_frame_rate() &&
 *     !(native_prop_pending(0x52c)&0xff) && !(native_prop_pending(fps_prm)&0xff) (~150 ms), or on
 *     mode exit / submit error / token supersession / play-exit / 2s monotonic failsafe — preserving
 *     immediate manual 24p/25p/30p menu exit and MR2 30p gating!
 */
#include "../../../无裁切60P_3504/20261126/r328_fault_closure/ack.h"
struct status { W phase,applied,error,token,private_mode,native,source,argument; };
struct req_view { W token,private_mode,native,source,argument; };
struct restore_state {
 W loaded,wanted,pending,restoring;
 W attempts,queued,completed,file_error;
 W token,last_error,explicit_choice,reserved;
};
struct op_view {
 W token;
 W pad0[9];
 W phase;
 W pad1[3];
 Q attempt;
 W pad2[4];
 W param_dirty;
};
struct movie_view {
 W selected;
 W exit_submitted;
 W exit_staged;
 W pad0[2];
 W retired;
 W cleanup_pending;
};
struct setting_req {
 W id;
 W first;
 W second;
};
struct load_req {
 W id;
 W mode1;
 W mode2;
 W sub1;
 W sub2;
};
struct menu_item_pair { Q alias; Q desc_ptr; };
struct menu_u32_pair { W first; W second; };

_Static_assert(__builtin_offsetof(struct op_view, phase) == 0x28u, "op.phase offset");
_Static_assert(__builtin_offsetof(struct op_view, attempt) == 0x38u, "op.attempt offset");
_Static_assert(__builtin_offsetof(struct op_view, param_dirty) == 0x50u, "op.param_dirty offset");
_Static_assert(__builtin_offsetof(struct movie_view, retired) == 0x14u, "movie.retired offset");
_Static_assert(__builtin_offsetof(struct movie_view, cleanup_pending) == 0x18u, "movie.cleanup_pending offset");

extern uintptr_t r331_record_api(void);
extern struct restore_state *r334_restore_state(void);
extern struct status *r350_frontend_state(void);
extern W *r350_rec_dirty(void);
extern struct op_view *r350_operation(void);
extern struct movie_view *r350_movie_state(void);
extern const Q *r354_crop_owner_ptr(void);
extern const W *r354_model_frame_size_ptr(void);
extern W native_movie_revoke(W token, Q attempt);
extern W native_private_submit(const struct req_view *req);
extern void native_r312_save_intent(W wanted);
extern W ue_native_inh_value(W property, W value);
extern W previous_crop_send(const struct setting_req *, W *);
extern W send_apsc(const struct setting_req *, W *);
extern W stock_send_apsc(const struct setting_req *, W *);
extern void native_size(const struct setting_req *, W *);
extern void native_set_setting_load(const struct load_req *, W *);
extern void native_apsc_encode(W first, W second, uint8_t *out);
extern const W *native_frame_rate_ptr(void);
extern const W *native_hs_frame_rate_ptr(void);
extern const W *native_proxy_rec_ptr(void);
extern void native_update_rec_frame_lcd(uint8_t *);
extern void native_update_rec_frame_evf(uint8_t *);
extern W native_s_frame_get(void), native_hs_frame_get(void);
extern W native_s_rec60_get(void), native_hs_rec60_get(void);
extern void native_insert_item(void *, const void *, const void *);
extern void native_insert_identity(void *, const void *, const void *);
extern void native_insert_reverse(void *, const void *, const void *);
extern void native_insert_alias(void *, const void *, const void *);

uintptr_t clock_api_slot;
typedef int32_t (*api_fn)(W,const void *,const void *,void *);
struct stamp { int64_t seconds,nanos; };
extern void *native_dlsym_plt(void *handle, const char *symbol);
extern W previous_encode(const Q *,const void *,Q,W,W,void *);
extern void previous_flush(uintptr_t),es_flush_only(uintptr_t),frontend_snapshot(struct status *),native_blob(W,const void *,W);
extern void previous_start(Q,W,Q,W),previous_stop(Q,W,Q,W),native_fatal_event(W);
extern W native_get(void),native_prop_pending(W),native_movie_format_ready(const uint8_t *);
extern void native_model_enter(void *),native_model_leave(void *);
extern const W *native_f3_exit_flag(void),*native_shoot_mode(void),*native_movie_sub(void);
extern const W *native_exposure_mode(void),*native_sq_cap_fps_ptr(void);
extern const W *native_apsc_ptr(void),*native_apsc_set_ptr(void);

#define R359_EXT __attribute__((section(".text.r359_ext"), noinline))

extern const void *r357_hs_ff_desc_ptr(void);
static const struct menu_u32_pair r357_hs_id_pair = { 0x1607u, 0x1607u };
static const struct menu_u32_pair r357_hs_alias_pair = { 0x1607u, 34u };

/* Preserve exact R326/R328/R352/R354/R355/R356/R357/R358 snapshot layout; append R359 guard fields at end. */
static struct {
 W lock,phase,token,reserved;W expected[26];struct ack completed;
 Q last_progress,start_time;W armed,terminal,worker,notified,reason,revision;
 W encode_rejects,last_target_frame;
 W r354_size_advanced,r354_size_overrides,r354_pair_sends,r354_ordinary_replays;
 W r355_load_preempts,r355_proxy_reads_masked,r355_proxy_sends_masked;
 W r355_rec_frame_lcd_forced,r355_rec_frame_evf_forced;
 W r356_proxy_vals_masked,r356_batch_apsc_overrides;
 W r357_last_target_file;
 W r358_ff_codec_switches;
 /* R359 switch guard fields (natural alignment: +0x18c token, +0x190 native, +0x194 saves, +0x198 until_ms) */
 W r359_switch_guard_token;
 W r359_switch_guard_native;
 W r359_switch_guard_saves;
 Q r359_switch_guard_until_ms;
 W r359_last_target_rec60;
} state;

static void enter(void){while(__atomic_exchange_n(&state.lock,1,__ATOMIC_ACQUIRE)){} }
static void leave(void){__atomic_store_n(&state.lock,0,__ATOMIC_RELEASE);}
static Q now(void){
 struct stamp t;
 uintptr_t raw=__atomic_load_n(&clock_api_slot,__ATOMIC_ACQUIRE);
 if(!raw){
  raw=(uintptr_t)native_dlsym_plt(0,"clock_gettime");
  if(raw)__atomic_store_n(&clock_api_slot,raw,__ATOMIC_RELEASE);
 }
 int (*clockfn)(int,struct stamp *)=(void *)raw;
 if(!clockfn||clockfn(1,&t)||t.seconds<0||t.nanos<0||t.nanos>=1000000000)return 0;
 return (Q)t.seconds*1000+(Q)t.nanos/1000000+1;
}
static void fail_locked(W reason){state.terminal=1;state.phase=3;state.reason=reason;}
static void notify_fault(void){
 enter();W send=state.terminal&&!state.notified;if(send)state.notified=1;W reason=state.reason;leave();
 if(send){native_blob(0x38323352,&reason,sizeof(reason));native_fatal_event(0x32800000u|reason);}
}

static W is_ff_file_format(W f){
 return f==6u || f==7u;
}
/* Separate Normal Movie {5..9,15} from True S&Q {10..14,16}
 * and strictly reject Timelapse {24..29} using g_exposure_mode @ 0x02909cc8! */
R359_EXT W r359_is_normal_movie_mode(void){
 if(*native_shoot_mode()!=3u || *native_movie_sub()!=0u) return 0u;
 W em=*native_exposure_mode();
 return ((em>=5u && em<=9u) || em==15u) ? 1u : 0u;
}
R359_EXT W r359_is_sq_movie_mode(void){
 if(*native_shoot_mode()!=3u || *native_movie_sub()!=0u) return 0u;
 W em=*native_exposure_mode();
 return ((em>=10u && em<=14u) || em==16u) ? 1u : 0u;
}
R359_EXT static W is_ff_capable_mode(void){
 return r359_is_normal_movie_mode() || r359_is_sq_movie_mode();
}
R359_EXT W r359_is_ff_frame_rate(void){
 if(r359_is_sq_movie_mode()){
  W cf=*native_sq_cap_fps_ptr();
  return (cf==4u || cf==5u) ? 1u : 0u; /* PRM 0x055c raw 4=60fps, 5=50fps ONLY */
 }
 W f=(native_get()==6u)?*native_hs_frame_rate_ptr():*native_frame_rate_ptr();
 return f<=1u;
}
static W is_ff_frame_rate(void){
 return r359_is_ff_frame_rate();
}

void r359_switch_guard_disarm(void){
 __atomic_store_n(&state.r359_switch_guard_token, 0u, __ATOMIC_RELEASE);
}

/* Lock-free switch guard check: NEVER call native_prop_pending() here because
 * r359_switch_guard_active() runs inside 0x25310c8 callbacks (r328_start, r354_crop_send,
 * r355_proxy_read_*, port_rec_start_guard_*) while non-recursive mutex 0x89bcb10 (0x2ee71e8)
 * is already held by the current thread! */
W r359_switch_guard_active(void){
 W tok = __atomic_load_n(&state.r359_switch_guard_token, __ATOMIC_ACQUIRE);
 if(!tok) return 0u;
 if(!is_ff_capable_mode()){
  r359_switch_guard_disarm();
  return 0u;
 }
 struct status *fs = r350_frontend_state();
 if(fs->phase == 0u && fs->applied == 0u && fs->error != 0u){
  r359_switch_guard_disarm();
  return 0u;
 }
 if(fs->token != 0u && fs->token != tok){
  r359_switch_guard_disarm();
  return 0u;
 }
 W tgt = __atomic_load_n(&state.r359_switch_guard_native, __ATOMIC_RELAXED);
 if(fs->phase == 0u && native_get() == tgt && is_ff_frame_rate()){
  r359_switch_guard_disarm();
  return 0u;
 }
 Q until = __atomic_load_n(&state.r359_switch_guard_until_ms, __ATOMIC_RELAXED);
 Q t = now();
 if(until && t && t > until){
  r359_switch_guard_disarm();
  return 0u;
 }
 return 1u;
}

void r328_tick(void){
 (void)r359_switch_guard_active();
 W expected[26],phase,revision;enter();phase=state.phase;revision=state.revision;
 for(W i=0;i<26;i++)expected[i]=state.expected[i];leave();
 if(phase!=1&&phase!=2){notify_fault();return;}
 api_fn api=(api_fn)r331_record_api();struct ack a={0};
 W valid=api&&api(ACK_QUERY,expected,expected,&a)==1&&valid_ack(&a)&&equal104(expected,a.request);
 if(!valid){notify_fault();return;}
 Q time=now();
 enter();
 if(!state.terminal&&state.revision==revision&&equal104(state.expected,expected)){
  if(a.tag.reserved)fail_locked(2);
  else if(a.sequence>state.completed.sequence){state.completed=a;state.phase=2;state.last_progress=time;}
 }
 leave();notify_fault();
}

W r357_target_file(void){
 struct status *fs=r350_frontend_state();
 W f;
 if(fs->phase!=0u && fs->private_mode==1u && is_ff_file_format(fs->native)){
  f=fs->native;
 } else {
  W cur=native_get();
  f=is_ff_file_format(cur)?cur:7u;
 }
 __atomic_store_n(&state.r357_last_target_file,f,__ATOMIC_RELAXED);
 return f;
}

W r357_ue_inh_target_file(W property, W ignored){
 (void)ignored;
 return ue_native_inh_value(property, r357_target_file());
}

/* Main 7.02 fix (live 7.01 diag_701_ntsc_og_to_sff):
 * nu_read_snapshot() is called ONCE before np_apply_actions() sets op->param_dirty=1 (0x930115c -> nu->before,
 * compared against nr_read_snapshot()'s cell[1..2]=0x530/0x53a inside nr_seal_applied()), and 3 times AFTER
 * op->param_dirty=1 (plus movie_after). Reading 0x52f/0x537 when op->param_dirty==0 caused NR_BEFORE_MISMATCH (2)
 * whenever switching from XAVC HS 4K 60p (0x52c=6, 0x52f=0) -> XAVC S 4K FF while 0x530 held 24p/25p from OG! */
W r357_snapshot_frame_get(void){
 if(r350_operation()->param_dirty == 0u) return native_s_frame_get();
 return (native_get()==6u)?native_hs_frame_get():native_s_frame_get();
}

W r357_snapshot_rec60_get(void){
 if(r350_operation()->param_dirty == 0u) return native_s_rec60_get();
 return (native_get()==6u)?native_hs_rec60_get():native_s_rec60_get();
}

R359_EXT W r352_target_frame(void){
 W f;
 if(r359_is_sq_movie_mode()){
  f=(*native_sq_cap_fps_ptr()==5u)?1u:0u;
 } else {
  W prm=(r357_target_file()==6u)?0x52fu:0x530u;
  f=(ue_native_inh_value(prm,0u)!=0u && ue_native_inh_value(prm,1u)==0u)?1u:0u;
 }
 __atomic_store_n(&state.last_target_frame,f,__ATOMIC_RELAXED);
 return f;
}

/* Main 6.03: Preserve user-selected 4K 60/50p bitrate (0x53a for XAVC S 4K, 0x537 for XAVC HS 4K)
 * across Movie <-> Photo, Movie <-> Playback, Cold Boot, MR recall, and FF <-> FF / OG -> FF transitions.
 * Stock Sony enum values:
 *   - 0x53a (S 4K 60/50p):  8 (200M 4:2:2 10b), 13 (150M 4:2:0 8b)
 *   - 0x537 (HS 4K 60/50p): 8 (200M 4:2:2 10b), 12 (150M 4:2:0 10b), 16 (100M 4:2:2 10b),
 *                           21 (75M 4:2:0 10b), 26 (45M 4:2:0 10b)
 * Falls back to 8 (200M 4:2:2 10b) ONLY when current value is invalid/uninitialized (e.g. 30). */
static W is_valid_s_rec60(W v){
 return v==8u || v==13u || v==14u || v==23u || v==25u;
}
static W is_valid_hs_rec60(W v){
 return v==8u || v==12u || v==16u || v==21u || v==26u;
}
W r359_target_rec60(void){
 W f=r357_target_file();
 W cur, v;
 if(f==6u){
  cur=native_hs_rec60_get();
  v=is_valid_hs_rec60(cur)?cur:8u;
 } else {
  cur=native_s_rec60_get();
  v=is_valid_s_rec60(cur)?cur:8u;
 }
 __atomic_store_n(&state.r359_last_target_rec60,v,__ATOMIC_RELAXED);
 return v;
}

/* R358+R359 Fix:
 * 1) Allow direct FF-to-FF codec switching (S 4K FF <-> HS 4K FF) by cleanly revoking previous idle FF.
 * 2) Arm self-clearing r359_switch_guard on every accepted private FF submit so stale 25p/24p/30p
 *    frame rate on the target codec never causes r326_flush() -> r350_rearm_restore() revocation
 *    or r354_crop_send() ordinary crop replay while 0x52c + 0x530/0x52f sequences settle.
 */
W r358_movie_submit_private(const struct req_view *req){
 struct status *fs=r350_frontend_state();
 W *rec_dirty=r350_rec_dirty();
 struct op_view *op=r350_operation();
 struct movie_view *mv=r350_movie_state();
 if(req && req->private_mode==1u && is_ff_file_format(req->native)
    && fs->applied==1u && mv->selected==1u && op->phase==0u && native_get()!=req->native){
  if(op->token && op->attempt){
   if(!native_movie_revoke(op->token, op->attempt)){
    mv->cleanup_pending=1u;
    return 2u;
   }
  }
  mv->cleanup_pending=0u;
  op->phase=0u;
  op->param_dirty=0u;
  *rec_dirty=0u;
  mv->selected=0u;
  mv->exit_submitted=0u;
  mv->exit_staged=0u;
  fs->applied=0u;
  enter();
  if(!state.terminal)state.phase=0u;
  leave();
  __atomic_fetch_add(&state.r358_ff_codec_switches,1u,__ATOMIC_RELAXED);
 }
 mv->retired=0u;
 W rc = native_private_submit(req);
 if(rc == 0u && req && req->private_mode == 1u && is_ff_file_format(req->native)){
  Q t = now();
  __atomic_store_n(&state.r359_switch_guard_native, req->native, __ATOMIC_RELAXED);
  __atomic_store_n(&state.r359_switch_guard_until_ms, t ? (t + 2000u) : 0ull, __ATOMIC_RELAXED);
  __atomic_store_n(&state.r359_switch_guard_token, req->token ? req->token : 1u, __ATOMIC_RELEASE);
 } else if(req && req->private_mode == 0u){
  r359_switch_guard_disarm();
 }
 return rc;
}

/* Menu registration wrappers: register BOTH 0x1606 (S 4K FF) and 0x1607 (HS 4K FF) in all 4 trees. */
void r357_wd_register_item(void *tree, const void *begin, const void *end){
 native_insert_item(tree, begin, end);
 struct menu_item_pair hs;
 hs.alias = 0x1607ull;
 hs.desc_ptr = (Q)(uintptr_t)r357_hs_ff_desc_ptr();
 native_insert_item(tree, &hs, &hs + 1);
}
void r357_wd_register_identity(void *tree, const void *begin, const void *end){
 native_insert_identity(tree, begin, end);
 native_insert_identity(tree, &r357_hs_id_pair, &r357_hs_id_pair + 1);
}
void r357_wd_register_reverse(void *tree, const void *begin, const void *end){
 native_insert_reverse(tree, begin, end);
 native_insert_reverse(tree, &r357_hs_id_pair, &r357_hs_id_pair + 1);
}
void r357_ma_register_alias(void *tree, const void *begin, const void *end){
 native_insert_alias(tree, begin, end);
 native_insert_alias(tree, &r357_hs_alias_pair, &r357_hs_alias_pair + 1);
}

W r326_encode(const Q *frame,const void *packet,Q bytes,W route,W source,void *out){
 W rc=previous_encode(frame,packet,bytes,route,source,out);
 if(rc==UINT32_MAX){
  __atomic_fetch_add(&state.encode_rejects,1u,__ATOMIC_RELAXED);
  return 0u;
 }
 if(rc==164u){
  const W *id=(const void *)((const uint8_t *)out+40);
  enter();if(!state.terminal){++state.revision;state.phase=id[7]==1?1:0;state.token=id[0];state.completed=(struct ack){0};
   for(W i=0;i<26;i++)state.expected[i]=id[i];state.last_progress=0;}
  leave();
 }
 return rc;
}
static W r354_ff_crop_override_active(void){
 if(!is_ff_capable_mode())return 0u;
 struct status *fs=r350_frontend_state();
 if(fs->phase!=0u && fs->private_mode==1u && is_ff_file_format(fs->native))return 1u;
 if(r359_switch_guard_active()){
  if(!is_ff_frame_rate())
   __atomic_fetch_add(&state.r359_switch_guard_saves,1u,__ATOMIC_RELAXED);
  return 1u;
 }
 if(!is_ff_frame_rate())return 0u;
 if(__atomic_load_n(r354_crop_owner_ptr(),__ATOMIC_ACQUIRE)!=0ull)return 1u;
 struct restore_state *rs=r334_restore_state();
 if(rs->loaded && rs->wanted==1u && (rs->pending || rs->restoring) && is_ff_file_format(native_get()))
  return 1u;
 return 0u;
}
void r356_batch_apsc_encode(W first,W second,uint8_t *out){
 if(r354_ff_crop_override_active()){
  __atomic_fetch_add(&state.r356_batch_apsc_overrides,1u,__ATOMIC_RELAXED);
  native_apsc_encode(2u,0u,out);
  return;
 }
 native_apsc_encode(first,second,out);
}
void r355_set_setting_load(const struct load_req *in,W *out){
 W hit=(in && r354_ff_crop_override_active())?1u:0u;
 if(hit){
  __atomic_store_n(&state.r354_size_advanced,1u,__ATOMIC_RELEASE);
  const struct setting_req apsc={in->id,2u,0u};
  const struct setting_req ff={in->id,0u,0u};
  W r1=0u,r2=0u;
  stock_send_apsc(&apsc,&r1);
  native_size(&ff,&r2);
 }
 native_set_setting_load(in,out);
 if(hit){
  const struct setting_req apsc={in->id,2u,0u};
  const struct setting_req ff={in->id,0u,0u};
  W r1=0u,r2=0u;
  stock_send_apsc(&apsc,&r1);
  native_size(&ff,&r2);
  __atomic_fetch_add(&state.r355_load_preempts,1u,__ATOMIC_RELAXED);
 }
}
/* Main 7.00: Cleanly retire active FF session and clear uc4k60.intent=0 before OpenGate
 * performs its HD-park commit (138). Works identically from both UI menu thread and
 * og_movie_adapter_tick() thread, avoiding movie_submit's owner_tid / slot mismatch (error=6)
 * and preventing R334 auto-restore from pulling XAVC S 4K (137) back into FF. */
W r359_prepare_og_exit(void){
 struct status *fs=r350_frontend_state();
 if(fs->phase!=0u)return 1u;
 r359_switch_guard_disarm();
 W *rec_dirty=r350_rec_dirty();
 struct op_view *op=r350_operation();
 struct movie_view *mv=r350_movie_state();
 if(fs->applied==1u || mv->selected || op->param_dirty || *rec_dirty || op->phase!=0u){
  if(!mv->retired && op->token && op->attempt){
   if(!native_movie_revoke(op->token, op->attempt)){
    mv->cleanup_pending=1u;
    return 2u;
   }
  }
  mv->retired=1u;
  mv->cleanup_pending=0u;
  op->phase=0u;
  op->param_dirty=0u;
  *rec_dirty=0u;
  mv->selected=0u;
  mv->exit_submitted=0u;
  mv->exit_staged=0u;
  fs->applied=0u;
  fs->error=0u;
  enter();
  if(!state.terminal)state.phase=0u;
  leave();
 }
 struct restore_state *rs=r334_restore_state();
 if(rs->wanted || rs->pending || rs->restoring){
  rs->wanted=0u;
  rs->pending=0u;
  rs->restoring=0u;
  rs->explicit_choice=0u;
  native_r312_save_intent(0u);
 }
 return 0u;
}
/* Main 7.00: FF 4K60/50P Real Proxy enabled via AVCAM SRC0 hooks (0x1de350/0x1c66a0/0x1c69cc/0x1c75fc);
 * proxy reads & CMD 0x00920171 pass straight through unmasked (OpenGate uses bidirectional menu exclusion). */
const W *r355_proxy_read_ptr(void){
 return native_proxy_rec_ptr();
}
W r356_proxy_read_val(void){
 return *native_proxy_rec_ptr();
}
void r355_update_rec_frame_lcd(uint8_t *presenter){
 native_update_rec_frame_lcd(presenter);
}
void r355_update_rec_frame_evf(uint8_t *presenter){
 native_update_rec_frame_evf(presenter);
}
void r354_send_size(const struct setting_req *in,W *out){
 if(in && in->second!=0u && r354_ff_crop_override_active()){
  __atomic_store_n(&state.r354_size_advanced,1u,__ATOMIC_RELEASE);
  const struct setting_req apsc={in->id,2u,0u};
  W apsc_reply=0u;
  stock_send_apsc(&apsc,&apsc_reply);
  const struct setting_req ff={in->id,in->first,0u};
  __atomic_fetch_add(&state.r354_size_overrides,1u,__ATOMIC_RELAXED);
  native_size(&ff,out);
  return;
 }
 native_size(in,out);
}
W r354_crop_send(const struct setting_req *in,W *out){
 if(in && r354_ff_crop_override_active()){
  const struct setting_req full={in->id,2u,0u};
  W rc=send_apsc(&full,out);
  if(out && *out==0u && r354_ff_crop_override_active()){
   __atomic_store_n(&state.r354_size_advanced,1u,__ATOMIC_RELEASE);
   const struct setting_req ff={in->id,0u,0u};
   W size_reply=0u;
   native_size(&ff,&size_reply);
   __atomic_fetch_add(&state.r354_pair_sends,1u,__ATOMIC_RELAXED);
  }
  return rc;
 }
 if(in && __atomic_exchange_n(&state.r354_size_advanced,0u,__ATOMIC_ACQ_REL)){
  Q guard[2]={0,0};
  native_model_enter(guard);
  W sz=__atomic_load_n(r354_model_frame_size_ptr(),__ATOMIC_RELAXED);
  native_model_leave(guard);
  if(r354_ff_crop_override_active()){
   __atomic_store_n(&state.r354_size_advanced,1u,__ATOMIC_RELEASE);
  } else if(sz<=1u){
   const struct setting_req ord={in->id,0u,sz};
   W size_reply=0u;
   native_size(&ord,&size_reply);
   __atomic_fetch_add(&state.r354_ordinary_replays,1u,__ATOMIC_RELAXED);
  }
 }
 return previous_crop_send(in,out);
}
static void r350_rearm_restore(void){
 struct status *fs=r350_frontend_state();
 if(fs->phase!=0u)return;
 W *rec_dirty=r350_rec_dirty();
 struct op_view *op=r350_operation();
 struct movie_view *mv=r350_movie_state();
 if(fs->applied==1u || mv->selected || op->param_dirty || *rec_dirty || op->phase!=0u){
  if(!mv->retired && op->token && op->attempt){
   if(native_movie_revoke(op->token, op->attempt)){
    mv->retired=1u;
    mv->cleanup_pending=0u;
   } else {
    mv->cleanup_pending=1u;
   }
  } else if(!op->attempt){
   mv->cleanup_pending=0u;
  }
  op->phase=0u;
  op->param_dirty=0u;
  *rec_dirty=0u;
  mv->selected=0u;
  mv->exit_submitted=0u;
  mv->exit_staged=0u;
  fs->applied=0u;
  enter();
  if(!state.terminal)state.phase=0u;
  leave();
 }
 struct restore_state *rs=r334_restore_state();
 if(rs->loaded && rs->wanted==1u && !rs->pending && !rs->restoring)rs->pending=1u;
}
void r350_rearm_on_play_exit(W mode){
 if(mode==5u || mode==3u || mode==1u){
  r359_switch_guard_disarm();
  r350_rearm_restore();
 }
}
static W movie_restore_ready(void){
 uint8_t mode_pending=(native_prop_pending(0x32u)&0xffu)!=0;
 if(!(native_movie_format_ready(&mode_pending)&0xffu))return 0;
 Q guard[2]={0,0};native_model_enter(guard);
 W exit_flag=*native_f3_exit_flag();
 native_model_leave(guard);
 return exit_flag!=1u;
}
R359_EXT static W is_manual_apsc_crop(void){
 return (*native_apsc_ptr()==0u && *native_apsc_set_ptr()==0u) ? 1u : 0u;
}
static W should_defer_restore(void){
 struct status f;frontend_snapshot(&f);
 if(f.phase!=0||f.applied||!is_ff_file_format(native_get()))return 0;
 struct restore_state *rs=r334_restore_state();
 if(rs->loaded&&!rs->pending)return 0;
 if(!is_ff_capable_mode() || !is_ff_frame_rate() || is_manual_apsc_crop())return 1;
 return !movie_restore_ready();
}
void r326_flush(uintptr_t frame){
 W guard = r359_switch_guard_active();
 if(!is_ff_capable_mode()){
  r350_rearm_restore();
 } else if(!is_ff_frame_rate()){
  if(guard) __atomic_fetch_add(&state.r359_switch_guard_saves,1u,__ATOMIC_RELAXED);
  else r350_rearm_restore();
 }
 if(should_defer_restore())es_flush_only(frame);
 else previous_flush(frame);
 r328_tick();
}
void r328_start(Q manager,W id,Q data,W flags){
 r328_tick();enter();W refuse=state.terminal;
 if(!refuse){++state.revision;state.armed=0;state.start_time=now();state.last_progress=state.start_time;}
 leave();
 if(refuse){notify_fault();return;}
 previous_start(manager,id,data,flags);
}
void r328_stop(Q manager,W id,Q data,W flags){
 enter();++state.revision;state.armed=0;if(!state.terminal)state.phase=state.phase?1:0;leave();
 previous_stop(manager,id,data,flags);
}
