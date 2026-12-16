/* R344 + Slow-Shutter Fix AV identity & return module (6.05):
 * 1. Preserves R344 LIRO kernel CPU-lock (sns_ctx / sns_loc / loc_cpu / unl_cpu via
 *    *(0xffffffc001000020) + 0x2d8/0x2e0/0x2b8/0x2c0) around &state.lock and
 *    ao_identity_for_owner().
 * 2. Preserves R328/R329 private Free23 / quarantine invariants and R344 native SSYC
 *    multi-clip closure.
 * 3. Fixes 6.04 slow-shutter (SS=1/30, uc_exposureTime>=2, GOP M=4) recording freeze &
 *    CP DMM Pool 0x7 (0x2d9/0x640) permanent exhaustion:
 *    - In legacy SSYC mode (identity_state == 0), r322_input() now sets s->input = 1
 *      so in-flight encoding slots are never mistaken for un-encoded Free2b drops.
 *    - In r329_return(), free_img returns (handles == s->frame + 12) do not run the
 *      un-encoded Free2b fallback loop, and Free2b returns mark at most one matching
 *      !s->input slot (break) so repeated DMM handles (image_A + image_B twins) never
 *      prematurely mark an in-flight twin slot as consumed == 2.
 *    - In r322_alloc(), prefer an unused (!frame) sidecar slot before reusing any
 *      consumed == 2 entry so distinct pool indices 0..39 never steal an in-flight slot.
 */
#include <stdint.h>
#include <stddef.h>
typedef uint32_t W;
typedef uint64_t Q;
#define NSLOT 160
#define NMAP 132
#define MAGIC 0x52332202u
#define LEGACY 0x52332200u
struct tag { Q generation, out; W index, handle, magic, reserved; W transfer[2],frame[3],instance[2],channel; };
struct slot { Q frame; struct tag tag,input_tag; Q picture; W consumed,input,identity_state; W cp_details[9]; W request[26]; Q native_request,encoder_owner; W submitted; };
struct map { Q node, param; W pic, field; struct tag tag; };
struct observation { Q sequence, generation; W event,index,handle,detail; };
struct confirmation { Q sequence;struct tag tag;W request[26]; };
struct state {
    Q serial, sequence;
    W lock, exhausted, dropped, trace_lost,consuming,submitting;
    Q accepted[4];
    W accepted_request[4][26],quarantined[4],restart_required;
    struct slot slots[NSLOT];
    struct map maps[NMAP];
    struct map selected[NMAP];
    struct observation trace[256];
    struct confirmation confirmed[4];
    Q ack_sent[4];W ack_busy[4],ack_request[26];
    uint8_t used_pic[4][8192];W protected_channel[4];
    struct confirmation fault;
};
static struct state state;
_Static_assert(sizeof(struct tag)==64,"FMC extension ABI");
extern W native_alloc(Q,Q *);
extern Q native_map(Q,const W *);
extern Q native_lookup(Q,W,W);
extern W native_send(W,const void *,W);
extern void native_consume(Q,W);
extern W native_input(Q,const void *);
extern W native_select(Q,Q,const void *,W,W);
extern W native_parse(Q,Q);
extern Q native_owner(Q,W);
extern W ao_identity_for_owner(Q,W *);
extern W native_encode(Q,W,Q);
extern W native_send_from(W,W,const void *,W);
extern W native_async_return(const W *,W,W,W,W);
extern W r329_sync_return(const W *,W,W);

static __attribute__((noinline)) W cpu_lock(void) {
    uintptr_t ktbl=*(const volatile uintptr_t *)(uintptr_t)0xffffffc001000020ULL;
    if(!ktbl)return 0;
    W (*sns_ctx)(void)=(W (*)(void))(*(const volatile uintptr_t *)(ktbl+0x2d8));
    W (*sns_loc)(void)=(W (*)(void))(*(const volatile uintptr_t *)(ktbl+0x2e0));
    W (*loc_cpu)(void)=(W (*)(void))(*(const volatile uintptr_t *)(ktbl+0x2b8));
    W (*unl_cpu)(void)=(W (*)(void))(*(const volatile uintptr_t *)(ktbl+0x2c0));
    if(sns_ctx&&sns_loc&&loc_cpu&&unl_cpu&&!sns_ctx()&&!sns_loc()) {
        if(!loc_cpu())return 1;
    }
    return 0;
}
static __attribute__((noinline)) void cpu_unlock(W did_loc) {
    if(!did_loc)return;
    uintptr_t ktbl=*(const volatile uintptr_t *)(uintptr_t)0xffffffc001000020ULL;
    W (*unl_cpu)(void)=ktbl?(W (*)(void))(*(const volatile uintptr_t *)(ktbl+0x2c0)):0;
    if(unl_cpu)(void)unl_cpu();
}
static __attribute__((noinline)) W enter(void) {
    W did_loc=cpu_lock();
    while(__atomic_exchange_n(&state.lock,1,__ATOMIC_ACQUIRE)){}
    return did_loc;
}
static __attribute__((noinline)) void leave(W did_loc) {
    __atomic_store_n(&state.lock,0,__ATOMIC_RELEASE);
    cpu_unlock(did_loc);
}

static void event(W kind,const struct tag *t,W detail) {
    Q n=++state.sequence;
    if(n>256)state.trace_lost++;
    state.trace[(n-1)%256]=(struct observation){n,t?t->generation:0,kind,t?t->index:0,t?t->handle:0,detail};
}
static struct slot *slot(Q out,W index) {
    for(W i=0;i<NSLOT;i++)if(state.slots[i].tag.out==out&&state.slots[i].tag.index==index)return &state.slots[i];
    return 0;
}
static W same(const struct tag *a,const struct tag *b) {
    if(a->magic!=MAGIC||b->magic!=MAGIC||a->reserved||b->reserved)return 0;
    const uint8_t *x=(const uint8_t *)a,*y=(const uint8_t *)b;
    for(W i=0;i<sizeof(*a);i++)if(x[i]!=y[i])return 0;
    return 1;
}
static W same_request(const W *a,const W *b){for(W i=0;i<26;i++)if(a[i]!=b[i])return 0;return 1;}
/* all_indices: 0 = matching (out, index) LEGACY only; 1 = all matching out non-MAGIC + magic==0;
 * 2 = global non-private flush (all non-MAGIC entries across all outs/params). */
static void clear_legacy_maps(Q out,W index,W all_indices) {
    for(W i=0;i<NMAP;i++){
        if(state.maps[i].node&&state.maps[i].tag.magic!=MAGIC){
            W m0=(state.maps[i].tag.magic==0);
            if(all_indices==2||(all_indices==1&&(m0||state.maps[i].tag.out==out))||
               (!all_indices&&state.maps[i].tag.magic==LEGACY&&state.maps[i].tag.out==out&&state.maps[i].tag.index==index))
                state.maps[i]=(struct map){0};
        }
        if(state.selected[i].node&&state.selected[i].tag.magic!=MAGIC){
            W m0=(state.selected[i].tag.magic==0);
            if(all_indices==2||(all_indices==1&&(m0||state.selected[i].tag.out==out))||
               (!all_indices&&state.selected[i].tag.magic==LEGACY&&state.selected[i].tag.out==out&&state.selected[i].tag.index==index))
                state.selected[i]=(struct map){0};
        }
    }
}
/* Called under the sidecar lock. A fault has no release authority. */
static void fault(W channel,W reason) {
    state.restart_required=1;
    if(channel<4)state.quarantined[channel]=1;
    if(!state.fault.sequence){
        struct slot *best=0;
        for(W i=0;i<NSLOT;i++)if(state.slots[i].identity_state==1&&state.slots[i].tag.channel==0&&
            (!best||state.slots[i].tag.generation>best->tag.generation))best=&state.slots[i];
        if(best){state.fault.tag=best->tag;for(W i=0;i<26;i++)state.fault.request[i]=best->request[i];}
        else state.fault=state.confirmed[0];
        if(state.fault.tag.magic==MAGIC){event(16,&state.fault.tag,reason);state.fault.sequence=state.sequence;state.fault.tag.reserved=1;}
    }
}
static W reusable(const struct slot *s) {
    if(!s->frame)return 1;
    if(s->consumed!=2)return 0;
    for(W i=0;i<NMAP;i++)if((state.maps[i].node&&same(&state.maps[i].tag,&s->tag))||
        (state.selected[i].node&&same(&state.selected[i].tag,&s->tag)))return 0;
    return 1;
}
static void confirm(struct slot *s) {
    if(s->identity_state!=1||s->submitted!=2||s->consumed!=2||s->tag.channel>=4)return;
    struct confirmation *c=&state.confirmed[s->tag.channel];
    if(c->sequence&&same_request(c->request,s->request)&&
       (((Q)c->tag.transfer[1]<<32)|c->tag.transfer[0])>=(((Q)s->tag.transfer[1]<<32)|s->tag.transfer[0]))return;
    c->tag=s->tag;for(W i=0;i<26;i++)c->request[i]=s->request[i];
    event(12,&s->tag,0);c->sequence=state.sequence;
}
static void flush_ack(void) {
    struct { uint16_t group,opcode,bytes,reserved;struct confirmation value; } wire={0x2003,0x7f03,184,0,{0}};
    W l=enter();
    struct confirmation *next=state.restart_required?&state.fault:&state.confirmed[0];
    W ready=!state.ack_busy[0]&&next->sequence&&next->sequence!=state.ack_sent[0];
    if(ready){wire.value=*next;state.ack_busy[0]=1;}
    leave(l);if(!ready)return;
    W rc=native_send_from(0x805700f9,0x80550122,&wire,sizeof(wire));
    l=enter();state.ack_busy[0]=0;
    if(!rc){state.ack_sent[0]=wire.value.sequence;for(W i=0;i<26;i++)state.ack_request[i]=wire.value.request[i];}
    event(15,&wire.value.tag,rc);leave(l);
}
static int identity(Q flow,W result[50]) {
    Q base=*(const Q *)(uintptr_t)(flow+0x30);W offset=*(const W *)(uintptr_t)(flow+0x38),capacity=*(const W *)(uintptr_t)(flow+0x3c);
    if(!base||offset>capacity||capacity-offset<32||base+offset<base)return -1;
    const uint8_t *p=(const uint8_t *)(uintptr_t)(base+offset);capacity-=offset;
    const W *header=(const W *)p;if(header[0]!=0x43595353)return -1;
    W count=header[3],at=header[4],found=0;
    if(count>capacity/32)return -1;
    for(W i=0;i<count;i++){
        if(at>capacity||capacity-at<32)return -1;
        const W *e=(const W *)(p+at);W payload=e[3],size=e[4],next=e[5];
        if(e[0]!=0x59525445||payload>capacity||size>capacity-payload)return -1;
        if(e[1]==0x52333232){
            if(found||e[2]!=2||size!=224)return -1;
            const W *words=(const W *)(p+payload);for(W k=0;k<50;k++)result[k]=words[k];found=1;
        }
        if(i+1<count&&next<=at)return -1;
        at=next;
    }
    return (int)found;
}
W r322_parse(Q flow,Q destination) {
    W rc=native_parse(flow,destination),p[50];int result=identity(flow,p);
    W l=enter();struct slot *s=0;
    for(W i=0;i<NSLOT;i++)if(state.slots[i].frame==destination-8){s=&state.slots[i];break;}
    if(s){
        W previous=s->identity_state;
        s->identity_state=result<0||previous?2:0;
        if(result==1){
            const W *ssyc=(const W *)(uintptr_t)destination;
            const uint16_t *shape=(const uint16_t *)ssyc;
            W valid=rc&&((const uint8_t *)ssyc)[0x1c]==1&&ssyc[1]!=UINT32_MAX&&p[0]==0x52333232&&p[1]==2&&p[2]==200&&p[3]<4&&(p[4]|p[5])&&(p[7]|p[8])&&
                (p[11]|p[12])&&(p[13]|p[14])&&(p[11]!=p[13]||p[12]!=p[14])&&
                p[15]==ssyc[0]&&p[16]==ssyc[1]&&p[17]==ssyc[2]&&p[18]==ssyc[3]&&
                p[22]==ssyc[4]&&p[23]==ssyc[5]&&p[19]==4800&&p[20]==3840&&p[21]==2160&&(p[23]||p[22]>=10368000)&&
                shape[0x2e/2]==3840&&shape[0x30/2]==2160&&shape[0x3e/2]==3840&&shape[0x40/2]==2160&&
                ((const uint8_t *)ssyc)[0x20]==5&&((const uint8_t *)ssyc)[0x21]==1;
            if(valid&&previous){
                valid=previous==1&&s->tag.channel==p[3]&&s->tag.transfer[0]==p[4]&&s->tag.transfer[1]==p[5];
                for(W i=0;i<3;i++)valid&=s->tag.frame[i]==p[6+i];
                valid&=s->tag.instance[0]==p[9]&&s->tag.instance[1]==p[10]&&s->tag.handle==p[16];
                for(W i=0;i<5;i++)valid&=s->cp_details[i]==p[11+i];
                for(W i=0;i<2;i++)valid&=s->cp_details[5+i]==p[17+i]&&s->cp_details[7+i]==p[22+i];
                valid&=same_request(s->request,p+24);
            }
            s->identity_state=valid?1:2;
            if(valid){
                s->tag.transfer[0]=p[4];s->tag.transfer[1]=p[5];
                for(W i=0;i<3;i++)s->tag.frame[i]=p[6+i];
                s->tag.instance[0]=p[9];s->tag.instance[1]=p[10];s->tag.channel=p[3];
                s->tag.handle=p[16];
                for(W i=0;i<5;i++)s->cp_details[i]=p[11+i];
                for(W i=0;i<2;i++){s->cp_details[5+i]=p[17+i];s->cp_details[7+i]=p[22+i];}
                for(W i=0;i<26;i++)s->request[i]=p[24+i];
            }
        }
        if(s->identity_state==2){state.dropped++;event(8,&s->tag,7);rc=0;}
    }
    leave(l);return rc;
}
W r322_alloc(Q out,Q *frame) {
    W l=enter(),available=0;
    for(W i=0;i<NSLOT;i++)if(reusable(&state.slots[i])||state.slots[i].tag.out==out||(!state.protected_channel[0]&&!state.slots[i].identity_state))available=1;
    W blocked=state.restart_required||state.exhausted||state.serial==UINT64_MAX||!available;
    if(blocked){state.exhausted=1;fault(0,10);}
    blocked|=state.consuming!=0||state.submitting!=0;
    leave(l);
    if(blocked){*frame=0;flush_ack();return UINT32_MAX;}
    W index=native_alloc(out,frame);
    if(index==UINT32_MAX)return index;
    l=enter();struct slot *s=slot(out,index);
    if(s&&s->frame&&s->consumed!=2&&!s->identity_state&&!state.restart_required&&!state.protected_channel[0]) {
        clear_legacy_maps(out,index,0);
        s->consumed=2;
    }
    if(!s)for(W i=0;i<NSLOT;i++)if(!state.slots[i].frame){s=&state.slots[i];break;}
    if(!s)for(W i=0;i<NSLOT;i++)if(reusable(&state.slots[i])){s=&state.slots[i];break;}
    if(!s&&!state.restart_required&&!state.protected_channel[0]){
        /* Main 6.10: Reclaim stale non-private slot from another out before ever setting state.exhausted=1 */
        for(W i=0;i<NSLOT;i++)if(!state.slots[i].identity_state&&state.slots[i].tag.out!=out){
            clear_legacy_maps(state.slots[i].tag.out,state.slots[i].tag.index,0);
            state.slots[i].consumed=2;
            s=&state.slots[i];
            break;
        }
    }
    if(!s||index>=40||!(*frame)||state.serial==UINT64_MAX||(s->frame&&s->consumed!=2)){
        state.exhausted=1;event(9,0,index);leave(l);*frame=0;return UINT32_MAX;
    }
    s->frame=*frame;s->consumed=0;s->input=0;s->identity_state=0;s->native_request=0;s->encoder_owner=0;s->submitted=0;
    s->tag=(struct tag){.generation=++state.serial,.out=out,.index=index,.magic=MAGIC};event(1,&s->tag,0);leave(l);
    return index;
}
W r322_input(Q codec,const void *body) {
    const W *w=body;Q out=*(const Q *)(uintptr_t)(codec+8)+0xa0;
    W l=enter();struct slot *s=slot(out,w[5]);
    if(state.restart_required||(w[0]<4&&state.quarantined[w[0]])){state.dropped++;leave(l);flush_ack();return 1;}
    if(s&&s->identity_state==0){s->input=1;leave(l);return native_input(codec,body);}
    W ok=s&&!s->consumed&&!s->input&&s->identity_state!=2;
    if(ok&&(s->tag.channel!=w[0]||s->tag.handle!=*(const W *)(uintptr_t)(s->frame+12)))ok=0;
    if(ok){s->input_tag=s->tag;s->picture=((const Q *)body)[1];s->input=1;event(6,&s->tag,0);}
    else {state.dropped++;event(8,s?&s->tag:0,5);}
    leave(l);
    if(!ok)return 1;
    return native_input(codec,body);
}
W r322_select(Q param,Q request,const void *body,W include_headers,W changed) {
    W l=enter(),blocked=state.restart_required;leave(l);if(blocked){flush_ack();return 0;}
    W rc=native_select(param,request,body,include_headers,changed);
    const W *w=body;Q pool=*(const Q *)(uintptr_t)(param+0x7c0);W pic=*(const uint16_t *)(uintptr_t)(request+2);
    l=enter();struct slot *s=slot(pool,w[5]);struct map *pending=0;
    for(W i=0;i<NMAP;i++)if(!state.selected[i].node){pending=&state.selected[i];break;}
    if(s&&s->identity_state==0){leave(l);return rc;}
    if(s&&s->input&&!s->consumed&&s->picture==((const Q *)body)[1]&&same(&s->tag,&s->input_tag)&&pending){
        s->native_request=request;
        *pending=(struct map){1,param,pic,0,s->input_tag};event(7,&s->input_tag,0);
    }else {state.dropped++;event(8,s?&s->tag:0,6);}
    leave(l);return rc;
}
W r325_encode(Q common_state,W channel,Q request) {
    W l=enter(),blocked=state.restart_required||(channel<4&&state.quarantined[channel]);leave(l);
    if(blocked){flush_ack();return 0x3000;}
    if(channel>=4)return native_encode(common_state,channel,request);
    Q owner=native_owner(common_state+0x390,channel);W identity[26];
    W cl=cpu_lock();
    W private_owner=owner&&ao_identity_for_owner(owner,identity);
    cpu_unlock(cl);
    l=enter();struct slot *s=0;
    for(W i=0;i<NSLOT;i++)if(state.slots[i].native_request==request&&state.slots[i].input&&!state.slots[i].consumed&&!state.slots[i].submitted){s=&state.slots[i];break;}
    W pic=*(const uint16_t *)(uintptr_t)(request+2),mask=1u<<(pic&7);
    W reused=state.used_pic[channel][pic>>3]&mask;
    W protect=state.protected_channel[channel]||private_owner||(s&&s->identity_state);
    if(protect)state.protected_channel[channel]=1;
    if(state.restart_required||state.quarantined[channel]||(protect&&reused)){
        fault(channel,11);state.dropped++;leave(l);flush_ack();return 0x3000;
    }
    if(protect)state.used_pic[channel][pic>>3]|=mask;
    if(!private_owner&&(!s||!s->identity_state)){leave(l);return native_encode(common_state,channel,request);}
    Q transfer=s?((Q)s->tag.transfer[0]|((Q)s->tag.transfer[1]<<32)):0;
    W ok=private_owner&&s&&s->identity_state==1&&!s->submitted&&s->tag.channel==channel&&
        !state.restart_required&&!state.quarantined[channel]&&same_request(identity,s->request)&&same(&s->tag,&s->input_tag);
    if(ok&&same_request(identity,state.accepted_request[channel])&&transfer<=state.accepted[channel])ok=0;
    if(ok){
        for(W i=0;i<26;i++)state.accepted_request[channel][i]=identity[i];
        state.accepted[channel]=transfer;s->submitted=1;s->native_request=0;s->encoder_owner=owner;state.submitting++;event(11,&s->tag,0);
    }else{fault(channel,8);state.dropped++;event(8,s?&s->tag:0,8);}
    leave(l);
    if(!ok){flush_ack();return 0x3000;}
    W rc=native_encode(common_state,channel,request);
    l=enter();state.submitting--;s->submitted=rc?3:2;
    if(rc){fault(channel,9);event(8,&s->tag,9);}else confirm(s);
    leave(l);flush_ack();return rc;
}
Q r322_map(Q param,const W *entry) {
    struct tag captured={0};
    W l=enter();
    for(W i=0;i<NMAP;i++){
        struct map *p=&state.selected[i];
        if(p->node&&p->param==param&&p->pic==(entry[0]&0xffff)&&p->field==entry[1]&&p->tag.index==entry[2]){
            captured=p->tag;*p=(struct map){0};break;
        }
    }
    if(!captured.magic){
        Q pool=*(const Q *)(uintptr_t)(param+0x7c0);struct slot *s=slot(pool,entry[2]);
        if(s&&s->identity_state==0){captured=s->tag;captured.magic=LEGACY;}
    }
    leave(l);
    Q node=native_map(param,entry);
    if(!node)return node;
    l=enter();struct map *m=0;
    for(W i=0;i<NMAP;i++)if(state.maps[i].node==node){m=&state.maps[i];break;}
    if(!m)for(W i=0;i<NMAP;i++)if(!state.maps[i].node){m=&state.maps[i];break;}
    if(!m&&captured.magic!=MAGIC&&!state.protected_channel[0]){
        /* Main 6.10: Never trip permanent state.exhausted=1 / fault(0,10) on legacy/stop-EOS map pressure */
        for(W i=0;i<NMAP;i++)if(state.maps[i].tag.magic!=MAGIC){m=&state.maps[i];break;}
    }
    if(m){*m=(struct map){node,param,entry[0]&0xffff,entry[1],captured};event(2,&captured,0);}
    else {state.exhausted=1;event(9,&captured,1);}
    leave(l);return node;
}
Q r322_lookup(Q param,W pic,W field,struct tag *captured) {
    struct map saved={0};*captured=(struct tag){0};
    W l=enter();
    for(W i=0;i<NMAP;i++)if(state.maps[i].node&&state.maps[i].param==param&&state.maps[i].pic==(pic&0xffff)&&state.maps[i].field==field){
        saved=state.maps[i];state.maps[i]=(struct map){0};break;
    }
    leave(l);
    Q node=native_lookup(param,pic,field);
    l=enter();
    if(node&&node==saved.node&&(saved.tag.magic==MAGIC||saved.tag.magic==LEGACY)&&*(const W *)(uintptr_t)(node+8)==saved.tag.index){
        *captured=saved.tag;event(3,captured,0);
    }else {state.dropped++;event(8,&saved.tag,1);}
    leave(l);return node;
}
W r322_send(W destination,const W *original,W size,const struct tag *captured) {
    if(size!=16||original[0]!=0x011b2103)return native_send(destination,original,size);
    if(captured->magic==LEGACY)return native_send(destination,original,size);
    if(captured->magic!=MAGIC){
        W l=enter();state.dropped++;event(8,captured,2);leave(l);return 0;
    }
    struct { W header[4];struct tag tag; } wire={{original[0],80,original[2],original[3]},*captured};
    if(wire.header[3]!=captured->index||wire.header[2]!=captured->channel){W l=enter();state.dropped++;event(8,captured,3);leave(l);return 0;}
    W rc=native_send(destination,&wire,sizeof(wire));
    W l=enter();event(4,captured,rc);leave(l);return rc;
}
void r322_consume(Q video,W index,const W *wire) {
    Q out=video+0xa0;
    W l=enter();struct slot *s=slot(out,index);W pass=0;
    if(s&&s->identity_state==0&&wire[0]==0x011b2103&&wire[1]==16&&!state.restart_required){leave(l);native_consume(video,index);return;}
    if(s&&wire[0]==0x011b2103&&wire[1]==80&&wire[3]==index){
        const struct tag *t=(const struct tag *)(wire+4);
        if(!s->consumed&&s->submitted&&wire[2]==s->tag.channel&&same(t,&s->tag)&&s->frame&&*(const W *)(uintptr_t)(s->frame+12)==t->handle){
            s->consumed=1;state.consuming++;pass=1;event(5,t,0);
        }
    }
    if(!pass){state.dropped++;event(8,s?&s->tag:0,4);}
    leave(l);if(pass){native_consume(video,index);l=enter();state.consuming--;leave(l);}
}
Q r322_state(void) { return (Q)(uintptr_t)&state; }
W r322_trace(Q after,struct observation *out,W capacity,Q *last,W *lost) {
    if(!out||!last||!lost)return 0;
    W l=enter();Q end=state.sequence,first=end>256?end-255:1;W n=0;
    *lost=after+1<first?(W)(first-after-1):0;
    if(after>=first)first=after+1;
    while(first<=end&&n<capacity)out[n++]=state.trace[(first++-1)%256];
    *last=n?out[n-1].sequence:after;leave(l);return n;
}
void r324_joined(Q out,W index) {
    W l=enter();struct slot *s=slot(out,index);
    if(s){
        s->consumed=2;event(10,&s->tag,0);
        confirm(s);
    }
    leave(l);flush_ack();
}
W r325_confirmation(W channel,const W *expected,struct confirmation *out) {
    if(channel>=4||!expected||!out)return 0;
    W l=enter();struct confirmation *c=&state.confirmed[channel];
    W ok=!state.restart_required&&!state.quarantined[channel]&&c->sequence&&same_request(c->request,expected);
    if(ok)*out=*c;
    leave(l);return ok;
}
W r325_pool_reset(Q out) {
    W l=enter();W ok=!state.restart_required&&!state.consuming&&!state.submitting;
    W any_private=state.protected_channel[0];
    for(W i=0;i<NSLOT;i++)if(state.slots[i].tag.out==out&&state.slots[i].identity_state)any_private=1;
    if(ok&&!any_private){
        clear_legacy_maps(out,0,2);
        for(W i=0;i<NSLOT;i++)if(state.slots[i].tag.out==out)state.slots[i]=(struct slot){0};
        leave(l);return 1;
    }
    for(W i=0;i<NSLOT;i++)if(state.slots[i].tag.out==out&&!reusable(&state.slots[i]))ok=0;
    if(ok){
        clear_legacy_maps(out,0,1);
        for(W i=0;i<NSLOT;i++)if(state.slots[i].tag.out==out)state.slots[i]=(struct slot){0};
        /* Main 6.10: When all private slots & maps are cleanly retired on pool reset, clear
         * protected_channel[0] and used_pic[0] so subsequent legacy/non-FF clips (whose pic resets
         * to 0 on EncOpen) never trip fault(0,11) / 0x3000 ENCODE_ERROR! */
        W still_priv=0;
        for(W i=0;i<NSLOT;i++)if(state.slots[i].frame&&state.slots[i].identity_state){still_priv=1;break;}
        for(W i=0;!still_priv&&i<NMAP;i++)if((state.maps[i].node&&state.maps[i].tag.magic==MAGIC)||
            (state.selected[i].node&&state.selected[i].tag.magic==MAGIC)){still_priv=1;break;}
        if(!still_priv){
            state.protected_channel[0]=0;
            for(W i=0;i<sizeof(state.used_pic[0]);i++)state.used_pic[0][i]=0;
            clear_legacy_maps(out,0,2);
        }
    }else{fault(0,1);event(14,0,1);}
    leave(l);flush_ack();return ok;
}
void r325_resume(void) {
    W l=enter();W pending=state.consuming||state.submitting||state.exhausted;
    for(W i=0;i<4;i++)pending|=state.quarantined[i];
    for(W i=0;i<NSLOT;i++)if(state.slots[i].frame&&!reusable(&state.slots[i]))pending=1;
    if(pending){fault(0,2);event(14,0,2);}
    leave(l);flush_ack();
}
W r325_restart_required(void){W l=enter();W value=state.restart_required;leave(l);return value;}

W r329_return(const W *handles,W count,W selector,W source,W flags) {
    if(!handles||count!=1)return 1;
    W handle=*handles,private_frame=0,invalid=0,channel=0;
    W l=enter();
    for(W i=0;i<NSLOT;i++) {
        struct slot *s=&state.slots[i];
        if(!s->frame||s->consumed==2||!s->identity_state)continue;
        if(s->tag.handle!=handle&&*(const W *)(uintptr_t)(s->frame+12)!=handle)continue;
        if(private_frame||s->identity_state!=1||s->tag.magic!=MAGIC)invalid=1;
        private_frame=1;channel=s->tag.channel;
    }
    if(invalid)fault(channel,12);
    leave(l);
    if(invalid){flush_ack();return 1;}
    if(!private_frame) {
        W rc=native_async_return(handles,count,selector,source,flags);
        if(!rc) {
            Q haddr=(Q)(uintptr_t)handles;
            l=enter();
            W from_free_img=0;
            for(W i=0;i<NSLOT;i++) {
                struct slot *s=&state.slots[i];
                if(s->frame&&haddr==s->frame+12){from_free_img=1;break;}
            }
            if(!from_free_img) {
                for(W i=0;i<NSLOT;i++) {
                    struct slot *s=&state.slots[i];
                    if(s->frame&&!s->identity_state&&!s->input&&s->consumed!=2&&*(const W *)(uintptr_t)(s->frame+12)==handle) {
                        s->consumed=2;
                        break;
                    }
                }
            }
            leave(l);
        }
        return rc;
    }
    W rc=r329_sync_return(handles,selector,source);
    if(rc){l=enter();fault(channel,13);leave(l);flush_ack();}
    return rc;
}
