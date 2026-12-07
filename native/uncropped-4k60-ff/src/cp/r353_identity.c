/* R351 frame identity, ImageParam +0x11f6 slot recovery & SRC1 per-core binding (6.86). */
#include "identity.h"
#define LOAD(p) __atomic_load_n((p),__ATOMIC_ACQUIRE)
#define STORE(p,v) __atomic_store_n((p),(v),__ATOMIC_RELEASE)
static struct identity_table *volatile *const root=(void *)0x116fc4;
static W rd(W p) { return *(const volatile W *)(uintptr_t)p; }
static W half(W p) { return *(const volatile uint16_t *)(uintptr_t)p; }
static void clear(void *p,W n) { W *q=p;for(W i=0;i<n/4;i++)q[i]=0; }
static void copy(void *p,const void *s,W n) { W *d=p;const W *q=s;for(W i=0;i<n/4;i++)d[i]=q[i]; }
static W slot(W image) {
    W delta=image-ID_POOL_FIRST;
    if(image<ID_POOL_FIRST || delta>=ID_COUNT*ID_POOL_STRIDE || delta%ID_POOL_STRIDE)return ID_COUNT;
    return delta/ID_POOL_STRIDE;
}
static struct identity *record(W image) {
    W i=slot(image);struct identity_table *t=LOAD(root);
    return i<ID_COUNT && t?&t->image[i]:0;
}
static W lock(void) { return native_context()==1?native_wait(0x24):native_wait_alt(0x24); }
static void unlock(void) { if(native_context()==1)native_signal(0x24);else native_signal_alt(0x24); }
static void begin(struct identity *r) { STORE(&r->sequence,r->sequence+1);__sync_synchronize(); }
static void end(struct identity *r) { STORE(&r->sequence,r->sequence+1); }
static W ensure(void) {
    if(LOAD(root))return 1;
    struct identity_table *t=native_malloc(sizeof(*t));
    if(!t)return 0;
    clear(t,sizeof(*t));struct identity_table *expected=0;
    if(!__atomic_compare_exchange_n(root,&expected,t,0,__ATOMIC_RELEASE,__ATOMIC_ACQUIRE))native_free(t);
    return 1;
}
static W is_clone(const W *creator) {
    return creator[0]==0xa1ee45u && creator[1]==0 && creator[2]==0xa1cfe9u && creator[3]==0;
}
W r316_create(const W *creator,const W *cleanup,W source) {
    if(!ensure())return 0;
    W clone=is_clone(creator);
    struct identity saved;
    if(clone) {
        if(lock())return 0;
        W valid=r316_lookup(source,0,0,&saved);unlock();
        if(!valid)return 0;
    }
    W original[5];copy(original,creator,sizeof(original));
    W proxy[5]={(W)(uintptr_t)r316_creator,0,1,(W)(uintptr_t)original,
        clone?(W)(uintptr_t)&saved:0};
    return native_create(proxy,cleanup,source);
}
void r316_birth(const W *proxy,W image,W source) {
    struct identity *r=record(image);
    if(!r)return;
    W lo=r->instance_lo+1,hi=r->instance_hi+!lo;
    begin(r);clear(&r->state,sizeof(*r)-sizeof(W));
    r->instance_lo=lo;r->instance_hi=hi;
    r->frame=(struct frame_id){slot(image)+1,lo,hi};
    if(proxy[4]) {
        const struct identity *parent=(const void *)(uintptr_t)proxy[4];
        r->frame=parent->frame;
        r->source_image=source;r->source_instance_lo=parent->instance_lo;
        r->source_instance_hi=parent->instance_hi;
        copy(r->core,parent->core,sizeof(r->core));
        r->core_mask=parent->core_mask;r->io_errors=parent->io_errors;
        *(volatile uint8_t *)(uintptr_t)(image+0x11f6u)=
            source?*(const volatile uint8_t *)(uintptr_t)(source+0x11f6u):0u;
    } else {
        *(volatile uint8_t *)(uintptr_t)(image+0x11f6u)=0u;
    }
    r->state=(lo||hi)?ID_LIVE:ID_HELD;
    end(r);
}
static W valid_segs(W mh) {
    W n=half(mh+4);
    return n>=1 && n<=4;
}
static W same_mh(W mh,const struct io_id *io) {
    return rd(mh)==io->handle && valid_segs(mh) && rd(mh+8)==io->unit &&
        rd(mh+16)==io->base_lo && rd(mh+20)==io->base_hi &&
        rd(mh+24)==io->bytes_lo;
}
void r316_created(const W *proxy,W image) {
    if(!proxy[4])return;
    struct identity *r=record(image);if(!r)return;
    begin(r);
    for(W c=0;c<2;c++)for(W j=0;j<2;j++) {
        struct io_id *io=j?&r->core[c].output:&r->core[c].input;
        if(io->kind!=IO_MEMORY)continue;
        W mh=image+(io->mh_address-r->source_image);
        if(same_mh(mh,io))io->mh_address=mh;
        else {io->kind=IO_UNRESOLVED;io->mh_address=0;r->io_errors|=1u<<(c+1);}
    }
    end(r);
}
static struct io_id match(W image,W prefix) {
    struct io_id result={.kind=IO_UNRESOLVED};
    static const uint16_t offsets[]={0x20,0x70,0xc0,0x110,0x180,0x1f0,0x260,0x2d0,0x3d0};
    W count=rd(prefix),matches=0;
    result.base_lo=rd(prefix+8);result.base_hi=rd(prefix+12);
    result.bytes_lo=rd(prefix+16);result.bytes_hi=0;
    if(count!=1)return result;
    for(W i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++) {
        W mh=image+offsets[i];
        if(rd(mh)==0xffffffffu || !valid_segs(mh))continue;
        if(rd(mh+16)!=result.base_lo || rd(mh+20)!=result.base_hi ||
           rd(mh+24)!=result.bytes_lo)continue;
        result.mh_address=mh;result.handle=rd(mh);result.unit=rd(mh+8);matches++;
    }
    if(matches==1)result.kind=IO_MEMORY;
    else { result.mh_address=0;result.handle=0xffffffffu;result.unit=0; }
    return result;
}
void r316_bind(W image,W descriptor,W core,W vfx) {
    struct identity *r=record(image);
    if(!r || core>1 || vfx!=image+0xc10 || !native_target(image))return;
    if(rd(descriptor+0xc0)!=(3840u|(2160u<<16)))return;
    if(lock())return;
    if(r->state==ID_LIVE) {
        struct core_id *c=&r->core[core];begin(r);clear(c,sizeof(*c));
        c->descriptor=descriptor;c->source_mode=rd(descriptor+0x6c);c->port=rd(descriptor+0x70);
        if(c->source_mode==2) {
            c->input.kind=IO_DIRECT_LINK;c->input.handle=0xffffffffu;
        } else if(c->source_mode==0)c->input=match(image,descriptor);
        else c->input.kind=IO_UNRESOLVED;
        c->output=match(image,descriptor+0x78);
        r->core_mask|=1u<<core;
        if(c->input.kind==IO_UNRESOLVED || c->output.kind!=IO_MEMORY)r->io_errors|=1u<<(core+1);
        end(r);
    }
    unlock();
}
W r316_pool(W image) {
    W recycle=native_can_recycle(image);
    struct identity *r=record(image);
    if(r && !lock()) { begin(r);r->state=recycle?ID_FREE:ID_HELD;end(r);unlock(); }
    return recycle;
}
W r316_lookup(W image,W lo,W hi,struct identity *out) {
    struct identity *r=record(image);if(!r || !out)return 0;
    W seq=LOAD(&r->sequence);
    if(seq&1)return 0;
    copy(out,r,sizeof(*out));__sync_synchronize();
    if(seq!=LOAD(&r->sequence) || out->state!=ID_LIVE || !rd(image+4))return 0;
    return (!lo&&!hi) || (out->instance_lo==lo && out->instance_hi==hi);
}
