#ifndef R316_IDENTITY_H
#define R316_IDENTITY_H
#include <stdint.h>
typedef uint32_t W;
#define ID_COUNT 12
#define ID_POOL_FIRST 0x143f724u
#define ID_POOL_STRIDE 0x1608u
enum { ID_FREE=0, ID_LIVE=1, ID_HELD=2 };
enum { IO_NONE=0, IO_MEMORY=1, IO_DIRECT_LINK=2, IO_UNRESOLVED=3 };
struct frame_id { W pool_slot, lo, hi; };
struct io_id { W kind,mh_address,handle,unit,base_lo,base_hi,bytes_lo,bytes_hi; };
struct core_id { W descriptor,source_mode,port; struct io_id input,output; };
struct identity {
    W sequence,state,instance_lo,instance_hi;
    struct frame_id frame;
    W source_image,source_instance_lo,source_instance_hi,core_mask,io_errors;
    struct core_id core[2];
};
struct identity_table { struct identity image[ID_COUNT]; };
extern W native_context(void);
extern W native_wait(W),native_wait_alt(W);
extern W native_signal(W),native_signal_alt(W);
extern void *native_malloc(W);
extern void native_free(void *);
extern W native_create(const W *,const W *,W);
extern W native_can_recycle(W);
extern W native_target(W);
extern void r316_creator(const W *,W,W);
W r316_create(const W *,const W *,W);
void r316_birth(const W *,W,W);
void r316_created(const W *,W);
void r316_bind(W,W,W,W);
W r316_pool(W);
/* Read-only identity lookup. Nonzero expected instance rejects address reuse.
 * Returns 0 on stale/dead/unstable records. Does not hold MHs or admit a frame. */
W r316_lookup(W,W,W,struct identity *);
#endif
