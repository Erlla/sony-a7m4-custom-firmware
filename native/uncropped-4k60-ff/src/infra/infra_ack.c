#include "ack.h"
typedef int32_t (*api_fn)(W,const void *,const void *,void *);
typedef void *(*resolve_fn)(void *,const char *);
/* mpr_api_slot is resolved by weak GLOB_DAT if libmpr.so is already loaded.
 * On the camera im.elf loads libInfraAvbbc.so before libmpr.so, leaving
 * mpr_api_slot zero; dlsym_api_slot binds to libdl.so.2 (already in DT_NEEDED)
 * so r326_dispatch resolves and caches the formal MPR export on first ACK. */
__attribute__((visibility("hidden"))) uintptr_t mpr_api_slot;
__attribute__((visibility("hidden"))) uintptr_t dlsym_api_slot;
extern W previous_dispatch(void *,const void *,W,W,void *,void *);
W r326_dispatch(void *owner,const void *packet,W bytes,W source,void *fail,void *context){
    const uint16_t *h=packet;
    if(!packet||bytes<4||h[0]!=ACK_GROUP||h[1]!=ACK_OPCODE)return previous_dispatch(owner,packet,bytes,source,fail,context);
    /* Consume our namespace even when invalid; it must not become an
     * ordinary codec command or a success response to an unrelated waiter. */
    if(bytes!=sizeof(struct ack_wire)||h[2]!=bytes||h[3]||source!=0x805700f9)return 3;
    const struct ack_wire *wire=packet;
    if(!valid_ack(&wire->value))return 3;
    api_fn api=(api_fn)__atomic_load_n(&mpr_api_slot,__ATOMIC_ACQUIRE);
    if(!api){
        resolve_fn resolve=(resolve_fn)__atomic_load_n(&dlsym_api_slot,__ATOMIC_ACQUIRE);
        if(resolve){
            api=(api_fn)resolve(0,"codex_mpr_3504_record_v1_1416");
            if(api)__atomic_store_n(&mpr_api_slot,(uintptr_t)api,__ATOMIC_RELEASE);
        }
    }
    if(!api)return 3;
    return api(ACK_STORE,&wire->value,wire->value.request,0)==1?5:3;
}
