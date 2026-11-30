/* SPDX-License-Identifier: GPL-3.0-only */
/* Penumbra's settings (OBJ_SET) and journeys (OBJ_WORK: the one playing; OBJ_USER: 8 slots), with
 * defaults when one is missing or another firmware's. Part of the unity build (and the host's). */
#include "penumbra.h"

settings_t cfg;
const uint8_t BEND_SEMIS[BEND_RANGES] = {2, 5, 7, 12};

static const uint8_t FX_DEF[EF_N] = {91, 89, 25, 57, 10, 82, 57, 44, 64, 62, 0, 106, 85, 62, 1, 64};
_Static_assert(sizeof(settings_t) == 52u, "format 3's size too: 1.0's settings load");
#define SET_V3_FX 40u                            /* 1.0's FX page (its 8): here */

void settings_defaults(void)
{
    uint8_t *z = (uint8_t *)&cfg;
    uint32_t i;
    for (i = 0; i < sizeof cfg; i++)
        z[i] = 0;
    cfg.magic = SET_MAGIC;
    cfg.format = SET_FORMAT;
    cfg.bpm_x10 = 900;
    cfg.clk_out = 1;
    cfg.clk_in = 1;
    cfg.midi_ch = 1;
    cfg.drone_core = DRONE_SPLIT;
    cfg.autoplay = 1;
    settings_fx_default();
}

int settings_load(void)
{
    union { settings_t s; uint8_t b[sizeof(settings_t)]; } u;
    settings_t s;
    int n = plat_store_load(OBJ_SET, u.b, sizeof u.b), i;
    s = u.s;
    if (n == (int)sizeof s && s.magic == SET_MAGIC && s.format == 3u) {   /* 1.0's: its FX page moves, the new 8 as made */
        for (i = 0; i < EF_N; i++)
            s.fx[i] = i < 8 ? u.b[SET_V3_FX + i] : FX_DEF[i];
        for (i = 0; i < (int)sizeof s.rsv2; i++)
            s.rsv2[i] = 0;
        for (i = 0; i < (int)sizeof s.ctl; i++)
            s.ctl[i] = 0;
        s.knobs = 0;
        s.format = SET_FORMAT;
    } else if (n != (int)sizeof s || s.magic != SET_MAGIC || s.format != SET_FORMAT) {
        settings_defaults();                     /* none, or another firmware's */
        return -1;
    }
    if (s.bpm_x10 < 200 || s.bpm_x10 > 3000)
        s.bpm_x10 = 900;
    if (s.midi_ch > 16)
        s.midi_ch = 1;
    if (s.drone_core > DRONE_SPLIT)
        s.drone_core = DRONE_SPLIT;
    s.bend %= BEND_RANGES;
    s.midi_quiet &= 3u;
    s.sound_lock &= 1u;
    if (s.knobs > 2)
        s.knobs = 0;
    for (i = 0; i < 7; i++)
        s.ctl[i] &= 0x7Fu;
    if (s.usb_full > 2)
        s.usb_full = 0;
    if (s.home_page > 6)
        s.home_page = 0;
    s.loop_out &= 1u;
    for (i = 0; i < EF_N; i++)
        if (s.fx[i] > engine_fx_max(i))
            s.fx[i] = FX_DEF[i];
    cfg = s;
    return 0;
}

int settings_save(void) { return plat_store_save(OBJ_SET, &cfg, sizeof cfg); }

void settings_fx_default(void)
{
    uint32_t v;
    for (v = 0; v < EF_N; v++)
        cfg.fx[v] = FX_DEF[v];
}

void settings_apply(void)
{
    int v;
    eng_clock.bpm = (float)cfg.bpm_x10 / 10.0f;
    eng_clock.send_clock = cfg.clk_out;
    eng_clock.follow = cfg.clk_in;
    engine_midi_ch(cfg.midi_ch);
    engine_midi_notes_out(!(cfg.midi_quiet & 1u));
    engine_midi_loop_out(cfg.loop_out);
    engine_out_loud(cfg.out_loud);
    engine_usb_full(cfg.usb_full);
    engine_drone_core(cfg.drone_core);
    engine_bend_range(BEND_SEMIS[cfg.bend % BEND_RANGES]);
    for (v = 0; v < EF_N; v++)
        engine_fx(v, cfg.fx[v]);
}

/* ------------------------------------------------------------------ journeys --- */
static journey_t jslot[JR_USER] PEN_POOL;
_Static_assert(sizeof(journey_t) * JR_USER <= PLAT_STORE_MAX, "the user journeys fit one object");

static void journey_sane(journey_t *j)          /* a loaded one: every field in range */
{
    int i;
    for (i = 0; i < JR_NAME - 1; i++)
        if (j->name[i] && (j->name[i] < ' ' || j->name[i] > 'Z'))
            j->name[i] = ' ';
    j->name[JR_NAME - 1] = 0;
    j->at %= j->nscenes;
    for (i = 0; i < NMACROS; i++)
        j->macro[i] &= 0x7Fu;
    for (i = 0; i < JR_SCENES; i++) {
        if (j->scene[i].pedal > 12)
            j->scene[i].pedal = 0;
        j->scene[i].room &= 0x7Fu;
        j->scene[i].halo &= 0x7Fu;
        if (j->scene[i].stays >= JR_STAY_N)
            j->scene[i].stays = 0;
        j->scene[i].skip &= 1u;
    }
    for (i = 0; i < JR_DMOTION; i++)
        j->dmotion[i] &= 0x7Fu;
    for (i = 0; i < JR_TIDE; i++)
        j->tide[i] &= 0x7Fu;
    for (i = 0; i < JR_PAN; i++) {
        j->pan[i] &= 0x7Fu;
        j->sway[i] &= 0x7Fu;
    }
    j->sway_rate &= 0x7Fu;
    j->sway_off &= 0x7Fu;
    for (i = 0; i < EV_N * SH_N; i++)
        (&j->shape[0][0])[i] &= 0x7Fu;
    for (i = 0; i < ENG_DRONES * DV_N; i++)
        (&j->dvoice[0][0])[i] &= 0x7Fu;
    for (i = 0; i < JR_VSOUNDS * JR_VS; i++)
        (&j->vsound[0][0])[i] &= 0x7Fu;
    for (i = 0; i < JR_VSOUNDS; i++)
        if (j->vsound[i][VS_BOCT] > 2)
            j->vsound[i][VS_BOCT] = 1;
    j->vcur %= JR_VSOUNDS;
    for (i = 0; i < ENG_DRONES; i++) {
        if (j->dvoice[i][DV_OCT] > 2)
            j->dvoice[i][DV_OCT] = 1;
        if (j->dcycle[i] >= JR_DT_CYC_N)
            j->dcycle[i] = 0;
        if (j->dentry[i] >= JR_DT_ENT_N)
            j->dentry[i] = 0;
        if (j->dhold[i] >= JR_DT_HOLD_N)
            j->dhold[i] = 0;
    }
    j->dswell &= (1u << ENG_DRONES) - 1u;
    if (j->vsing && j->vsing < JR_SING_N)        /* (1.5's one sound singing: into sing) */
        j->sing[JR_SG_HOW][j->vsing_snd % JR_VSOUNDS] = j->vsing;
    j->vsing = j->vsing_snd = 0;
    for (i = 0; i < JR_VSOUNDS; i++) {
        if (j->sing[JR_SG_HOW][i] >= JR_SING_N)
            j->sing[JR_SG_HOW][i] = 0;
        j->sing[JR_SG_PLACE][i] &= 0x7Fu;
        j->sing[JR_SG_DRIFT][i] &= 0x7Fu;
        if (j->sing[JR_SG_OCT][i] > 2)
            j->sing[JR_SG_OCT][i] = 1;
    }
    if (j->bloom_auto >= JR_SING_N)
        j->bloom_auto = 0;
    j->kick[JR_KK_TUNE] %= JR_KTUNE_N;
    j->kick[JR_KK_DRIVE] &= 0x7Fu;
    j->kick[JR_KK_DUCK] &= 0x7Fu;
    if (j->kick[JR_KK_AUTO] >= JR_KA_N)
        j->kick[JR_KK_AUTO] = JR_KA_HAND;
    j->kick_land &= 1u;
    if (j->travel >= JR_TRAVEL_N)
        j->travel = 0;
    for (i = 0; i < JR_SCENES; i++)
        j->scene[i].blend &= 0x7Fu;
    for (i = 0; i < 3; i++)
        j->bloom[i] &= 0x7Fu;
    if (j->bloom[BL_HEIGHT] > 2)
        j->bloom[BL_HEIGHT] = 1;
}

/* 1.2's later betas' journey (format 8) kept one SWAY for every part and PAN 2's switches in what are now
 * RATE and each part's sway: the parts switched on sway by that SWAY, on the tide. Its first beta's (7) had
 * VOX alone swaying (PAN 2's bytes spare). A 1.1 one (6) less PAN and SWAY too, a 1.0 one (5) less ROOM,
 * HALO, the drone's movement and TIDES too (their bytes were spare): its scenes in the FX page's space, the
 * drone moving as it did, TIDES as made; every voice in the middle and nothing swaying. Each as it sounded */
static void journey_upgrade(journey_t *j)
{
    int k;
    if (j->magic != JR_MAGIC || j->format < 5u || j->format >= JR_FORMAT || j->size != sizeof *j)
        return;
    if (j->format == 5u) {
        for (k = 0; k < JR_SCENES; k++)
            j->scene[k].room = j->scene[k].halo = 64;
        jr_motion_default(j);
    }
    if (j->format <= 6u) {
        jr_pan_default(j);
        for (k = 0; k < JR_PAN; k++)
            j->sway[k] = 0;
    } else if (j->format <= 8u) {                /* (9 on: PAN 2 as it is now, kept) */
        const uint8_t all = j->sway_rate;        /* (the one SWAY) */
        for (k = 0; k < JR_PAN; k++)
            j->sway[k] = (j->format == 7u ? k == 1 : j->sway[k] != 0) ? all : 0;   /* (7: VOX alone) */
        if (j->format == 7u)
            j->sway_off = 0;
        j->sway_rate = 0;
    }
    if (j->format <= 9u)
        jr_sing_default(j);                      /* (9 and before: the singers' places in the middle, as is) */
    if (j->format <= 10u) {
        jr_kick_default(j);                      /* (10 and before: the kick as it was, by hand, no landing) */
        j->kick[JR_KK_AUTO] = JR_KA_HAND;
        j->kick_land = 0;
    }
    if (j->format <= 11u)
        for (k = 0; k < JR_SCENES; k++)          /* (11 and before: each scene as TRAVELS says, all of them playing;
                                                  * their bytes were 0.15's, so cleared) */
            j->scene[k].stays = j->scene[k].skip = 0;
    {   /* (12 and before: widened, journey_widen's; the drone voices' timing as before, and the spare, 0) */
        uint8_t *z = (uint8_t *)j;
        uint32_t i;
        for (i = JR_SIZE_12; i < sizeof *j; i++)
            z[i] = 0;
    }
    j->format = JR_FORMAT;
}

/* a journey's bytes as kept (n of them at p) into a journey_t: format 13's as they are; JR_SIZE_12's (formats 5 ..
 * 12: the same fields, fewer of them) widened, the rest 0 and its size this format's, for journey_upgrade. 0 done,
 * -1 neither (nothing written) */
static int journey_widen(journey_t *dst, const uint8_t *p, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint32_t i;
    if (n != sizeof *dst && n != JR_SIZE_12)
        return -1;
    if (d + n <= p || p + n <= d) {
        for (i = 0; i < n; i++)
            d[i] = p[i];
    } else if (d < p) {
        for (i = 0; i < n; i++)
            d[i] = p[i];
    } else {
        for (i = n; i-- > 0;)                    /* (in place, further on: from the end) */
            d[i] = p[i];
    }
    for (i = n; i < sizeof *dst; i++)
        d[i] = 0;
    if (n == JR_SIZE_12 && dst->size == JR_SIZE_12)
        dst->size = (uint16_t)sizeof *dst;
    return 0;
}

/* the journey playing (OBJ_WORK): the journey, then its A/B (1.0's: the journey alone, no A/B) */
sound_ab_t sound_ab;
typedef struct {
    journey_t j;
    sound_ab_t ab;
} work_t;
static work_t work_buf PEN_POOL;
_Static_assert(sizeof(work_t) <= PLAT_STORE_MAX, "the journey playing and its A/B fit one object");
static void sound_sane(jr_sound_t *s)              /* every value 0..127, the switches in range */
{
    uint8_t *p = (uint8_t *)s;
    uint32_t k;
    for (k = 0; k < sizeof *s; k++)
        p[k] &= 0x7Fu;
    for (k = 0; k < JR_DRONES; k++)
        if (s->dvoice[k][DV_OCT] > 2)
            s->dvoice[k][DV_OCT] = 1;
    for (k = 0; k < JR_VSOUNDS; k++)
        if (s->vsound[k][VS_BOCT] > 2)
            s->vsound[k][VS_BOCT] = 1;
    if (s->bloom[BL_HEIGHT] > 2)
        s->bloom[BL_HEIGHT] = 1;
    s->dswell &= (1u << ENG_DRONES) - 1u;
    s->vcur %= JR_VSOUNDS;
}

int journey_load_work(void)
{
    journey_t *j = &work_buf.j;
    int n = plat_store_load(OBJ_WORK, &work_buf, sizeof work_buf), ab = 0;
    uint8_t *z = (uint8_t *)&sound_ab;
    uint32_t k;
    for (k = 0; k < sizeof sound_ab; k++)
        z[k] = 0;
    if (n == (int)(JR_SIZE_12 + sizeof(sound_ab_t))) {   /* 1.1 .. 1.12's: the journey JR_SIZE_12 long, its A/B after */
        const uint8_t *s = (const uint8_t *)&work_buf + JR_SIZE_12;
        uint8_t *d = (uint8_t *)&work_buf.ab;
        for (k = sizeof(sound_ab_t); k-- > 0;)  /* (further on: from the end) */
            d[k] = s[k];
        journey_widen(j, (const uint8_t *)j, JR_SIZE_12);
        n = (int)sizeof work_buf;
    } else if (n == (int)JR_SIZE_12) {           /* 1.0's: the journey alone */
        journey_widen(j, (const uint8_t *)j, JR_SIZE_12);
        n = (int)sizeof(journey_t);
    }
    ab = n == (int)sizeof work_buf;
    if (n == (int)sizeof(journey_t) || ab)
        journey_upgrade(j);
    if ((n != (int)sizeof(journey_t) && !ab) || !jr_valid(j)) {
        journey_open_preset(journey_first);       /* none, or not this format: a new unit's journey plays */
        return -1;
    }
    journey_sane(j);
    if (ab) {                                     /* its A/B */
        sound_ab = work_buf.ab;
        sound_ab.have &= 3u;
        sound_ab.t &= 0x7Fu;
        sound_sane(&sound_ab.a);
        sound_sane(&sound_ab.b);
    }
    eng_jr = *j;                                  /* (before the audio starts, or between its blocks: bytes) */
    engine_journey_loaded();
    return 0;
}

/* the loop (OBJ_LOOP): kept with the journey playing, so a session survives a power cut */
static uint8_t lp_buf[LP_SAVE_MAX] __attribute__((aligned(4))) PEN_POOL;
_Static_assert(sizeof lp_buf <= PLAT_STORE_MAX, "the loop fits one object");
int loop_load_work(void)
{
    int n = plat_store_load(OBJ_LOOP, lp_buf, sizeof lp_buf);
    return n > 0 ? engine_looper_load(lp_buf, (uint32_t)n) : -1;
}
int loop_save_work(void)                          /* 1: not now (recording) */
{
    uint32_t n = engine_looper_save(lp_buf, sizeof lp_buf);
    if (!n)
        return 1;
    return plat_store_save(OBJ_LOOP, lp_buf, n);
}

int journey_save_work(void)
{
    work_buf.j = eng_jr;
    work_buf.ab = sound_ab;
    return plat_store_save(OBJ_WORK, &work_buf, sizeof work_buf);
}

/* the sound library (OBJ_SOUNDS): 8 sounds, each one a journey's sound without its scenes */
#define SND_MAGIC 0x31444E53u                    /* "SND1" */
typedef struct {
    uint32_t magic;
    uint8_t used[SND_SLOTS];
    jr_sound_t s[SND_SLOTS];
} sound_lib_t;
static sound_lib_t slib PEN_POOL;
_Static_assert(sizeof(sound_lib_t) <= PLAT_STORE_MAX, "the sound library fits one object");
int sound_slots_load(void)
{
    int i, n = plat_store_load(OBJ_SOUNDS, &slib, sizeof slib);
    if (n != (int)sizeof slib || slib.magic != SND_MAGIC) {
        uint8_t *z = (uint8_t *)&slib;
        uint32_t k;
        for (k = 0; k < sizeof slib; k++)
            z[k] = 0;
        slib.magic = SND_MAGIC;
        return -1;
    }
    for (i = 0; i < SND_SLOTS; i++) {
        slib.used[i] = slib.used[i] == 1u;
        sound_sane(&slib.s[i]);
    }
    return 0;
}
int sound_slot_used(int slot) { return slot >= 0 && slot < SND_SLOTS && slib.used[slot]; }
const jr_sound_t *sound_slot(int slot) { return sound_slot_used(slot) ? &slib.s[slot] : 0; }
int sound_slot_save(int slot)
{
    if (slot < 0 || slot >= SND_SLOTS)
        return -1;
    slib.magic = SND_MAGIC;
    jr_sound_get(&eng_jr, &slib.s[slot]);
    slib.used[slot] = 1;
    return plat_store_save(OBJ_SOUNDS, &slib, sizeof slib);
}
int sound_slots_clear(void)                       /* (RESET SOUND: the library empty, as a new unit's) */
{
    uint8_t *z = (uint8_t *)&slib;
    uint32_t k;
    for (k = 0; k < sizeof slib; k++)
        z[k] = 0;
    slib.magic = SND_MAGIC;
    return plat_store_save(OBJ_SOUNDS, &slib, sizeof slib);
}
int journey_slots_clear(void)                     /* (RESET SOUND: the user slots empty) */
{
    uint8_t *z = (uint8_t *)jslot;
    uint32_t k;
    for (k = 0; k < sizeof jslot; k++)
        z[k] = 0;
    return plat_store_save(OBJ_USER, jslot, sizeof jslot);
}

int journey_slots_load(void)
{
    int i, n = plat_store_load(OBJ_USER, jslot, sizeof jslot);
    uint8_t *z = (uint8_t *)jslot;
    uint32_t k;
    if (n == (int)(JR_SIZE_12 * JR_USER)) {      /* 1.12 and before: each JR_SIZE_12 long, widened in place from the
                                                  * last (each one's new place is at or past its old) */
        for (i = JR_USER; i-- > 0;)
            journey_widen(&jslot[i], z + (uint32_t)i * JR_SIZE_12, JR_SIZE_12);
        n = (int)sizeof jslot;
    }
    if (n != (int)sizeof jslot) {
        for (k = 0; k < sizeof jslot; k++)
            z[k] = 0;
        return -1;
    }
    for (i = 0; i < JR_USER; i++)
        journey_upgrade(&jslot[i]);
    for (i = 0; i < JR_USER; i++)
        if (jr_valid(&jslot[i]))
            journey_sane(&jslot[i]);
    return 0;
}

int journey_slot_used(int slot) { return slot >= 0 && slot < JR_USER && jr_valid(&jslot[slot]); }
const char *journey_slot_name(int slot) { return journey_slot_used(slot) ? jslot[slot].name : "EMPTY"; }
const journey_t *journey_slot(int slot) { return journey_slot_used(slot) ? &jslot[slot] : 0; }

int journey_slot_save(int slot)
{
    if (slot < 0 || slot >= JR_USER)
        return -1;
    jslot[slot] = eng_jr;
    if (!jslot[slot].name[0] || !journey_slot_used(slot)) {
        jslot[slot].magic = JR_MAGIC;
        jslot[slot].format = JR_FORMAT;
        jslot[slot].size = (uint16_t)sizeof(journey_t);
    }
    {   /* named after its slot: USER 1 .. USER 8 */
        char *q = jslot[slot].name;
        const char *u = "USER ";
        int k = 0;
        while (*u)
            q[k++] = *u++;
        q[k++] = (char)('1' + slot);
        while (k < JR_NAME)
            q[k++] = 0;
    }
    return plat_store_save(OBJ_USER, jslot, sizeof jslot);
}

/* a journey from the site's journey editor (backup.c's JOURNEY): upgraded if older, every field in range, then
 * into the user slot (saved; its name its own, else USER N) or, slot < 0, playing now (A/B and the loop as they
 * are). 0 done, 1 not a journey this firmware takes, 2 not saved */
int journey_put(int slot, const void *src, uint32_t n)
{
    journey_t j;
    if (journey_widen(&j, (const uint8_t *)src, n))
        return 1;
    journey_upgrade(&j);
    if (!jr_valid(&j) || slot >= JR_USER)
        return 1;
    journey_sane(&j);
    j.at = 0;
    if (!j.name[0] || j.name[0] == ' ') {
        const char *u = slot < 0 ? "JOURNEY" : "USER ";
        int k = 0;
        while (*u)
            j.name[k++] = *u++;
        if (slot >= 0)
            j.name[k++] = (char)('1' + slot);
        while (k < JR_NAME)
            j.name[k++] = 0;
    }
    if (slot < 0) {
        j.mode = eng_jr.mode;
        eng_jr = j;
        engine_journey_loaded();
        return 0;
    }
    jslot[slot] = j;
    return plat_store_save(OBJ_USER, jslot, sizeof jslot) ? 2 : 0;
}

int journey_slot_open(int slot)
{
    if (!journey_slot_used(slot))
        return -1;
    eng_jr = jslot[slot];
    eng_jr.at = 0;
    engine_journey_loaded();
    return 0;
}

/* a backup's part, before it is saved (backup.c): one this firmware loads as it is or upgrades, never one
 * that would load as the defaults. The user slots may be empty; the journey playing may be 1.0's, alone */
int store_check(uint32_t obj, const void *src, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)src;
    union { journey_t j; uint8_t b[sizeof(journey_t)]; } u;
    uint32_t k, i, cnt, stride;
    if (obj == OBJ_SET) {
        union { settings_t s; uint8_t b[sizeof(settings_t)]; } s;
        if (n != sizeof s.b)
            return -1;
        for (k = 0; k < n; k++)
            s.b[k] = p[k];
        return s.s.magic == SET_MAGIC && (s.s.format == 3u || s.s.format == SET_FORMAT) ? 0 : -1;
    }
    if (obj == OBJ_LOOP)
        return looper_check(src, n);
    if (obj == OBJ_SOUNDS) {
        uint32_t m = 0;
        for (k = 0; k < 4u && n >= 4u; k++)
            m |= (uint32_t)p[k] << (8u * k);
        return n == sizeof(sound_lib_t) && m == SND_MAGIC ? 0 : -1;
    }
    if (obj == OBJ_WORK && (n == sizeof(journey_t) || n == sizeof(work_t)))
        cnt = 1, stride = sizeof(journey_t);
    else if (obj == OBJ_WORK && (n == JR_SIZE_12 || n == JR_SIZE_12 + sizeof(sound_ab_t)))
        cnt = 1, stride = JR_SIZE_12;             /* (1.12 and before's: widened when loaded) */
    else if (obj == OBJ_USER && n == sizeof jslot)
        cnt = JR_USER, stride = sizeof(journey_t);
    else if (obj == OBJ_USER && n == JR_SIZE_12 * JR_USER)
        cnt = JR_USER, stride = JR_SIZE_12;
    else
        return -1;
    for (i = 0; i < cnt; i++) {
        journey_widen(&u.j, p + i * stride, stride);
        if (obj == OBJ_USER && u.j.magic != JR_MAGIC)
            continue;                                /* (an empty slot) */
        journey_upgrade(&u.j);
        if (!jr_valid(&u.j))
            return -1;
    }
    return 0;
}

/* a new unit's journey: TOTALITY, the one that plays itself (the tests set another) */
uint8_t journey_first = JR_PRESETS - 1;

void journey_open_preset(int i)
{
    journey_t j;
    jr_preset(i, &j);
    j.mode = eng_jr.mode;
    if (jr_preset_ab(i, &sound_ab.a, &sound_ab.b)) {   /* one with two sounds of its own: at its first scene's
                                                        * place between them */
        sound_ab.have = 3u;
        sound_ab.t = j.scene[0].blend;
    }
    eng_jr = j;
    engine_journey_loaded();
}
