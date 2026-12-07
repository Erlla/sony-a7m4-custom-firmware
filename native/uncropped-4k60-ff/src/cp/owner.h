/* Same short lock as the IRQ journal; no OS/DMM calls under that lock. */
enum { CANCELLED=32, STOPPED=64 };
enum { HELD=1, PRODUCING=2, FAILED=4, RELEASING=8, RELEASE_UNKNOWN=16, RECOVERING=32 };
struct reservation { W child,job,param,state,cursor,submitted; };
struct owner {
    W flags,image,instance_lo,instance_hi,token;
    struct reservation core[2];
};
struct owners { struct owner frame[ID_COUNT]; };
static struct owners *volatile *const owners=(void *)0x116fd0;
extern void native_addref(W),original_release(W);
extern W original_stop(W),native_rollback(W),native_cancel(W,W);
extern W native_lock(W,W),native_unlock(W,W);
extern void native_begin(W *,W,W,W),native_end(W *,W);
static struct owner *owner(W image);
static W reserved(W job);
static W stopped(W child);
static W stopped_for(W child,W admission);
static void quarantine(W child);
void r320_pump(void);

extern W r324_cancel_delivery(W image);
extern void r324_completed_failure(W image);
extern W r324_delivery_owns(W image,const struct io_id *io);
