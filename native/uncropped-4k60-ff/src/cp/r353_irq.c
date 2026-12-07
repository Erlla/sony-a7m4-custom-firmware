/* R351 CP IRQ & dual-core SRC1 journal module (6.86).
 * Preserves 100% of R350 IRQ/owner logic; R351_STATE @ 0x116f14 & R351_DIAG @ 0x116f24 sit in
 * untouched boot-cleared RW between d[12..23] (0x116ee4..0x116f13) and R350_DIAG (0x116f34..0x116f43).
 */
#include "irq.h"
#include "owner.h"
#include "r353_diag.h"
static struct journal *volatile *const root=(void *)0x116fc8;
static W *const mutex=(void *)0x116fcc;
static W rd(W p) { return *(volatile W *)(uintptr_t)p; }
static void wr(W p,W x) { *(volatile W *)(uintptr_t)p=x; }
__attribute__((noinline)) void r340_copy(void *d,const void *s,W n) { uint8_t *a=d;const uint8_t *b=s;for(W i=0;i<n;i++)a[i]=b[i]; }
__attribute__((noinline)) void r340_zero(void *d,W n) { uint8_t *a=d;for(W i=0;i<n;i++)a[i]=0; }
#define copy r340_copy
#define clear r340_zero
__attribute__((noinline)) W r340_lock(void) {
    W ps;__asm__ volatile("mrs %0,cpsr\n\tcpsid i":"=r"(ps)::"memory");
    while(__atomic_exchange_n(mutex,1,__ATOMIC_ACQUIRE)){}
    return ps;
}
__attribute__((noinline)) void r340_unlock(W ps) {
    __atomic_store_n(mutex,0,__ATOMIC_RELEASE);
    if(!(ps&0x80))__asm__ volatile("cpsie i":::"memory");
}
#define lock r340_lock
#define unlock r340_unlock
static __attribute__((noinline)) void diag_touch(void) {
    volatile W *d=R346_DIAG,*fb=R346_FAIL_BUF;
    d[0]=R346_MAGIC_HI|(d[0]&0x000fffffu);
    W k=0;
    /* Keep 1 legacy repeat copy in d[12..23] (0x116ee4..0x116f13);
     * 0x116f14..0x116f23 is R351_STATE, 0x116f24..0x116f33 is R351_DIAG, 0x116f34..0x116f43 is R350_DIAG. */
    for(W i=12;i<20;i++){d[i]=d[k];if(++k==12u)k=0;}
    k=0;
    for(W i=24;i<68;i++){fb[i]=d[k];if(++k==12u)k=0;}
    if(!*R346_SUCC_STATE)*R346_SUCC_STATE=2u;
    __asm__ volatile("dmb sy":::"memory");
}
__attribute__((noinline)) void r341_inc(W idx_mode) {
    W idx=idx_mode>>2,mode=idx_mode&3u,v=R346_DIAG[idx];
    if(!mode)v++;
    else if(mode==1u)v=(v&0xffff0000u)|((v+1u)&0xffffu);
    else v=((((v>>16)+1u)&0xffffu)<<16)|(v&0xffffu);
    R346_DIAG[idx]=v;
    diag_touch();
}
__attribute__((noinline)) void r341_set(W idx,W val) {
    R346_DIAG[idx]=val;
    diag_touch();
}
__attribute__((noinline)) void r346_ex_inc(W idx_mode) {
    W ps=lock();
    W idx=idx_mode>>2,mode=idx_mode&3u,v=R346_EXTRA[idx];
    if(!mode)v++;
    else if(mode==1u)v=(v&0xffff0000u)|((v+1u)&0xffffu);
    else v=((((v>>16)+1u)&0xffffu)<<16)|(v&0xffffu);
    R346_EXTRA[idx]=v;
    unlock(ps);
}
__attribute__((noinline)) void r350_inc(W idx) {
    W ps=lock();
    R350_DIAG[idx]++;
    unlock(ps);
}
static __attribute__((noinline)) struct engine *engine(W child) {
    struct journal *t=*root;if(!t)return 0;
    for(W i=0;i<NENGINE;i++)if(t->engine[i].child==child)return &t->engine[i];
    return 0;
}
static __attribute__((noinline)) struct completion *binding(W job) {
    struct journal *t=*root;if(!t)return 0;
    for(W i=0;i<NRECORD;i++)if((t->record[i].flags&BOUND)&&t->record[i].job==job)return &t->record[i];
    return 0;
}
static W live(const struct frame_id *f) {
    struct identity id;
    for(W i=0;i<ID_COUNT;i++)if(r316_lookup(ID_POOL_FIRST+i*ID_POOL_STRIDE,0,0,&id)&&
        id.frame.pool_slot==f->pool_slot&&id.frame.lo==f->lo&&id.frame.hi==f->hi)return 1;
    return 0;
}
W r317_submit(W *context,W child,W core) {
    if(context[0]!=0x311ca110 || !context[2] || !native_target(context[2]))return native_schedule(child);
    struct identity id;
    if(core>1||!r316_lookup(context[2],0,0,&id)||!(id.core_mask&(1u<<core))||id.io_errors)return 1;
    if(!*root) {
        struct journal *t=native_malloc(sizeof(*t));if(!t)return 1;
        clear(t,sizeof(*t));W ps=lock();
        if(!*root){*root=t;t=0;}unlock(ps);if(t)native_free(t);
    }
    struct journal *t=*root;struct completion *r=0;W prev_lo=0,prev_hi=0;
    for(W i=0;i<NRECORD;i++) {
        struct completion *q=&t->record[i];
        W guard=lock(),flags=q->flags;struct frame_id frame=q->identity.frame;
        prev_lo=q->serial_lo;prev_hi=q->serial_hi;unlock(guard);
        if(!(flags&(BOUND|SUBMIT|DISPATCH))&&(!flags||!live(&frame))){r=q;break;}
    }
    W ps=lock();struct engine *e=engine(child);
    if(!e)for(W i=0;i<NENGINE;i++)if(!t->engine[i].child){e=&t->engine[i];e->child=child;break;}
    W job=rd(child+0x78+4*(rd(child+0x80)^1));
    struct owner *o=owner(context[2]);
    if(!o||!o->core[core].job||o->core[core].submitted||o->core[core].job!=job||stopped(child)||!r||!e||
       binding(job)||(r->flags&(BOUND|SUBMIT|DISPATCH))||r->serial_lo!=prev_lo||r->serial_hi!=prev_hi){
        unlock(ps);return 1;
    }
    for(W i=0;i<NRECORD;i++) {
        const struct completion *q=&t->record[i];
        if(q->flags&&q->core==core&&q->identity.frame.pool_slot==id.frame.pool_slot&&
           q->identity.frame.lo==id.frame.lo&&q->identity.frame.hi==id.frame.hi){unlock(ps);return 1;}
    }
    W lo=t->serial_lo+1,hi=t->serial_hi+!lo;
    if(!lo&&!hi){unlock(ps);return 1;}
    t->serial_lo=lo;t->serial_hi=hi;clear(r,sizeof(*r));
    r->flags=BOUND|SUBMIT;r->serial_lo=lo;r->serial_hi=hi;
    r->image=context[2];r->core=core;r->child=child;r->job=job;r->old_id=rd(job+0x1d8);
    copy(&r->identity,&id,sizeof(id));o->core[core].submitted=1;unlock(ps);
    W result=native_schedule(child);
    ps=lock();r->schedule_rc=result;r->flags&=~SUBMIT;
    if(result){r->flags|=FAULT|SCHEDULE_ERROR;}
    unlock(ps);return result;
}
W r317_get(W child,W param) {
    W ps=lock();W job=rd(child+0x78+4*rd(child+0x80));
    W out=(binding(job)||reserved(job))?0:original_get(child,param);unlock(ps);return out;
}
void r317_arm(W job) {
    W ps=lock();struct completion *r=binding(job);
    if(r){struct engine *e=engine(r->child);r->kick++;if(e){e->active=r;e->managed=1;}}
    else if(*root)for(W i=0;i<NENGINE;i++) {
        struct engine *e=&(*root)->engine[i];
        if(e->child&&(rd(e->child+0x78)==job||rd(e->child+0x7c)==job)){e->active=0;e->managed=0;}
    }
    unlock(ps);
}
W r317_start(W job,W hw) {
    W ps=lock();struct completion *r=binding(job);W blocked=r&&stopped_for(r->child,0);
    unlock(ps);if(blocked)return 1;
    r317_arm(job);return original_start(job,hw);
}
W r317_irq(W child) {
    W ps=lock();struct engine *e=engine(child);struct completion *r=e?e->active:0;
    W kick=r?r->kick:0,lo=r?r->serial_lo:0,hi=r?r->serial_hi:0;unlock(ps);
    W result=original_irq(child);
    if(result!=1)return result;
    if(!e){
        R346_EX_INCHI(11);
        return result;
    }
    ps=lock();
    if(!e->managed){
        W v=R346_EXTRA[11];
        R346_EXTRA[11]=((((v>>16)+1u)&0xffffu)<<16)|(v&0xffffu);
        unlock(ps);return result;
    }
    if(!r||(r->flags&STOPPED)||e->active!=r||r->kick!=kick||r->serial_lo!=lo||r->serial_hi!=hi||e->pending){
        (*root)->duplicates++;
        W v=R346_EXTRA[11];
        R346_EXTRA[11]=(v&0xffff0000u)|((v+1u)&0xffffu);
        result=0;
    } else {
        W raw0=rd(child+0xa4),raw1=rd(child+0xa8);
        W direct=(*(const volatile uint8_t *)(uintptr_t)(child+0x94))&0x10u;
        r->irq_kick=kick;
        r->irq_status[0]=direct?0u:raw0;
        r->irq_status[1]=raw1;
        e->pending=r;e->active=0;
        W c=r->core;
        W v=R346_EXTRA[10];
        if(c==0u)R346_EXTRA[10]=((((v>>16)+1u)&0xffffu)<<16)|(v&0xffffu);
        else if(c==1u)R346_EXTRA[10]=(v&0xffff0000u)|((v+1u)&0xffffu);
    }
    unlock(ps);return result;
}
W r317_dispatch(W child) {
    W ps=lock();struct engine *e=engine(child);
    if(!e||(!e->managed&&!e->pending)){unlock(ps);return native_complete(child);}
    struct completion *r=e->pending;e->pending=0;
    if(!r||!(r->flags&BOUND)||(r->flags&STOPPED)||r->old_id!=rd(r->job+0x1d8)||
        rd(child+0x78+4*rd(child+0x88))!=r->job||r->irq_kick<=r->handled_kick){
        (*root)->stale++;
        if(r&&(r->flags&BOUND)) {
            W err_bit=0;
            if(r->old_id!=rd(r->job+0x1d8))err_bit=IDENTITY_ERROR;
            else if(rd(child+0x78+4*rd(child+0x88))!=r->job)err_bit=HANDOFF_ERROR;
            r->flags=(r->flags&~(BOUND|SUBMIT|DISPATCH))|FAULT|err_bit;
            *(volatile uint8_t *)(uintptr_t)(r->image+0x11f6)=1;
            W vf=R346_EXTRA[16];
            if(r->core==0u)R346_EXTRA[16]=((((vf>>16)+1u)&0xffffu)<<16)|(vf&0xffffu);
            else if(r->core==1u)R346_EXTRA[16]=(vf&0xffff0000u)|((vf+1u)&0xffffu);
            struct owner *o=owner(r->image);if(o)clear(&o->core[r->core],sizeof(o->core[0]));
            if(e->active==r)e->active=0;
        }
        if(!e->active)e->managed=0;
        W run=0;
        if(!r) {
            W cur=rd(child+0x78+4*rd(child+0x88));
            W st=cur?rd(cur+0x1e0):0;
            run=cur&&!binding(cur)&&(st==4u||st==5u);
        }
        unlock(ps);return run?native_complete(child):0;
    }
    r->handled_kick=r->irq_kick;r->flags|=DISPATCH;e->dispatch=r;
    if((r->irq_status[0]|r->irq_status[1])&0xe){
        r->flags=(r->flags&~DRAINING)|FAULT;
        *(volatile uint8_t *)(uintptr_t)(r->image+0x11f6)=1;
    }
    copy(e->status,r->irq_status,sizeof(e->status));unlock(ps);
    W result=native_complete(child);
    ps=lock();r->flags&=~DISPATCH;e->dispatch=0;if(!e->active&&!e->pending)e->managed=0;unlock(ps);return result;
}
W r317_renew(W manager,W job,W status) {
    W ps=lock();struct completion *r=binding(job);
    if(r){
        r->status=status;
        struct engine *e=engine(r->child);
        if(!e||e->dispatch!=r||!(r->flags&DISPATCH))r->flags|=HANDOFF_ERROR|FAULT;
        if(rd(job+0x1d8)!=r->old_id)r->flags|=IDENTITY_ERROR|FAULT;
    }
    unlock(ps);
    W result=native_renew(manager,job);
    ps=lock();if(r)r->new_id=rd(job+0x1d8);unlock(ps);return result;
}
void r317_finish(W child,W job,W cursor) {
    W ps=lock();wr(child+0x88,cursor);
    struct completion *r=binding(job);struct engine *e=engine(child);
    W done_ok=0;
    if(r) {
        W hmask=(!e||e->dispatch!=r)?1u:0u;
        if(rd(job+0x1d0))hmask|=2u;
        if(rd(job+0x1e0))hmask|=4u;
        if(r->old_id==r->new_id)hmask|=8u;
        if(rd(job+0x1d8)!=r->new_id)hmask|=16u;
        struct owner *o=owner(r->image);
        if((r->flags&(STOPPED|IDENTITY_ERROR|HANDOFF_ERROR))||((r->flags&(FAULT|DRAINING))==FAULT)||hmask){
            r->flags=(r->flags&~(BOUND|SUBMIT|DISPATCH))|FAULT|(hmask?HANDOFF_ERROR:0u);
            *(volatile uint8_t *)(uintptr_t)(r->image+0x11f6)=1;
            W vf=R346_EXTRA[16];
            if(r->core==0u)R346_EXTRA[16]=((((vf>>16)+1u)&0xffffu)<<16)|(vf&0xffffu);
            else if(r->core==1u)R346_EXTRA[16]=(vf&0xffff0000u)|((vf+1u)&0xffffu);
        } else if(r->status) {
            r->flags=(r->flags&~(BOUND|SUBMIT|DISPATCH))|DONE|FAULT|CANCELLED;
            *(volatile uint8_t *)(uintptr_t)(r->image+0x11f6)=1;
            W vf=R346_EXTRA[16];
            if(r->core==0u)R346_EXTRA[16]=((((vf>>16)+1u)&0xffffu)<<16)|(vf&0xffffu);
            else if(r->core==1u)R346_EXTRA[16]=(vf&0xffff0000u)|((vf+1u)&0xffffu);
            if(o)o->flags|=FAILED;
        } else {
            r->flags=(r->flags&~BOUND)|DONE;
            done_ok=1;
            W vd=R346_EXTRA[15];
            if(r->core==0u)R346_EXTRA[15]=((((vd>>16)+1u)&0xffffu)<<16)|(vd&0xffffu);
            else if(r->core==1u)R346_EXTRA[15]=(vd&0xffff0000u)|((vd+1u)&0xffffu);
        }
        if(o)clear(&o->core[r->core],sizeof(o->core[0]));
        if(e){if(e->active==r)e->active=0;if(!e->active)e->managed=0;}
    }
    unlock(ps);
    if(done_ok)R346_INCHI(2);
}
W r317_status(W child,W which) {
    W ps=lock();struct engine *e=engine(child);
    W value=e&&e->dispatch?e->status[which]:rd(child+0xa4+4*which);
    unlock(ps);return value;
}
W r317_result(W lo,W hi,struct completion *out) {
    W ps=lock(),ok=0;struct journal *t=*root;
    if(t&&out)for(W i=0;i<NRECORD;i++) {
        struct completion *r=&t->record[i];
        if(r->serial_lo==lo&&r->serial_hi==hi&&r->flags==DONE) {copy(out,r,sizeof(*out));ok=1;break;}
    }
    unlock(ps);return ok;
}
#include "r353_owner.c"
