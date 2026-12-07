/* R356 CP SGC/Mode transition stretch fix + R355 UPM parity + R353/R351/R350 stack (6.91):
 * Preserves 100% of R353/R355 and closes R356 Fix #3 (intermittent LCD horizontal stretch on
 * 4K 24P/30P (0x0880), 4K 25P (0x08c0), APS-C 60P (0x0821), or Playback Exit (0x0860/0x0000) ->
 * FF 4K60P/50P (0x5002) transitions):
 * - Root Cause: Stock 0x5002 SGC table (0x00c01a48) has half-width 1754x2336 (2:1 horizontal ratio),
 *   while Movie 0x5002 SGC table (0x001113b4) has full-width 3504x2336 (1:1 square pixels).
 *   When CP queries 0x255988(0x5002) or 0xa3052e(0x5002) after R284 (0x00116ae0 != 0) activates FF
 *   but BEFORE active bank flips from 0x0880/0x08c0/0x0821/0x0860/0x0000 to 0x5002, R353 only checked
 *   0x0b20/0x0bc0 drain and fell through to Still 0x00c01a48 (1754x2336 -> 2:1 LCD horizontal stretch!).
 * - R356 Fix: Add is_ff_movie_cp(active) checking rd(0x00116ae0)!=0 && (is_movie_bank(active) ||
 *   rd(0x011cf8b8+0x11a4)==3) AFTER strict Still 0x5002 bank isolation checks in both
 *   is_5002_movie_context() and r349_sgc_5002(). Keeps Still 0x5002, Still mode, and non-FF Movie
 *   (0x00116ae0==0) 100% isolated.
 */
#include "irq.h"
#include "r353_diag.h"
#define NHOLD (ID_COUNT * 2)
enum { HOLD_FREE=0, HOLD_OPENING, HOLD_ACTIVE, HOLD_CLOSING, HOLD_UNKNOWN };
struct chan_guard {
    W active, faulted, primary_image, image;
    struct frame_id frame;
};
struct src_hold {
    W state, image, instance_lo, instance_hi, mh_address, unit, handle, base[2], capacity;
    W mh[20];
};
struct table {
    struct chan_guard guard[4];
    struct src_hold hold[NHOLD];
};
static struct table *volatile *const root=(void *)0x116fd4;
extern W r340_lock(void);
extern void r340_unlock(W);
#define lock r340_lock
#define unlock r340_unlock
extern void *native_malloc(W);
extern void native_free(void *);
extern W native_target(W), native_addref(W), native_release(W);
extern W native_prepare(W,W,W,W), previous_submit(W *,W,W);
extern W native_send(W,W,W), native_close(W,W);
extern W native_seal(W,W), native_open_copy(W,W,W,W), native_mdt_send(W,W,W);
extern W native_stp_set_func(W,W);
extern W native_tdl_set_trig(W,W,W);
extern W native_vfx_validate_4232(W *,W);
extern void native_sgc_copy_a8(W,W), native_sgc_copy_128(W,W);
extern void r340_copy(void *,const void *,W);
extern void r340_zero(void *,W);
#define copy r340_copy
#define zero r340_zero
static W rd(W p){return *(volatile W *)(uintptr_t)p;}
static W layout(W cache){
    const uint8_t *p=(const uint8_t *)(uintptr_t)cache;
    const uint16_t *h=(const uint16_t *)(uintptr_t)cache;
    return p[0x1c]==1&&p[0x20]==5&&p[0x21]==1&&h[0x2e/2]==3840&&h[0x30/2]==2160&&h[0x3e/2]==3840&&h[0x40/2]==2160;
}
static __attribute__((noinline)) W same_frame_id(const struct frame_id *a,const struct frame_id *b){
    return a->pool_slot==b->pool_slot&&a->lo==b->lo&&a->hi==b->hi;
}
W r342_valid_mh_off(W off){
    static const uint16_t offsets[]={0x20,0x70,0xc0,0x110,0x180,0x1f0,0x260,0x2d0,0x3d0};
    for(W i=0;i<9;i++)if(off==offsets[i])return 1;
    return 0;
}
static __attribute__((noinline)) W ensure_table(void){
    if(*root)return 1;
    struct table *t=native_malloc(sizeof(*t));
    if(!t)return 0;
    zero(t,sizeof(*t));
    W ps=lock();
    if(!*root){*root=t;t=0;}
    unlock(ps);
    if(t)native_free(t);
    return 1;
}
static W r350_abort_pool_img(W img){
    if(img<ID_POOL_FIRST)return 0u;
    W delta=img-ID_POOL_FIRST;
    if(delta>=ID_COUNT*ID_POOL_STRIDE||(delta%ID_POOL_STRIDE)!=0u)return 0u;
    *(volatile uint8_t *)(uintptr_t)(img+0x11f6u)=1u;
    return 1u;
}
W r351_stage0_check(W img,W cur_vd){
    if(img<ID_POOL_FIRST)return 1u;
    W delta=img-ID_POOL_FIRST;
    if(delta>=ID_COUNT*ID_POOL_STRIDE||(delta%ID_POOL_STRIDE)!=0u)return 1u;
    W mode=rd(img+0x4b8u);
    W delay=rd(img+0xfe8u);
    W vd24=cur_vd&0x00ffffffu;
    W l2_vd=(vd24+delay)&0x00ffffffu;
    W ps=lock();
    if(mode==0x5002u){
        R351_STATE[0]=1u;
        R351_STATE[1]=0u;
        R351_STATE[2]=l2_vd;
        R351_STATE[3]=delay;
        W c5002=((R351_DIAG[0]>>16)+1u)&0xffffu;
        R351_DIAG[0]=(c5002<<16)|(R351_DIAG[0]&0xffffu);
        R351_DIAG[1]=((delay&0xffffu)<<16)|(R351_DIAG[1]&0xffffu);
        R351_DIAG[2]=l2_vd;
        unlock(ps);
        return 1u;
    }
    if(mode==0x0b20u||mode==0x0bc0u){
        R351_DIAG[1]=(R351_DIAG[1]&0xffff0000u)|(delay&0xffffu);
        if(R351_STATE[0]){
            W post_cnt=R351_STATE[1];
            W last_l2=R351_STATE[2];
            int32_t diff=(int32_t)(((l2_vd-last_l2)&0x00ffffffu)<<8)>>8;
            W reason=0u;
            if(post_cnt<2u)reason|=1u;
            if(post_cnt<4u&&diff<=0&&diff>-8)reason|=2u;
            if(reason){
                R351_STATE[1]=post_cnt+1u;
                W sc=((R351_DIAG[0]&0xffffu)+1u)&0xffffu;
                R351_DIAG[0]=(R351_DIAG[0]&0xffff0000u)|sc;
                R351_DIAG[3]=((((W)diff)&0xffffu)<<16)|((post_cnt&0xffu)<<8)|(reason&0xffu);
                unlock(ps);
                *(volatile uint8_t *)(uintptr_t)(img+0x11f6u)=1u;
                return 0u;
            }
            R351_STATE[0]=0u;
            R351_STATE[1]=0u;
        }
        unlock(ps);
        return 1u;
    }
    R351_STATE[0]=0u;
    R351_STATE[1]=0u;
    unlock(ps);
    return 1u;
}
void r350_patch_imyco1_desc(W desc,W image){
    if(!desc||!image||!native_target(image))return;
    W wh=(3840u|(2160u<<16));
    if(rd(desc+0x3cu)==wh&&rd(desc+0x44u)==wh&&rd(desc+0x4cu)==wh){
        *(volatile uint16_t *)(uintptr_t)(desc+0x44u)=3824u;
        *(volatile uint16_t *)(uintptr_t)(desc+0x4cu)=3824u;
        R350_INC32(0);
    }
}
static W is_movie_bank(W bank){
    if(!bank||rd(bank+0x1cu)!=0u)return 0u;
    W pipe=rd(bank+0x2cu);
    return (pipe==0x4394a9u||pipe==0x4331c5u||pipe==0x437575u)?1u:0u;
}
static W is_5002_movie_bank(W bank){
    return (bank&&rd(bank)==0x5002u&&is_movie_bank(bank))?1u:0u;
}
static W is_ff_movie_cp(W active){
    return (rd(0x00116ae0u)!=0u&&(is_movie_bank(active)||rd(0x011cf8b8u+0x11a4u)==3u))?1u:0u;
}
static W is_5002_movie_context(void){
    W bank0=0x011d06a0u,bank1=0x011d0d28u;
    W sel=*(const volatile uint8_t *)(uintptr_t)(0x011d0680u+0xae5u);
    W active=sel?bank1:bank0;
    W other=sel?bank0:bank1;
    W res=0u;
    if(is_5002_movie_bank(active))res=1u;
    else if(rd(active)==0x5002u)res=0u;
    else if(is_5002_movie_bank(other))res=1u;
    else if(rd(other)==0x5002u)res=0u;
    else if((rd(active)==0x0b20u||rd(active)==0x0bc0u)&&is_movie_bank(active))res=1u;
    else if(is_ff_movie_cp(active))res=1u;
    R353_DIAG[3]=((rd(active)&0xffffu)<<16)|((sel&0xffu)<<8)|(res&0xffu);
    return res;
}
W r353_mode_5002(W kind){
    /* kind: 0 = is_movie_mode (0xa3052e), 1 = is_still_mode (0xa30542), 2 = is_movie_rec_mode (0xa30566). */
    W m=is_5002_movie_context();
    W ps=lock();
    if(kind==0u){
        if(m){
            W hi=((R353_DIAG[0]>>16)+1u)&0xffffu;
            R353_DIAG[0]=(hi<<16)|(R353_DIAG[0]&0xffffu);
        } else {
            W lo=(R353_DIAG[0]+1u)&0xffffu;
            R353_DIAG[0]=(R353_DIAG[0]&0xffff0000u)|lo;
        }
    } else if(kind==2u){
        if(m){
            W hi=((R353_DIAG[1]>>16)+1u)&0xffffu;
            R353_DIAG[1]=(hi<<16)|(R353_DIAG[1]&0xffffu);
        }
    } else if(kind==1u){
        if(!m){
            W lo=(R353_DIAG[1]+1u)&0xffffu;
            R353_DIAG[1]=(R353_DIAG[1]&0xffff0000u)|lo;
        }
    }
    unlock(ps);
    return (kind==1u)?(m^1u):m;
}
W r349_sgc_5002(W caller_lr){
    /* Preserve R297 0x111060 contract: 0x11109c calls 0x255988 (LR==0x1110a1) and expects 0x00C01A48. */
    if(caller_lr==0x1110a1u)return 0x00c01a48u;
    W flag=rd(0x011d0dfcu);
    W active=flag?0x011d06a0u:0x011d0d28u;
    W other=flag?0x011d0d28u:0x011d06a0u;
    W match=0u,drain_0b20=0u;
    if(is_5002_movie_bank(active)){
        match=1u;
    } else if(rd(active)==0x5002u){
        /* Strict Photo/Still 0x5002 isolation when active bank is 0x5002 non-Movie. */
        return 0x00c01a48u;
    } else if(is_5002_movie_bank(other)){
        match=1u;
    } else if(rd(other)==0x5002u){
        /* Strict isolation during Movie -> Still 0x5002 transition. */
        return 0x00c01a48u;
    } else if(((rd(active)==0x0b20u||rd(active)==0x0bc0u)&&is_movie_bank(active))||is_ff_movie_cp(active)){
        /* R350/R352 drain + R356 Fix #3: FF 4K60P/50P transition from 0x0880/0x08c0/0x0821/0x0860/0x0000. */
        match=1u;
        drain_0b20=1u;
    }
    if(match){
        W ps=lock();
        W hits=((R346_EXTRA[12]>>16)+1u)&0xffffu;
        R346_EXTRA[12]=(hits<<16)|(caller_lr&0xffffu);
        if(drain_0b20)R350_DIAG[3]++;
        unlock(ps);
        return 0x001113b4u;
    }
    return 0x00c01a48u;
}
void r349_record_cancel_l2(W img,W caller_lr){
    if(!img||rd(img+0x4b8u)!=0x5002u)return;
    W st=rd(img+0x8f4u);
    W ps=lock();
    W cnt=((R346_EXTRA[13]>>16)+1u)&0xffffu;
    R346_EXTRA[13]=(cnt<<16)|(caller_lr&0xffffu);
    if(((st|1u)==3u)&&!(R346_EXTRA[29]>>16)){
        R346_EXTRA[29]=((caller_lr&0xffffu)<<16)|(R346_EXTRA[29]&0xffffu);
    }
    unlock(ps);
}
W r349_record_sync_emerg(W rc,W line){
    W ps=lock();
    W old=R346_EXTRA[29];
    W cnt=(old>>8)&0xffu;
    if(cnt<0xffu)cnt++;
    R346_EXTRA[29]=(old&0xffff0000u)|(cnt<<8)|(line&0xffu);
    unlock(ps);
    return rc;
}
W r349_record_param_l2(W rc){
    W ps=lock();
    W old=R346_EXTRA[31];
    if(!rc){
        W ok=((old>>16)+1u)&0xffffu;
        R346_EXTRA[31]=(ok<<16)|(old&0xffffu);
    } else {
        W ec=(old>>8)&0xffu;
        if(ec<0xffu)ec++;
        W frc=(old&0xffu)?(old&0xffu):((rc&0xffu)?(rc&0xffu):0xffu);
        R346_EXTRA[31]=(old&0xffff0000u)|(ec<<8)|frc;
    }
    unlock(ps);
    return rc;
}
void r348_post_4455a4(W bank,W sl,W rc){
    (void)rc;
    if(!bank||!sl||!is_5002_movie_bank(bank))return;
    W before_w=*(const volatile uint16_t *)(uintptr_t)(sl+0x3cu);
    W before_h=*(const volatile uint16_t *)(uintptr_t)(sl+0x3eu);
    W sl_scale=rd(sl+0x0cu);
    W bank_cm=rd(bank+0x0cu)&0xfu;
    W live_c34=(*(const volatile uint8_t *)(uintptr_t)(0x011d0680u+0xc34u)>>3)&3u;
    W z1262=*(const volatile uint16_t *)(uintptr_t)0x01041262u;
    W eis_st=*(const volatile uint8_t *)(uintptr_t)0x01450bc0u;
    W fc2920=rd(0x00fc2920u)&0xffu;
    W c130=rd(0x0143c130u)&0xffu;
    W pal0=*(const volatile uint8_t *)(uintptr_t)0x00fbcc34u;
    W pal1=*(const volatile uint8_t *)(uintptr_t)0x014f6d3au;
    native_sgc_copy_a8(sl+0x14u,0x1113b4u+0xa8u);
    native_sgc_copy_128(sl+0x28u,0x1113b4u+0x128u);
    uint16_t dst_w=*(const uint16_t *)(uintptr_t)(0x1113b4u+0x1a4u);
    uint16_t dst_h=*(const uint16_t *)(uintptr_t)(0x1113b4u+0x1a6u);
    *(volatile uint16_t *)(uintptr_t)(sl+0x3cu)=dst_w;
    *(volatile uint16_t *)(uintptr_t)(sl+0x3eu)=dst_h;
    *(volatile W *)(uintptr_t)(sl+0x40u)=0u;
    *(volatile W *)(uintptr_t)(sl+0x44u)=0u;
    W ps=lock();
    W hits=((R346_EXTRA[23]>>16)+1u)&0xffffu;
    R346_EXTRA[23]=(hits<<16)|(W)dst_w;
    (void)before_w;(void)before_h;(void)sl_scale;(void)fc2920;(void)c130;(void)pal0;(void)pal1;
    R353_DIAG[2]=(bank_cm<<28)|(live_c34<<24)|(z1262<<8)|eis_st;
    unlock(ps);
}
W r346_stp_set_func(W hdl,uint8_t *cfg,W img){
    W rewritten=0;
    if(cfg&&img&&rd(img+0x4b8u)==0x5002u&&
       rd(img+0x164u)==(3520u|(2336u<<16))&&
       rd(img+0x168u)==(3504u|(2336u<<16))&&
       cfg[1]==1u&&
       rd((W)(uintptr_t)(cfg+0x14u))==1760u&&
       rd((W)(uintptr_t)(cfg+0x08u))==3504u&&
       rd((W)(uintptr_t)(cfg+0x0cu))==2336u){
        *(volatile W *)(uintptr_t)(cfg+0x08u)=3520u;
        *(volatile W *)(uintptr_t)(cfg+0x20u)=3520u;
        rewritten=1u;
    }
    W rc=native_stp_set_func(hdl,(W)(uintptr_t)cfg);
    if(!rc){
        if(rewritten)R346_EX_INCHI(1);
    } else {
        R346_EX_INCLO(1);
    }
    return rc;
}
W r346_tdl_set_trig(W tdl_id,W trig0,W trig1,W wh_ptr,W l1_strm,W l2_strm){
    R346_EXTRA[17]=((l1_strm&0xffffu)<<16)|(l2_strm&0xffffu);
    if(wh_ptr){
        W w=*(const volatile uint16_t *)(uintptr_t)wh_ptr;
        W h=*(const volatile uint16_t *)(uintptr_t)(wh_ptr+2u);
        R346_EXTRA[3]=((h&0xffffu)<<16)|(w&0xffffu);
    }
    if(tdl_id==3u&&trig0==0x18u&&trig1==0x19u&&l1_strm==1u&&l2_strm==5u){
        trig1=0x18u;
        R346_EX_INCHI(2);
    } else {
        R346_EX_INCLO(2);
    }
    return native_tdl_set_trig(tdl_id,trig0,trig1);
}
W r347_record_tdl_param(W rc,W mode,W tdl_id){
    R346_EXTRA[5]=((mode&0xffffu)<<16)|(rc&0xffffu);
    if(rc==1u){
        R346_EX_INCHI(4);
    } else {
        R346_EX_INCLO(4);
        if(!R346_EXTRA[21]&&tdl_id<5u){
            /* Exact TDL[tdl_id]+0x1f4 error code (0xa90c90 stride = 127*4 = 0x1fc). */
            R346_EXTRA[21]=rd(0x1463b20u+tdl_id*0x1fcu+0x1f4u);
        }
        W ps=lock();
        if(!(R346_EXTRA[22]&0xffffu)){
            R346_EXTRA[22]=(R346_EXTRA[22]&0xffff0000u)|(mode&0xffffu);
        }
        unlock(ps);
    }
    return rc;
}
W r346_record_dst_multi(W rc,W sb){
    W ps=lock();
    R346_EXTRA[7]=((rc&0xffffu)<<16)|(R346_EXTRA[7]&0xffffu);
    if(rc&&!(R346_EXTRA[22]&0xffff0000u)){
        R346_EXTRA[22]=((rc&0xffffu)<<16)|(R346_EXTRA[22]&0xffffu);
    }
    unlock(ps);
    if(!rc){
        R346_EX_INCHI(6);
    } else {
        R346_EX_INCLO(6);
        if(sb>=ID_POOL_FIRST+0xb30u&&r350_abort_pool_img(sb-0xb30u))R350_INC32(1);
    }
    return rc;
}
W r347_pre_vfx_submit(W ctx,uint8_t *c0,uint8_t *c1,const W *hdl_ptr){
    (void)ctx;(void)hdl_ptr;
    W is_dl_only=0u;
    if((W)(uintptr_t)c0>=0x100000u&&rd((W)(uintptr_t)(c0+0x158u))==0u&&rd((W)(uintptr_t)(c0+0x1c8u))==0x10000u){
        is_dl_only=1u;
        /* Scrub uninitialized StartVfx Port 3 stack garbage read by 0xa95a80 (DCE) & 0xa95238. */
        zero(c0+0x158u,0x70u);
        W c0_p4_iil=rd((W)(uintptr_t)(c0+0x230u))&0xffffu;
        W c0_p0_w=rd((W)(uintptr_t)(c0+0x18u))&0xffffu;
        W c0_p4_w=rd((W)(uintptr_t)(c0+0x1d8u))&0xffffu;
        W c1_p4_iil=0u,c1_p0_w=0u,c1_p4_w=0u;
        if((W)(uintptr_t)c1>=0x100000u){
            if(rd((W)(uintptr_t)(c1+0x158u))==0u&&rd((W)(uintptr_t)(c1+0x1c8u))==0x10000u){
                zero(c1+0x158u,0x70u);
            }
            c1_p4_iil=rd((W)(uintptr_t)(c1+0x230u))&0xffffu;
            c1_p0_w=rd((W)(uintptr_t)(c1+0x18u))&0xffffu;
            c1_p4_w=rd((W)(uintptr_t)(c1+0x1d8u))&0xffffu;
        }
        R346_EXTRA[25]=(c0_p4_iil<<16)|c1_p4_iil;
        R346_EXTRA[27]=(c0_p0_w<<16)|c1_p0_w;
        R346_EXTRA[28]=(c0_p4_w<<16)|c1_p4_w;
    }
    return is_dl_only;
}
W r347_record_vfx_submit(W rc,W is_dl_only,const uint8_t *c0,W dest_wh_ptr){
    W ps=lock();
    R346_EXTRA[7]=(R346_EXTRA[7]&0xffff0000u)|(rc&0xffffu);
    if(rc&&!(R346_EXTRA[19]&0xffff0000u)){
        W fl=(is_dl_only?1u:0u);
        if(c0){
            if(rd((W)(uintptr_t)(c0+0x158u)))fl|=2u;
            if(rd((W)(uintptr_t)(c0+0x1c8u)))fl|=4u;
            if(rd((W)(uintptr_t)(c0+0x08u)))fl|=8u;
        }
        R346_EXTRA[19]=((rc&0xffffu)<<16)|fl;
    }
    unlock(ps);
    if(!rc){
        R346_EX_INCHI(8);
    } else {
        R346_EX_INCLO(8);
        W aborted=0u;
        if(dest_wh_ptr>=ID_POOL_FIRST+0x168u)aborted=r350_abort_pool_img(dest_wh_ptr-0x168u);
        if(!aborted&&dest_wh_ptr>=ID_POOL_FIRST+0x164u)aborted=r350_abort_pool_img(dest_wh_ptr-0x164u);
        if(aborted)R350_INC32(2);
    }
    if(is_dl_only){
        if(!rc)R346_EX_INCHI(20); else R346_EX_INCLO(20);
    }
    return rc;
}
W r347_vfx_validate(W *fp,W mode){
    W p3_en=fp?fp[0x168u/4u]:0u;
    W p4_en=fp?fp[0x1d8u/4u]:0u;
    W dl_only=(fp&&p3_en==0u&&p4_en==0x10000u)?1u:0u;
    if(dl_only){
        /* Root Cause #3 Fix: bypass W0 DCE compression when Port 3 is disabled (Port 4 DL-only). */
        fp[0x0cu/4u]=1u;
        R346_EX_INCHI(18);
    }
    W rc=native_vfx_validate_4232(fp,mode);
    if(dl_only){
        if(!rc)R346_EX_INCHI(30); else R346_EX_INCLO(30);
    }
    if(rc)R346_EX_INCLO(18);
    return rc;
}
void r346_record_vfx_isr(W core){
    W after_rec=(R346_EXTRA[18]>>16)!=0u;
    if(core==0u){
        R346_EX_INCHI(9);
        if(after_rec)R346_EX_INCHI(24);
    } else if(core==1u){
        R346_EX_INCLO(9);
        if(after_rec)R346_EX_INCLO(24);
    }
}
W r346_mdt_send(W a0,W buf,W size){
    if(buf&&size>=0x5c00u){
        volatile W *dst=(volatile W *)(uintptr_t)(buf+0x5700u);
        W ticks=R346_DIAG[8]+1u;
        R346_DIAG[8]=ticks;
        dst[0]=R346_MDT_MAGIC;
        dst[1]=ticks;
        for(W i=0;i<12u;i++)dst[2u+i]=R346_DIAG[i];
        for(W i=0;i<R346_EXTRA_WORDS;i++)dst[14u+i]=R346_EXTRA[i];
        for(W i=0;i<R350_DIAG_WORDS;i++)dst[46u+i]=R350_DIAG[i];
        for(W i=0;i<R351_DIAG_WORDS;i++)dst[50u+i]=R351_DIAG[i];
        for(W i=0;i<R353_DIAG_WORDS;i++)dst[54u+i]=R353_DIAG[i];
        __asm__ volatile("dmb sy\n\tdsb sy":::"memory");
    }
    return native_mdt_send(a0,buf,size);
}
void r339_hold_io_by_mh(W mh){
    if(mh<ID_POOL_FIRST)return;
    W delta=mh-ID_POOL_FIRST;
    if(delta>=ID_COUNT*ID_POOL_STRIDE)return;
    W off=delta%ID_POOL_STRIDE;
    if(!r342_valid_mh_off(off))return;
    W image=mh-off;
    if(!native_target(image)||*(const uint8_t *)(uintptr_t)(image+0x11f6))return;
    if(rd(mh)==0xffffffffu||!*(const uint16_t *)(uintptr_t)(mh+4)||!*(const uint8_t *)(uintptr_t)(mh+6))return;
    struct identity id;
    if(!r316_lookup(image,0,0,&id)||id.source_image)return;
    W needed=0;
    if(id.core_mask){
        for(W c=0;c<2;c++){
            if(!(id.core_mask&(1u<<c)))continue;
            if(id.core[c].input.kind==IO_MEMORY&&id.core[c].input.mh_address==mh)needed=1;
            if(id.core[c].output.kind==IO_MEMORY&&id.core[c].output.mh_address==mh)needed=1;
        }
    }
    if(id.core_mask!=3&&off==0x1f0u)needed=1;
    if(!needed||!ensure_table())return;
    W ps=lock();struct table *t=*root;struct src_hold *h=0;
    for(W i=0;i<NHOLD;i++)if(t->hold[i].state&&t->hold[i].image==image&&t->hold[i].mh_address==mh){unlock(ps);return;}
    for(W i=0;i<NHOLD;i++)if(!t->hold[i].state){h=&t->hold[i];break;}
    if(!h){unlock(ps);return;}
    zero(h,sizeof(*h));
    h->state=HOLD_OPENING;h->image=image;h->instance_lo=id.instance_lo;h->instance_hi=id.instance_hi;
    h->mh_address=mh;h->unit=rd(mh+8);h->handle=rd(mh);copy(h->base,(const void *)(uintptr_t)(mh+0x10),8);
    h->capacity=rd(mh+0x18);
    unlock(ps);
    native_addref(image);
    W hmh=(W)(uintptr_t)h->mh;
    W rc=native_open_copy(hmh,mh,1,5);
    W ok=!rc&&*(const uint8_t *)(uintptr_t)(hmh+6)&&rd(hmh)==h->handle&&rd(hmh+8)==h->unit&&
         rd(hmh+0x10)==h->base[0]&&rd(hmh+0x14)==h->base[1]&&rd(hmh+0x18)>=h->capacity;
    if(ok){
        ps=lock();h->state=HOLD_ACTIVE;unlock(ps);
        R346_INCHI(3);
        return;
    }
    if(*(const uint8_t *)(uintptr_t)(hmh+6))(void)native_close(hmh,5);
    ps=lock();zero(h,sizeof(*h));unlock(ps);
    native_release(image);
}
W r338_hold_owns(W image,const struct io_id *io){
    W ps=lock(),owned=0;
    if(*root)for(W i=0;i<NHOLD;i++){
        const struct src_hold *h=&(*root)->hold[i];
        W hmh=(W)(uintptr_t)h->mh;
        if(h->state==HOLD_ACTIVE&&h->image==image&&h->mh_address==io->mh_address&&
           *(const uint8_t *)(uintptr_t)(hmh+6)&&
           rd(hmh)==h->handle&&rd(hmh+8)==h->unit&&
           io->handle==h->handle&&io->unit==h->unit&&
           io->base_lo==h->base[0]&&io->base_hi==h->base[1]&&
           !io->bytes_hi&&h->capacity>=io->bytes_lo){owned=1;break;}
    }
    unlock(ps);return owned;
}
W r338_count_holds(W image){
    W ps=lock(),cnt=0;
    if(*root)for(W i=0;i<NHOLD;i++)if((*root)->hold[i].state==HOLD_ACTIVE&&(*root)->hold[i].image==image)cnt++;
    unlock(ps);return cnt;
}
W r338_release_hold(W image){
    W all_ok=1;
    for(;;){
        W ps=lock();struct src_hold *h=0;
        if(*root)for(W i=0;i<NHOLD;i++)if((*root)->hold[i].state==HOLD_ACTIVE&&(*root)->hold[i].image==image){h=&(*root)->hold[i];break;}
        if(!h){unlock(ps);return all_ok;}
        h->state=HOLD_CLOSING;unlock(ps);
        W hmh=(W)(uintptr_t)h->mh,saved[20];
        copy(saved,(const void *)(uintptr_t)hmh,sizeof(saved));
        W rc=native_close(hmh,5);
        if(rc){
            ps=lock();copy((void *)(uintptr_t)hmh,saved,sizeof(saved));h->state=HOLD_UNKNOWN;unlock(ps);
            all_ok=0;
            continue;
        }
        native_release(image);
        ps=lock();zero(h,sizeof(*h));unlock(ps);
        R346_INCLO(3);
    }
}
W r323_prepare(W channel,W aggregate,W description,W flag,W image){
    if(channel>=4)return native_prepare(channel,aggregate,description,flag);
    W target=native_target(image);
    if(!target){
        if(*root){W ps=lock();zero(&(*root)->guard[channel],sizeof(struct chan_guard));unlock(ps);}
        return native_prepare(channel,aggregate,description,flag);
    }
    if(flag==0x14f724bu)R346_INCLO(7); else R346_INCHI(7);
    W ch_en_pre=rd(0x1451710+channel*4);
    W mh=rd(description+0x14);
    W mh_ok=(mh&&rd(mh)!=0xffffffffu&&*(const uint16_t *)(uintptr_t)(mh+4))?1u:0u;
    W mh_own=mh_ok?(*(const uint8_t *)(uintptr_t)(mh+6)?1u:0u):0u;
    W mh_cap=mh_ok?rd(mh+0x18):0u;
    /* Root Cause #1 Fix: force copy-mode (*flag = 0) on 0xa20550 so 0x13ca78 runs
     * native_open_copy into cmh and caller 0xa20558 does not zero [img+0x1f6]. */
    W forced_copy=0u;
    if(flag&&flag!=0x14f724bu&&mh_own&&*(volatile uint8_t *)(uintptr_t)flag){
        *(volatile uint8_t *)(uintptr_t)flag=0u;
        forced_copy=1u;
        R346_EX_INCHI(14);
    }
    struct identity id;
    W ok_id=r316_lookup(image,0,0,&id);
    W is_clone=(ok_id&&id.source_image)?1u:0u;
    W primary=(ok_id&&id.source_image)?id.source_image:image;
    W ok_tbl=ensure_table();
    W rc=native_prepare(channel,aggregate,description,flag);
    if(forced_copy&&mh_ok&&*(const uint8_t *)(uintptr_t)(mh+6))R346_EX_INCLO(14);
    W ch_en_post=rd(0x1451710+channel*4);
    W cache=0x11de7d0+channel*0x48;
    W cmh=0x11de640+channel*0x50;
    W msub=(ch_en_post==2?0u:1u)|(layout(cache)?0u:2u)|(mh_cap>=10368000u?0u:4u)|(*(const uint8_t *)(uintptr_t)(cmh+6)?0u:8u);
    if(ok_tbl){
        W ps=lock();
        struct chan_guard *g=&(*root)->guard[channel];
        if(!msub&&ok_id){
            W keep_fault=(g->active&&same_frame_id(&g->frame,&id.frame))?g->faulted:0u;
            zero(g,sizeof(*g));
            g->active=1u;
            g->faulted=keep_fault;
            g->primary_image=primary;
            g->image=image;
            g->frame=id.frame;
            R346_EXTRA[0]=id.frame.lo;
        } else {
            zero(g,sizeof(*g));
        }
        unlock(ps);
    }
    r341_set(10,((image&0xffffu)<<16)|((ch_en_pre&0xffu)<<8)|(is_clone<<4)|(mh_own<<3)|((ok_id?1u:0u)<<1));
    W prev0=R346_DIAG[0];
    r341_set(0,R346_MAGIC_HI|(prev0&0x000ff000u)|((msub&0xfu)<<8)|
             ((ok_id?1u:0u)<<7)|(is_clone<<5)|(mh_own<<4)|((ch_en_pre&3u)<<2)|(ch_en_post&3u));
    return rc;
}
W r323_submit(W *context,W child,W core){
    return previous_submit(context,child,core);
}
W r323_channel(W channel){
    if(channel>=4)return 0;
    W ch_state=rd(0x1451710+channel*4);
    if(ch_state!=2||!*root){
        if(*root){W ps=lock();zero(&(*root)->guard[channel],sizeof(struct chan_guard));unlock(ps);}
        return ch_state;
    }
    W ps=lock();
    struct chan_guard *g=&(*root)->guard[channel];
    if(!g->active){unlock(ps);return 2;}
    W done_mask=0,fault_seen=g->faulted;
    struct journal *j=*(struct journal *volatile *)0x116fc8;
    if(j)for(W i=0;i<NRECORD;i++){
        const struct completion *r=&j->record[i];
        if(!r->flags||!same_frame_id(&r->identity.frame,&g->frame))continue;
        if(r->core<2&&r->flags==DONE&&!r->status)done_mask|=1u<<r->core;
        if((r->flags&FAULT)||r->schedule_rc||r->status)fault_seen=1;
    }
    W img_err=(g->image&&*(const volatile uint8_t *)(uintptr_t)(g->image+0x11f6u))||
              (g->primary_image&&*(const volatile uint8_t *)(uintptr_t)(g->primary_image+0x11f6u));
    W ret=2u;
    if(fault_seen||img_err){
        zero(g,sizeof(*g));
        *(volatile W *)(uintptr_t)(0x1451710u+channel*4u)=1u;
        ret=1u;
    } else {
        zero(g,sizeof(*g));
        ret=2u;
    }
    unlock(ps);
    W prev0=R346_DIAG[0];
    r341_set(0,R346_MAGIC_HI|((ret&0xfu)<<16)|((done_mask&0xfu)<<12)|(prev0&0x00000fffu));
    if(ret==2u)R346_INCHI(5); else R346_INCLO(5);
    return ret;
}
W r323_seal(W metadata,W client,W stream,W channel){
    (void)stream;(void)channel;
    return native_seal(metadata,client);
}
W r323_publish(W channel,W metadata,W flags){
    if(channel<4&&*root){
        W ps=lock();
        zero(&(*root)->guard[channel],sizeof(struct chan_guard));
        unlock(ps);
    }
    W rc=native_send(channel,metadata,flags);
    if(!rc&&channel<4&&*root)R346_INCHI(6);
    return rc;
}
W r323_cache_close(W mh,W client){
    if(mh>=0x11de640u&&mh<0x11de780u&&(mh-0x11de640u)%0x50u==0){
        W rc=native_close(mh,client);
        if(!rc&&*root)R346_INCLO(6);
        return rc;
    }
    return native_close(mh,client);
}
W r324_cancel_delivery(W image){
    struct identity id;
    W has_id=r316_lookup(image,0,0,&id);
    if(*root){
        W ps=lock();
        for(W i=0;i<4;i++){
            struct chan_guard *g=&(*root)->guard[i];
            if(g->active&&(g->image==image||g->primary_image==image||(has_id&&same_frame_id(&g->frame,&id.frame)))){
                g->faulted=1u;
                if(rd(0x1451710u+i*4u)==2u)*(volatile W *)(uintptr_t)(0x1451710u+i*4u)=1u;
            }
        }
        unlock(ps);
    }
    return 1;
}
void r324_completed_failure(W image){
    (void)r324_cancel_delivery(image);
}
W r324_delivery_owns(W image,const struct io_id *io){
    struct identity id;
    W has_id=r316_lookup(image,0,0,&id);
    W ps=lock(),owned=0;
    if(*root)for(W i=0;i<4;i++){
        const struct chan_guard *g=&(*root)->guard[i];
        W mh=0x11de640u+i*0x50u;
        if(g->active&&!g->faulted&&
           (g->image==image||g->primary_image==image||(has_id&&same_frame_id(&g->frame,&id.frame)))&&
           rd(0x1451710+i*4)==2&&*(const uint8_t *)(uintptr_t)(mh+6)&&
           rd(mh)==io->handle&&rd(mh+8)==io->unit&&
           rd(mh+0x10)==io->base_lo&&rd(mh+0x14)==io->base_hi&&
           !io->bytes_hi&&rd(mh+0x18)>=io->bytes_lo){owned=1;break;}
    }
    unlock(ps);return owned;
}
