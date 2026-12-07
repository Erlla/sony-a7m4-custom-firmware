/* Included in r351_irq.c: Full dual-core SRC1 StartMulti ownership & non-leaking pump (6.86). */
extern W r338_hold_owns(W,const struct io_id *);
extern W r338_count_holds(W);
extern W r338_release_hold(W);
extern W r342_valid_mh_off(W);
static struct owner *owner(W image) {
    if(!*owners)return 0;
    for(W i=0;i<ID_COUNT;i++) {
        struct owner *o=&(*owners)->frame[i];
        if(o->flags&&o->image==image)return o;
    }
    return 0;
}
W r320_image_active_locked(W image) {
    if(owner(image))return 1;
    if(*root)for(W i=0;i<NRECORD;i++) {
        const struct completion *r=&(*root)->record[i];
        if(r->image==image&&(r->flags&(BOUND|SUBMIT|DISPATCH)))return 1;
    }
    return 0;
}
W r320_frame_active_locked(const struct frame_id *f) {
    if(!f||!f->pool_slot)return 0;
    if(*owners)for(W i=0;i<ID_COUNT;i++) {
        const struct owner *o=&(*owners)->frame[i];
        struct identity oid;
        if(o->flags&&r316_lookup(o->image,o->instance_lo,o->instance_hi,&oid)&&
           oid.frame.pool_slot==f->pool_slot&&oid.frame.lo==f->lo&&oid.frame.hi==f->hi)return 1;
    }
    if(*root)for(W i=0;i<NRECORD;i++) {
        const struct completion *r=&(*root)->record[i];
        if((r->flags&(BOUND|SUBMIT|DISPATCH))&&
           r->identity.frame.pool_slot==f->pool_slot&&r->identity.frame.lo==f->lo&&r->identity.frame.hi==f->hi)return 1;
    }
    return 0;
}
static W reserved(W job) {
    if(*owners)for(W i=0;i<ID_COUNT;i++)for(W c=0;c<2;c++) {
        struct owner *o=&(*owners)->frame[i];
        if(o->flags&&o->core[c].job==job)return 1;
    }
    return 0;
}
static W stopped_for(W child,W admission) {
    if(*root)for(W i=0;i<NRECORD;i++) {
        struct completion *r=&(*root)->record[i];
        if(r->child==child&&((r->flags&STOPPED)||(admission&&(r->flags&(BOUND|DRAINING))==(BOUND|DRAINING))))return 1;
    }
    return 0;
}
static W stopped(W child) { return stopped_for(child,1); }
static W owned_io(W image,const struct io_id *io) {
    if(io->kind==IO_DIRECT_LINK||io->kind==IO_NONE)return 1;
    if(io->kind!=IO_MEMORY||io->mh_address<image||!r342_valid_mh_off(io->mh_address-image))return 0;
    return rd(io->mh_address)==io->handle &&
           (*(volatile uint8_t *)(uintptr_t)(io->mh_address+6)!=0 ||
            r324_delivery_owns(image,io) ||
            r338_hold_owns(image,io));
}
static void record_refusal(W *c,W code,W image,const struct identity *id) {
    W segs=(*(const volatile uint16_t *)(uintptr_t)(image+0x1f4))&0xfu;
    W own=(*(const volatile uint8_t *)(uintptr_t)(image+0x1f6))&0xfu;
    W cm=id?(id->core_mask&0xfu):0;
    W err=id?(id->io_errors&0xfu):0;
    W st=id?(id->state&0xfu):0;
    W has_h=r338_count_holds(image)?1u:0u;
    W w15=(code&0xfu)|(cm<<4)|(err<<8)|(segs<<12)|(own<<16)|(st<<20)|(has_h<<29);
    c[15]=w15;
    R346_INCLO(1);
    r341_set(4,w15);
    if(code!=7){
        (void)r324_cancel_delivery(image);
        (void)r338_release_hold(image);
    }
}
void r320_begin(W *c,W image,W handle,W caller) {
    native_begin(c,image,handle,caller);
    if(c[0]!=0x311ca110)return;
    W token=c[1];c[1]=0;struct identity id;
    if(!r316_lookup(image,0,0,&id)){
        r341_set(11,((image&0xffffu)<<16));
        record_refusal(c,1,image,0);return;
    }
    W in_ok=0,out_ok=0;
    for(W i=0;i<2;i++) {
        if(owned_io(image,&id.core[i].input))in_ok|=1u<<i;
        if(owned_io(image,&id.core[i].output))out_ok|=1u<<i;
    }
    r341_set(11,((image&0xffffu)<<16)|((id.core_mask&0xfu)<<12)|((id.source_image?1u:0u)<<8)|((in_ok&0xfu)<<4)|(out_ok&0xfu));
    if(id.io_errors){record_refusal(c,2,image,&id);return;}
    if(id.core_mask!=3){record_refusal(c,3,image,&id);return;}
    if(in_ok!=3u){record_refusal(c,4,image,&id);return;}
    if(out_ok!=3u){record_refusal(c,5,image,&id);return;}
    W d0=id.core[0].descriptor,d1=id.core[1].descriptor;
    if(d0>=0x100000u&&d1>=0x100000u){
        W h0=(*(const volatile uint16_t *)(uintptr_t)(d0+0x52u)&0x7fffu)|
             (*(const volatile uint16_t *)(uintptr_t)(d0+0x4eu)?0x8000u:0u);
        W h1=(*(const volatile uint16_t *)(uintptr_t)(d1+0x52u)&0x7fffu)|
             (*(const volatile uint16_t *)(uintptr_t)(d1+0x4eu)?0x8000u:0u);
        R346_EXTRA[26]=(h0<<16)|h1;
    }
    if(!*owners) {
        struct owners *t=native_malloc(sizeof(*t));if(!t){record_refusal(c,6,image,&id);return;}
        clear(t,sizeof(*t));W ps=lock();if(!*owners){*owners=t;t=0;}unlock(ps);if(t)native_free(t);
    }
    W ps=lock();struct owner *o=owner(image);
    if(o){unlock(ps);record_refusal(c,7,image,&id);return;}
    for(W i=0;i<ID_COUNT;i++)if(!(*owners)->frame[i].flags){o=&(*owners)->frame[i];break;}
    if(!o){unlock(ps);record_refusal(c,8,image,&id);return;}
    clear(o,sizeof(*o));o->flags=HELD|PRODUCING;o->image=image;
    o->instance_lo=id.instance_lo;o->instance_hi=id.instance_hi;o->token=token;
    unlock(ps);
    R346_INCHI(1);
    native_addref(image);c[1]=token;
}
W r320_get(W *c,W child,W param,W core) {
    if(c[0]!=0x311ca110)return r317_get(child,param);
    native_lock(0x100aa5c,0x30);
    W ps=lock(),out=0;struct owner *o=owner(c[2]);
    W cursor=rd(child+0x80),job=rd(child+0x78+4*cursor);
    if(o&&o->token==c[1]&&core<2&&job&&!rd(job+0x1e0)&&!binding(job)&&!reserved(job)&&!stopped(child)) {
        struct reservation *s=&o->core[core];
        s->child=child;s->job=job;s->param=rd(job+0x1d0);s->state=0;s->cursor=cursor;
        out=original_get(child,param);if(!out)clear(s,sizeof(*s));
    }
    unlock(ps);native_unlock(0x100aa5c,0x30);return out;
}
W r320_rollback(W *c,W child,W core) {
    if(c[0]!=0x311ca110)return native_rollback(child);
    native_lock(0x100aa5c,0x30);W ps=lock();struct owner *o=owner(c[2]);
    if(o&&o->token==c[1]&&core<2) {
        struct reservation *s=&o->core[core];
        if(s->job&&s->child==child&&!s->submitted) {
            wr(s->job+0x1d0,s->param);wr(s->job+0x1e0,s->state);wr(child+0x80,s->cursor);
            clear(s,sizeof(*s));
        }
    }
    unlock(ps);native_unlock(0x100aa5c,0x30);return child;
}
static void cancel_queued(struct owner *o) {
    if(!*root)return;
    for(W i=0;i<NRECORD;i++) {
        W ps=lock();struct completion *r=&(*root)->record[i];
        if(r->image!=o->image||!(r->flags&BOUND)||(r->flags&(SUBMIT|DISPATCH|STOPPED))||r->kick||
            rd(r->job+0x1e0)!=3||rd(r->child+0x78+4*(rd(r->child+0x80)^1))!=r->job){unlock(ps);continue;}
        W child=r->child,job=r->job;unlock(ps);
        native_cancel(child,job);
        ps=lock();r->flags=(r->flags&~BOUND)|DONE|FAULT|CANCELLED;
        clear(&o->core[r->core],sizeof(o->core[0]));unlock(ps);
    }
}
void r320_end(W *c,W rc) {
    native_end(c,rc);if(c[0]!=0x311ca110||!c[1])return;
    native_lock(0x100aa5c,0x30);W ps=lock();struct owner *o=owner(c[2]);
    if(o&&rc) {
        o->flags|=FAILED;*(volatile uint8_t *)(uintptr_t)(o->image+0x11f6)=1;
    }
    unlock(ps);if(o&&rc)cancel_queued(o);
    native_unlock(0x100aa5c,0x30);
    ps=lock();if(o)o->flags&=~PRODUCING;unlock(ps);r320_pump();
}
void r320_pump(void) {
    if(!*owners)return;
    for(W i=0;i<ID_COUNT;i++) {
        W ps=lock();struct owner *o=&(*owners)->frame[i];
        if(!(o->flags&HELD)||(o->flags&(PRODUCING|RELEASING|RELEASE_UNKNOWN|RECOVERING))){unlock(ps);continue;}
        W safe=1;
        if(*root)for(W j=0;j<NRECORD;j++) {
            struct completion *r=&(*root)->record[j];
            if(r->image!=o->image)continue;
            if((r->flags&~(DONE|FAULT|SCHEDULE_ERROR|CANCELLED|DRAINING))||!(r->flags&DONE)||
               ((r->flags&FAULT)&&!(r->flags&(SCHEDULE_ERROR|CANCELLED|DRAINING)))||
               (!(r->flags&CANCELLED)&&r->status))safe=0;
        }
        for(W c=0;c<2;c++)if(o->core[c].job&&!o->core[c].submitted)safe=0;
        if(!safe){unlock(ps);continue;}
        o->flags|=RELEASING;W image=o->image,was_failed=o->flags&FAILED;unlock(ps);
        if(was_failed&&!r324_cancel_delivery(image)) {
            ps=lock();o->flags=RELEASE_UNKNOWN;unlock(ps);continue;
        }
        if(!r338_release_hold(image)) {
            ps=lock();o->flags=RELEASE_UNKNOWN;unlock(ps);continue;
        }
        original_release(image);
        ps=lock();clear(o,sizeof(*o));unlock(ps);
        R346_INCLO(2);
    }
}
W r320_unlock(W manager,W number) {
    W rc=native_unlock(manager,number);r320_pump();return rc;
}
void r320_release(W image) {
    W ps=lock();struct owner *o=owner(image);W failed=o&&*(volatile uint8_t *)(uintptr_t)(image+0x11f6);
    if(failed)o->flags|=FAILED;unlock(ps);
    original_release(image);
    W nholds=r338_count_holds(image);
    if(nholds&&rd(image+4)==nholds) {
        ps=lock();W active=r320_image_active_locked(image);unlock(ps);
        if(!active)(void)r338_release_hold(image);
    }
}
static void quarantine(W child) { (void)child; }
W r320_stop(W child) {
    quarantine(child);
    R346_INCHI(9);
    W ps=lock();
    struct engine *e=engine(child);
    if(e){e->active=0;e->pending=0;e->dispatch=0;e->managed=0;}
    unlock(ps);
    W rc=original_stop(child);
    W had_bound=0;
    ps=lock();
    if(*root)for(W i=0;i<NRECORD;i++) {
        struct completion *r=&(*root)->record[i];
        if(r->child==child&&(r->flags&BOUND)) {
            had_bound=1;
            r->flags=(r->flags&~(BOUND|SUBMIT|DISPATCH))|DONE|FAULT|CANCELLED;
            *(volatile uint8_t *)(uintptr_t)(r->image+0x11f6)=1;
            struct owner *o=owner(r->image);
            if(o){o->flags|=FAILED;clear(&o->core[r->core],sizeof(o->core[0]));}
        }
    }
    unlock(ps);
    if(had_bound){R346_INCLO(9);r320_pump();}
    return rc;
}
void r320_failed(W image,W result) {
    if(result!=5)return;
    W ps=lock();struct owner *o=owner(image);
    W recover=o&&!(o->flags&(PRODUCING|FAILED|RELEASING|RELEASE_UNKNOWN|RECOVERING));
    if(recover)o->flags|=FAILED|RECOVERING;
    unlock(ps);if(!recover){if(!o)r324_completed_failure(image);return;}
    native_lock(0x100aa5c,0x30);
    ps=lock();
    if(*root)for(W i=0;i<NRECORD;i++) {
        struct completion *r=&(*root)->record[i];
        if(r->image==image&&(r->flags&BOUND)&&r->kick)r->flags|=DRAINING|FAULT;
    }
    *(volatile uint8_t *)(uintptr_t)(image+0x11f6)=1;
    unlock(ps);cancel_queued(o);
    native_unlock(0x100aa5c,0x30);
    ps=lock();o->flags&=~RECOVERING;unlock(ps);r320_pump();
}
