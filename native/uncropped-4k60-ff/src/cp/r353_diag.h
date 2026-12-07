/* R353 CP 4K 24P FOV / Active SteadyShot parity + PAL 50P + 2-frame stage[0] skip (6.88):
 * Mirrors 58 words (232 B) into +0x5700..+0x57e7 of MDT buffer_id=3:
 *   [0x52333533 ('R353'), ticks, d[0..11], extra[0..31], r350[0..3], r351[0..3], r353[0..3]]
 *
 *   R353_DIAG[0..3] @ 0x116f04..0x116f13 (isolated from diag_touch which now stops at d[19]=0x116f03!):
 *   r353[0]: (movie_5002_hits << 16) | (still_iso_5002_hits & 0xffff)
 *   r353[1]: (rec_5002_hits << 16)   | (still_fn_5002_hits & 0xffff)
 *   r353[2]: ((bank[0x0c]&0xf)<<28) | (((LIVE[0xc34]>>3)&3)<<24) | ((*(u16*)0x01041262)<<8) | (*(u8*)0x01450bc0)
 *   r353[3]: (last_active_mode << 16) | ((last_sel_ae5 & 0xff) << 8) | (last_is_5002_movie & 0xff)
 *
 *   R351_STATE[0..3] @ 0x116f14..0x116f23
 *   R351_DIAG[0..3]  @ 0x116f24..0x116f33
 *   R350_DIAG[0..3]  @ 0x116f34..0x116f43
 *   R346_EXTRA[0..31]@ 0x116f44..0x116fc3
 */
#ifndef R353_DIAG_H
#define R353_DIAG_H
#define R346_MAGIC_HI    0x35300000u
#define R346_MDT_MAGIC   0x52333533u
#define R346_SUCC_STATE  ((volatile W *)0x116d9cu)
#define R346_FAIL_BUF    ((volatile W *)0x116da4u)
#define R346_DIAG        ((volatile W *)0x116eb4u)
#define R353_DIAG        ((volatile W *)0x116f04u)
#define R353_DIAG_WORDS  4u
#define R351_STATE       ((volatile W *)0x116f14u)
#define R351_DIAG        ((volatile W *)0x116f24u)
#define R351_DIAG_WORDS  4u
#define R350_DIAG        ((volatile W *)0x116f34u)
#define R350_DIAG_WORDS  4u
#define R346_EXTRA       ((volatile W *)0x116f44u)
#define R346_EXTRA_WORDS 32u
extern void r341_inc(W idx_mode);
extern void r341_set(W idx, W val);
extern void r346_ex_inc(W idx_mode);
extern void r350_inc(W idx);
#define R346_INC32(i)    r341_inc(((i) << 2) | 0u)
#define R346_INCLO(i)    r341_inc(((i) << 2) | 1u)
#define R346_INCHI(i)    r341_inc(((i) << 2) | 2u)
#define R346_EX_INC32(i) r346_ex_inc(((i) << 2) | 0u)
#define R346_EX_INCLO(i) r346_ex_inc(((i) << 2) | 1u)
#define R346_EX_INCHI(i) r346_ex_inc(((i) << 2) | 2u)
#define R350_INC32(i)    r350_inc(i)
#endif
