#include "identity.h"
#define NRECORD 32
#define NENGINE 4
enum { BOUND=1, SUBMIT=2, DONE=4, FAULT=8, DISPATCH=16 };
/* Keep the 264-byte journal ABI. Only SCHEDULE_ERROR with a separately
 * trusted native terminal may retire; identity/handoff loss is quarantined. */
enum { SCHEDULE_ERROR=128, IDENTITY_ERROR=256, HANDOFF_ERROR=512, DRAINING=1024 };
struct completion {
    W flags, serial_lo, serial_hi, image, core, child, job, old_id, new_id;
    W kick, irq_kick, handled_kick, status, schedule_rc, irq_status[2];
    struct identity identity;
};
struct engine { W child; struct completion *active,*pending,*dispatch; W managed, status[2]; };
struct journal { W serial_lo,serial_hi,duplicates,stale; struct engine engine[NENGINE]; struct completion record[NRECORD]; };
_Static_assert(sizeof(struct identity)==200,"R316 identity ABI");
_Static_assert(sizeof(struct completion)==264,"completion decoder ABI");
_Static_assert(sizeof(struct journal)==8576,"journal layout ABI");
extern W original_get(W,W),original_irq(W),original_start(W,W);
extern W native_schedule(W),native_complete(W),native_renew(W,W);
W r317_submit(W *,W,W);
W r317_get(W,W);
W r317_start(W,W);
W r317_irq(W);
W r317_dispatch(W);
W r317_renew(W,W,W);
void r317_finish(W,W,W);
void r317_arm(W);
W r317_status(W,W);
W r317_result(W,W,struct completion *);
