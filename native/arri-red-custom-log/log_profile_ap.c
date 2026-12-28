/* Path C (ARRI LogC3 / AWG3 + RED Log3G10 / RWG) AP Menu, Persistence & Guard Module (PH[28]).
 *
 * Lives in Stage 1C PH[28] RX (0x09400000) / PH[29] RW (0x09420000) to keep PH[26] RX lean:
 *   1. Expanded 5-row ColorGamut_0x9d (PRMID 1439) option table (640 B pure uint32_t, 0 relocs):
 *        [0] 0x0249 (raw=0): S-Gamut3.Cine / S-Log3 (stock exact copy, col19=1)
 *        [1] 0x024a (raw=1): S-Gamut3 / S-Log3      (stock exact copy, col19=1)
 *        [2] 5654   (raw=3): ARRI LogC3 / AWG3      (UXC 0x0204e8ff / 0x0204e900, dis=0x120212)
 *        [3] 5655   (raw=4): RED Log3G10 / RWG      (UXC 0x0204e901 / 0x0204e902, dis=0x120212)
 *        [4] 0x024b (raw=2): "-"                    (stock exact copy, vis=0x111, col19=1)
 *   2. ColorGamut get/set/commit callbacks keeping stock PRMID 1439 STRICTLY in {0, 1, 2}
 *      (ARRI/RED map onto S-Gamut3 carrier raw=1 / alias 0x24a; never writes 3/4 to stock model,
 *      Backup.bin, Inhibit Solver, or MR slots!).
 *   3. Atomic 16-slot MR persistence (/setting/log_profile.bin, schema=2 with v1->v2 migration:
 *      [0]=Movie Normal, [1..3]=Movie Body MR1..3, [4..7]=Movie Card M1..M4,
 *      [8]=S&Q Normal,   [9..11]=S&Q Body MR1..3,  [12..15]=S&Q Card M1..M4)
 *      with cold-boot / STR / MR save & recall hooks chained onto PH[26].
 *   4. Select LUT built-in preset grey-out predicates (0x5111048 s709 & 0x5111050 709(800%))
 *      and Embed LUT File built-in SL3SG3*.cube suppression hook (@ 0x32e1eb8 -> 0x28f76f8).
 *
 * Freestanding AArch64 PIC: zero .data, zero .got, zero ABS64 relocs, zero LSE instructions.
 */
#include <stddef.h>
#include <stdint.h>

/* Linux AArch64 syscalls */
#define LP_SYS_RENAMEAT  38L
#define LP_SYS_OPENAT    56L
#define LP_SYS_CLOSE     57L
#define LP_SYS_READ      63L
#define LP_SYS_WRITE     64L
#define LP_SYS_FSYNC     82L

#define LP_AT_FDCWD      (-100L)
#define LP_O_RDONLY      0x00000L
#define LP_O_WRONLY      0x00001L
#define LP_O_CREAT       0x00040L
#define LP_O_TRUNC       0x00200L
#define LP_O_CLOEXEC     0x80000L

#define LP_ALIAS_SG3C    0x0249u
#define LP_ALIAS_SG3     0x024au
#define LP_ALIAS_DASH    0x024bu
#define LP_ALIAS_ARRI    5654u /* 0x1616 */
#define LP_ALIAS_RED     5655u /* 0x1617 */

#define LP_SID_ARRI_TITLE 0x0204e8ffu
#define LP_SID_ARRI_HELP  0x0204e900u
#define LP_SID_RED_TITLE  0x0204e901u
#define LP_SID_RED_HELP   0x0204e902u

#define LP_FILE_MAGIC      0x31504c4fu /* 'OLP1' little-endian */
#define LP_FILE_SCHEMA_V1  1u
#define LP_FILE_SCHEMA     2u
#define LP_MR_SLOTS_V1     8u
#define LP_MR_SLOTS        16u         /* [0]=Movie M, [1..3]=Movie Body MR1..3, [4..7]=Movie Card M1..M4,
                                        * [8]=S&Q M,   [9..11]=S&Q Body MR1..3,  [12..15]=S&Q Card M1..M4 */

typedef struct {
    uint32_t id;
    uint32_t mode1;
    uint32_t mode2;
    uint32_t sub1;
    uint32_t sub2;
} lp_load_req_t;

typedef struct {
    uint32_t id;
    uint32_t mr_slot;
} lp_save_req_t;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    uint8_t  slot[LP_MR_SLOTS_V1];
    uint32_t reserved;
    uint32_t check;
} lp_mr_file_v1_t;

typedef struct {
    uint32_t magic;
    uint32_t schema;
    uint8_t  slot[LP_MR_SLOTS];
    uint32_t reserved;
    uint32_t check;
} lp_mr_file_t;

_Static_assert(sizeof(lp_mr_file_v1_t) == 24u, "lp_mr_file_v1_t must be 24 bytes");
_Static_assert(sizeof(lp_mr_file_t) == 32u, "lp_mr_file_t must be 32 bytes");

/* Stock & PH[26] external bindings (resolved PC-relatively via linker script; hidden = zero GOT) */
#pragma GCC visibility push(hidden)
extern volatile uint32_t       g_log_profile_mode;
extern const volatile uint32_t g_shoot_mode;                 /* 0x7fdb4b8: 0=INIT, 1=BOOT, 2=REC_STILL, 3=REC_MOVIE/S&Q, 4+=PB */
extern const volatile uint32_t g_exposure_mode;              /* 0x8002e68: 5..9,15=Movie; 10..14,16=S&Q (is_sq); 24..29=Timelapse */
extern uint32_t ap_lut_effective_log_profile(void);
extern void     ap_lut_sync_log_profile_live(void);

extern uint32_t stock_gamut_get(void);                       /* 0x1c39020 */
extern void     stock_gamut_set(uint32_t raw);               /* 0x1ccede8 */
extern void     stock_gamut_commit(uint32_t alias);          /* 0x1cd74d0 */
extern int      stock_select_lut_s709_disabled(void);        /* 0x1c62ffc */
extern int      stock_select_lut_709_800_disabled(void);     /* 0x1c62fc4 */
extern const volatile uint32_t *stock_get_select_lut(void);  /* 0x28f76f8 */
extern const volatile uint32_t *native_mr_slot_get(void);    /* 0x28ea800 */
extern const volatile uint32_t *native_mr_sub_get(void);     /* 0x28ea878 */
extern const volatile uint32_t *native_mr_save_sub_get(void);/* 0x28ea8a0 */

extern void     main_bulk4063_hook(uint32_t cmd_id, uint8_t *buf, uint64_t sz);
extern void     main_35k_set_setting_load(const lp_load_req_t *in, uint32_t *out);
extern void     main_og_set_setting_save(const lp_save_req_t *in, uint32_t *out);
extern uint32_t main_og_save_expand_mr(void *self, uint32_t mr_num);
#pragma GCC visibility pop

/* Pure-integer 5-row ColorGamut_0x9d (PRMID 1439) option table (640 B, zero pointers/relocs).
 * Rows [0], [1], [4] match patched stock 0x4032af0/0x4032b70/0x4032bf0 byte-for-byte (col19=1). */
#define LP_GAMUT_ROW(alias, title, help, vis, raw_val, w20, dis_word) \
    { (alias), (alias), (title), 0xffffffffu, (help), 0xffffffffu, 0x000004cfu, 0x00000100u, \
      0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu, (vis), (raw_val), 0x0000059fu, 0x00004e21u, \
      0x00004e21u, 0x00000001u, 0x00010001u, 0x00010001u, (w20), 0x00010001u, 0x00010001u, 0x00010000u, \
      0x00000001u, 0x00010000u, 0x00010001u, 0x00360036u, 0x00550029u, (dis_word), 0x0000004fu, 0x00000000u }

__attribute__((visibility("default")))
const uint32_t log_profile_gamut_rows[5][32] = {
    /* [0] Stock S-Gamut3.Cine / S-Log3 (alias 0x249, raw 0) */
    LP_GAMUT_ROW(LP_ALIAS_SG3C, 0x021c6379u, 0x021c6377u, 0x00000000u, 0u, 0x00000001u, 0x00120212u),
    /* [1] Stock S-Gamut3 / S-Log3 (alias 0x24a, raw 1) */
    LP_GAMUT_ROW(LP_ALIAS_SG3,  0x021c637au, 0x021c6378u, 0x00000000u, 1u, 0x00000001u, 0x00120213u),
    /* [2] NEW ARRI LogC3 / AWG3 (alias 5654, raw 3, reuses stock Log-OFF disable 0x120212) */
    LP_GAMUT_ROW(LP_ALIAS_ARRI, LP_SID_ARRI_TITLE, LP_SID_ARRI_HELP, 0x00000000u, 3u, 0x00000001u, 0x00120212u),
    /* [3] NEW RED Log3G10 / RWG (alias 5655, raw 4, reuses stock Log-OFF disable 0x120212) */
    LP_GAMUT_ROW(LP_ALIAS_RED,  LP_SID_RED_TITLE,  LP_SID_RED_HELP,  0x00000000u, 4u, 0x00000001u, 0x00120212u),
    /* [4] Stock "-" placeholder (alias 0x24b, raw 2, vis 0x111) */
    LP_GAMUT_ROW(LP_ALIAS_DASH, 0x0200a0d7u, 0x0200a0d7u, 0x00000111u, 2u, 0x00000000u, 0x00120214u),
};
#undef LP_GAMUT_ROW
_Static_assert(sizeof(log_profile_gamut_rows) == 640u, "log_profile_gamut_rows must be 640 bytes");

static const uint32_t lp_zero_sel = 0u;
static const char lp_file_path[] = "/setting/log_profile.bin";
static const char lp_tmp_path[]  = "/setting/log_profile.tmp";
static const char lp_dir_path[]  = "/setting";

/* Zero-initialized .bss state in PH[29] RW */
static volatile uint32_t g_lp_loaded;
static volatile uint32_t g_lp_io_lock;
static volatile int32_t  g_lp_cur_slot;
static uint8_t           g_lp_slots[LP_MR_SLOTS];

static inline long lp_svc(long nr, long a0, long a1, long a2, long a3)
{
    register long x8 __asm__("x8") = nr;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3)
                     : "memory", "cc");
    return x0;
}

static uint32_t lp_checksum_n(const uint8_t *slots, unsigned count)
{
    uint32_t h = LP_FILE_MAGIC ^ 0x9e3779b9u;
    for (unsigned i = 0u; i < count; ++i)
        h = (h * 33u) ^ ((uint32_t)slots[i] + (i << 16));
    return ~h;
}

/* Map Sony (mr_slot PRM 0x69, mr_sub PRM 0x6c, g_shoot_mode 0x7fdb4b8, g_exposure_mode 0x8002e68) -> 16-slot index:
 *   - Movie Card M1..M4: sub 5..8   -> [4..7]
 *   - S&Q   Card M1..M4: sub 9..12  -> [12..15]
 *   - Movie Body MR1..3: mr  4..6   -> [1..3]
 *   - S&Q   Body MR1..3: mr  7..9   -> [9..11]
 *   - Normal (mr==0, sub==0, Live Movie/S&Q shoot_mode==3 OR Album Playback shoot_mode in {4,5,6},
 *             where Sony preserves g_exposure_mode 0x8002e68 across Playback entry):
 *       g_exposure_mode in {5..9, 15}  -> [0] (Movie Normal M)
 *       g_exposure_mode in {10..14,16} -> [8] (S&Q Normal, matching Sony 0x2e28e20 is_sq mask 0x17c00)
 *   - Still (shoot_mode==2 or Still em {0..4,17..23}) / Timelapse (em 24..29) / INIT/BOOT / other -> -1 */
static int lp_mr_slot_to_idx(uint32_t mr, uint32_t sub)
{
    if (sub >= 5u && sub <= 8u)
        return (int)(sub - 1u); /* Movie Card M1..M4 -> [4..7] */
    if (sub >= 9u && sub <= 12u)
        return (int)(sub + 3u); /* S&Q Card M1..M4 -> [12..15] */
    if (sub != 0u)
        return -1;
    if (mr >= 4u && mr <= 6u)
        return (int)(mr - 3u);  /* Movie Body MR1..3 -> [1..3] */
    if (mr >= 7u && mr <= 9u)
        return (int)(mr + 2u);  /* S&Q Body MR1..3 -> [9..11] */
    uint32_t sm = g_shoot_mode;
    if (mr == 0u && (sm == 3u || (sm - 4u) <= 2u)) {
        uint32_t em = g_exposure_mode;
        if ((em >= 10u && em <= 14u) || em == 16u)
            return 8;           /* Normal S&Q -> [8] */
        if ((em >= 5u && em <= 9u) || em == 15u)
            return 0;           /* Normal Movie M -> [0] */
    }
    return -1;
}

static int lp_current_mr_slot(void)
{
    const volatile uint32_t *mr_p = native_mr_slot_get();
    const volatile uint32_t *sub_p = native_mr_sub_get();
    if (mr_p && sub_p)
        return lp_mr_slot_to_idx(*mr_p, *sub_p);
    return (int)__atomic_load_n(&g_lp_cur_slot, __ATOMIC_ACQUIRE);
}

static int lp_read_file(uint8_t out_slots[LP_MR_SLOTS])
{
    union {
        lp_mr_file_t    v2;
        lp_mr_file_v1_t v1;
        uint8_t         raw[sizeof(lp_mr_file_t) + 1u];
    } u;
    long fd = lp_svc(LP_SYS_OPENAT, LP_AT_FDCWD, (long)lp_file_path, LP_O_RDONLY | LP_O_CLOEXEC, 0L);
    if (fd < 0)
        return 0;
    long total = 0L;
    while (total < (long)sizeof(u.raw)) {
        long n = lp_svc(LP_SYS_READ, fd, (long)(u.raw + total), (long)sizeof(u.raw) - total, 0L);
        if (n < 0L) {
            (void)lp_svc(LP_SYS_CLOSE, fd, 0L, 0L, 0L);
            return 0;
        }
        if (n == 0L)
            break;
        total += n;
    }
    long closed = lp_svc(LP_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (closed != 0L)
        return 0;
    if (total == (long)sizeof(lp_mr_file_t)) {
        if (u.v2.magic != LP_FILE_MAGIC || u.v2.schema != LP_FILE_SCHEMA)
            return 0;
        if (u.v2.check != lp_checksum_n(u.v2.slot, LP_MR_SLOTS))
            return 0;
        for (unsigned i = 0u; i < LP_MR_SLOTS; ++i)
            out_slots[i] = (u.v2.slot[i] <= 2u) ? u.v2.slot[i] : 0u;
        return 1;
    }
    if (total == (long)sizeof(lp_mr_file_v1_t)) {
        if (u.v1.magic != LP_FILE_MAGIC || u.v1.schema != LP_FILE_SCHEMA_V1)
            return 0;
        if (u.v1.check != lp_checksum_n(u.v1.slot, LP_MR_SLOTS_V1))
            return 0;
        for (unsigned i = 0u; i < LP_MR_SLOTS_V1; ++i)
            out_slots[i] = (u.v1.slot[i] <= 2u) ? u.v1.slot[i] : 0u;
        for (unsigned i = LP_MR_SLOTS_V1; i < LP_MR_SLOTS; ++i)
            out_slots[i] = 0u;
        return 1;
    }
    return 0;
}

static void lp_write_file(const uint8_t slots[LP_MR_SLOTS])
{
    lp_mr_file_t f;
    f.magic = LP_FILE_MAGIC;
    f.schema = LP_FILE_SCHEMA;
    for (unsigned i = 0u; i < LP_MR_SLOTS; ++i)
        f.slot[i] = (slots[i] <= 2u) ? slots[i] : 0u;
    f.reserved = 0u;
    f.check = lp_checksum_n(f.slot, LP_MR_SLOTS);

    long fd = lp_svc(LP_SYS_OPENAT, LP_AT_FDCWD, (long)lp_tmp_path,
                     LP_O_WRONLY | LP_O_CREAT | LP_O_TRUNC | LP_O_CLOEXEC, 0600L);
    if (fd < 0)
        return;
    long n = lp_svc(LP_SYS_WRITE, fd, (long)&f, (long)sizeof(f), 0L);
    long synced = lp_svc(LP_SYS_FSYNC, fd, 0L, 0L, 0L);
    long closed = lp_svc(LP_SYS_CLOSE, fd, 0L, 0L, 0L);
    if (n != (long)sizeof(f) || synced != 0L || closed != 0L)
        return;
    if (lp_svc(LP_SYS_RENAMEAT, LP_AT_FDCWD, (long)lp_tmp_path, LP_AT_FDCWD, (long)lp_file_path) != 0L)
        return;
    long dfd = lp_svc(LP_SYS_OPENAT, LP_AT_FDCWD, (long)lp_dir_path, LP_O_RDONLY | LP_O_CLOEXEC, 0L);
    if (dfd >= 0) {
        (void)lp_svc(LP_SYS_FSYNC, dfd, 0L, 0L, 0L);
        (void)lp_svc(LP_SYS_CLOSE, dfd, 0L, 0L, 0L);
    }
}

static void lp_ensure_loaded(void)
{
    if (__atomic_load_n(&g_lp_loaded, __ATOMIC_ACQUIRE))
        return;
    while (__atomic_exchange_n(&g_lp_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    if (!__atomic_load_n(&g_lp_loaded, __ATOMIC_ACQUIRE)) {
        uint8_t tmp[LP_MR_SLOTS];
        int ok = lp_read_file(tmp);
        for (unsigned i = 0u; i < LP_MR_SLOTS; ++i)
            g_lp_slots[i] = (ok && tmp[i] <= 2u) ? tmp[i] : 0u;
        int cur = lp_current_mr_slot();
        if (cur >= 0 && (unsigned)cur < LP_MR_SLOTS) {
            __atomic_store_n(&g_lp_cur_slot, (int32_t)cur, __ATOMIC_RELEASE);
            if (ok)
                __atomic_store_n(&g_log_profile_mode, (uint32_t)g_lp_slots[cur], __ATOMIC_RELEASE);
        } else {
            __atomic_store_n(&g_lp_cur_slot, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_log_profile_mode, 0u, __ATOMIC_RELEASE);
        }
        __atomic_store_n(&g_lp_loaded, 1u, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&g_lp_io_lock, 0u, __ATOMIC_RELEASE);
}

static void lp_persist_slot(int slot_idx, uint8_t mode)
{
    if (slot_idx < 0 || (unsigned)slot_idx >= LP_MR_SLOTS)
        return;
    uint8_t clean = (mode <= 2u) ? mode : 0u;
    lp_ensure_loaded();
    uint8_t snap[LP_MR_SLOTS];
    while (__atomic_exchange_n(&g_lp_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    g_lp_slots[slot_idx] = clean;
    for (unsigned i = 0u; i < LP_MR_SLOTS; ++i)
        snap[i] = g_lp_slots[i];
    lp_write_file(snap);
    __atomic_store_n(&g_lp_io_lock, 0u, __ATOMIC_RELEASE);
}

static void lp_apply_slot(int slot_idx, int force_reload)
{
    if (slot_idx < 0 || (unsigned)slot_idx >= LP_MR_SLOTS)
        return;
    lp_ensure_loaded();
    int32_t prev = __atomic_load_n(&g_lp_cur_slot, __ATOMIC_ACQUIRE);
    if (!force_reload && prev == (int32_t)slot_idx)
        return;
    uint8_t val = 0u;
    while (__atomic_exchange_n(&g_lp_io_lock, 1u, __ATOMIC_ACQUIRE)) {}
    val = g_lp_slots[slot_idx];
    __atomic_store_n(&g_lp_cur_slot, (int32_t)slot_idx, __ATOMIC_RELEASE);
    __atomic_store_n(&g_lp_io_lock, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&g_log_profile_mode, (uint32_t)(val <= 2u ? val : 0u), __ATOMIC_RELEASE);
}

/* ============================================================================
 * 1. ColorGamut_0x9d (PRMID 1439) Leaf Callbacks (.rela.dyn 0x58ff080/88/90)
 * ============================================================================ */

__attribute__((visibility("default")))
uint32_t log_profile_gamut_get(void)
{
    lp_ensure_loaded();
    uint32_t stock = stock_gamut_get();
    if (stock == 2u)
        return 2u; /* "-" when stock PRMID 1439 is in placeholder/sub state */
    uint32_t m = __atomic_load_n(&g_log_profile_mode, __ATOMIC_ACQUIRE);
    if (m == 1u)
        return 3u; /* ARRI LogC3 / AWG3 */
    if (m == 2u)
        return 4u; /* RED Log3G10 / RWG */
    return stock;  /* 0 = S-Gamut3.Cine, 1 = S-Gamut3 */
}

__attribute__((visibility("default")))
void log_profile_gamut_set(uint32_t raw)
{
    lp_ensure_loaded();
    uint32_t new_mode;
    uint32_t stock_raw;
    if (raw == 3u) {
        new_mode = 1u;
        stock_raw = 1u; /* S-Gamut3 carrier */
    } else if (raw == 4u) {
        new_mode = 2u;
        stock_raw = 1u; /* S-Gamut3 carrier */
    } else if (raw <= 1u) {
        new_mode = 0u;
        stock_raw = raw;
    } else {
        stock_gamut_set(2u);
        return;
    }
    __atomic_store_n(&g_log_profile_mode, new_mode, __ATOMIC_RELEASE);
    int cur_slot = lp_current_mr_slot();
    if (cur_slot == 0 || cur_slot == 8)
        lp_persist_slot(cur_slot, (uint8_t)new_mode);
    stock_gamut_set(stock_raw);
    ap_lut_sync_log_profile_live();
}

__attribute__((visibility("default")))
void log_profile_gamut_commit(uint32_t alias)
{
    lp_ensure_loaded();
    uint32_t new_mode;
    uint32_t stock_alias;
    if (alias == LP_ALIAS_ARRI) {
        new_mode = 1u;
        stock_alias = LP_ALIAS_SG3;  /* S-Gamut3 carrier (raw=1) */
    } else if (alias == LP_ALIAS_RED) {
        new_mode = 2u;
        stock_alias = LP_ALIAS_SG3;  /* S-Gamut3 carrier (raw=1) */
    } else if (alias == LP_ALIAS_SG3C) {
        new_mode = 0u;
        stock_alias = LP_ALIAS_SG3C; /* S-Gamut3.Cine (raw=0) */
    } else if (alias == LP_ALIAS_SG3) {
        new_mode = 0u;
        stock_alias = LP_ALIAS_SG3;  /* S-Gamut3 (raw=1) */
    } else {
        stock_gamut_commit(alias);
        return;
    }
    __atomic_store_n(&g_log_profile_mode, new_mode, __ATOMIC_RELEASE);
    int cur_slot = lp_current_mr_slot();
    if (cur_slot == 0 || cur_slot == 8)
        lp_persist_slot(cur_slot, (uint8_t)new_mode);
    stock_gamut_commit(stock_alias);
    ap_lut_sync_log_profile_live();
}

/* ============================================================================
 * 2. Select LUT Built-in Grey-Out & Embed LUT File SL3SG3*.cube Suppression
 * ============================================================================ */

__attribute__((visibility("default")))
int log_profile_select_lut_s709_disabled(void)
{
    if (ap_lut_effective_log_profile() != 0u)
        return 1;
    return stock_select_lut_s709_disabled();
}

__attribute__((visibility("default")))
int log_profile_select_lut_709_800_disabled(void)
{
    if (ap_lut_effective_log_profile() != 0u)
        return 1;
    return stock_select_lut_709_800_disabled();
}

/* Hook at 0x032e1eb8 (bl 0x028f76f8 inside embed_lut_rec 0x32e1e00):
 * When ARRI LogC3 or RED Log3G10 is active and Select LUT is built-in s709(1) or 709(800%)(2),
 * report sel=0 (Log pass-through) so Sony skips embedding bogus SL3SG3*.cube files while User
 * LUTs (sel 3..18) continue embedding seamlessly. */
__attribute__((visibility("default")))
const volatile uint32_t *log_profile_embed_sel_hook(void)
{
    const volatile uint32_t *p = stock_get_select_lut();
    if (p && ap_lut_effective_log_profile() != 0u) {
        uint32_t sel = *p;
        if (sel == 1u || sel == 2u)
            return &lp_zero_sel;
    }
    return p;
}

/* ============================================================================
 * 3. Cold-Boot / STR / MR Save & Recall Persistence Hooks (chained on PH[26])
 * ============================================================================ */

__attribute__((visibility("default")))
void log_profile_bulk4063_hook(uint32_t cmd_id, uint8_t *buf, uint64_t sz)
{
    lp_ensure_loaded();
    int cur = lp_current_mr_slot();
    if (cur >= 0) {
        lp_apply_slot(cur, 0);
    } else {
        __atomic_store_n(&g_lp_cur_slot, -1, __ATOMIC_RELEASE);
        __atomic_store_n(&g_log_profile_mode, 0u, __ATOMIC_RELEASE);
    }
    main_bulk4063_hook(cmd_id, buf, sz);
}

__attribute__((visibility("default")))
void log_profile_set_setting_load_hook(const lp_load_req_t *in, uint32_t *out)
{
    lp_ensure_loaded();
    if (in) {
        int slot_idx = lp_mr_slot_to_idx(in->mode1, in->sub1);
        if (slot_idx >= 0) {
            int is_noop = (in->mode1 == in->mode2 && in->sub1 == in->sub2) ? 1 : 0;
            lp_apply_slot(slot_idx, is_noop ? 0 : 1);
        } else {
            __atomic_store_n(&g_lp_cur_slot, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_log_profile_mode, 0u, __ATOMIC_RELEASE);
        }
    }
    main_35k_set_setting_load(in, out);
}

__attribute__((visibility("default")))
void log_profile_set_setting_save_hook(const lp_save_req_t *in, uint32_t *out)
{
    main_og_set_setting_save(in, out);
    if (!in || !out || *out != 0u)
        return;
    int slot_idx = -1;
    if (in->mr_slot >= 4u && in->mr_slot <= 6u)
        slot_idx = (int)(in->mr_slot - 3u); /* Movie Body MR1..3 -> [1..3] */
    else if (in->mr_slot >= 7u && in->mr_slot <= 9u)
        slot_idx = (int)(in->mr_slot + 2u); /* S&Q Body MR1..3 -> [9..11] */
    else
        return;
    uint32_t m = __atomic_load_n(&g_log_profile_mode, __ATOMIC_ACQUIRE);
    lp_persist_slot(slot_idx, (uint8_t)(m <= 2u ? m : 0u));
}

__attribute__((visibility("default")))
uint32_t log_profile_save_expand_mr_hook(void *self, uint32_t mr_num)
{
    uint32_t rc = main_og_save_expand_mr(self, mr_num);
    if (rc != 0u)
        return rc;
    const volatile uint32_t *sub_p = native_mr_save_sub_get();
    if (!sub_p)
        return rc;
    uint32_t sub = *sub_p;
    int slot_idx = -1;
    if (sub >= 5u && sub <= 8u)
        slot_idx = (int)(sub - 1u); /* Movie Card M1..M4 -> [4..7] */
    else if (sub >= 9u && sub <= 12u)
        slot_idx = (int)(sub + 3u); /* S&Q Card M1..M4 -> [12..15] */
    else
        return rc;
    uint32_t m = __atomic_load_n(&g_log_profile_mode, __ATOMIC_ACQUIRE);
    lp_persist_slot(slot_idx, (uint8_t)(m <= 2u ? m : 0u));
    return rc;
}
