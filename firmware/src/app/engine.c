/* SPDX-License-Identifier: GPL-3.0-only */
/* Penumbra's audio engine; see engine.h. */
#include "engine.h"
#include "plat.h"
#include "../dsp/drone.h"
#include "../dsp/vox.h"
#include "../dsp/pulse.h"
#include "../dsp/texture.h"
#include "../dsp/fxbus.h"
#include "../dsp/master.h"
#include "../dsp/fastmath.h"
#include "balance.h"

#define POOL PEN_POOL

/* ---------------------------------------------------------------- state --- */
tclock_t eng_clock;
volatile uint16_t eng_level;
volatile uint32_t eng_steps;
uint32_t eng_out_clips;

static drone_t dn POOL;
static vox_t vox POOL;
static pulse_t pulse POOL;
static texture_t tex POOL;
volatile uint32_t eng_kicks;
journey_t eng_jr;
static jrun_t jr;
const jrun_t *engine_jr(void) { return &jr; }
static looper_t lp POOL;
const looper_t *engine_looper_state(void) { return &lp; }
uint32_t engine_looper_save(void *dst, uint32_t max)   /* (a copy the ISR may change under: again, if it did) */
{
    uint32_t tries, e, n;
    for (tries = 0; tries < 3u; tries++) {
        e = lp.edits;
        __asm__ volatile("" ::: "memory");
        n = looper_save(&lp, dst, max);
        __asm__ volatile("" ::: "memory");
        if (e == lp.edits)
            return n;
    }
    return 0;
}
int engine_looper_load(const void *src, uint32_t n) { return looper_load(&lp, src, n); }
static fxbus_t fx POOL;
static master_t mst;
#define DLY_LEN 66150                            /* 1.5 s */
static int16_t dly_buf[DLY_LEN] POOL;
static int16_t rv_buf[SV_TOTAL] POOL, rv_ps[SV_PS_LEN] POOL;
static float swarm_l[SWARM_LEN] POOL, swarm_r[SWARM_LEN] POOL;

_Static_assert(ENG_DRONES == DRONE_VOICES, "engine.h names the drone voices");
/* a 256-frame block is 5.805 ms, 139,320 ticks of 24 MHz (the benchmark's 100 %; 0.7-beta's overflowed) */
_Static_assert(PLAT_TICKS_PER_BLOCK(256) == 139319u, "the block's budget in 24 MHz ticks");

/* the voices' places in the mix */
enum { P_DRONE, P_VOX, P_PULSE, P_TEX, P_BLOOM, NPARTS };   /* (BLOOM: PULSE's, on its own pair) */

/* ------------------------------------------------------------ benchmark --- */
/* each stage's 24 MHz ticks this block; summed over a second (acc), then published (pub) for the
 * main loop, which copies it when the serial moves (and again if it moved while copying) */
static uint32_t st_t[ST_N];
static struct {
    float sum[ST_N], budget;
    uint16_t peak[ST_N];
    uint32_t blocks, frames;
} acc;
static bench_t pub;
static volatile uint32_t pub_serial;
static const char *const ST_NAME[ST_N] = {"CTRL", "DRONE 1", "DRONE 2", "DRN BUS", "VOX", "PULSE",
                                          "TEXTURE", "FX WET", "WAIT", "OUTPUT", "CORE 1", "CORE 2"};
const char *engine_stage_name(int st) { return st >= 0 && st < ST_N ? ST_NAME[st] : ""; }

uint32_t engine_bench(bench_t *out)
{
    uint32_t s, tries;
    for (tries = 0; tries < 4u; tries++) {
        s = pub_serial;
        *out = pub;
        if (s == pub_serial)
            break;
    }
    return s;
}

static volatile uint8_t drone_core = DRONE_SPLIT; /* whose the drone voices are */
static void bench_block(uint32_t n)
{
    float budget = (float)PLAT_TICKS_PER_BLOCK(n);
    uint32_t k;
    for (k = 0; k < ST_N; k++) {
        uint32_t p10 = (uint32_t)((float)st_t[k] * 1000.0f / budget);
        acc.sum[k] += (float)st_t[k];
        if (p10 > acc.peak[k])
            acc.peak[k] = (uint16_t)(p10 > 65535u ? 65535u : p10);
    }
    acc.budget += budget;
    acc.blocks++;
    acc.frames += n;
    if (acc.frames >= 44100u) {                  /* a second: publish, start again */
        for (k = 0; k < ST_N; k++) {
            pub.avg[k] = (uint16_t)(acc.sum[k] * 1000.0f / acc.budget + 0.5f);
            pub.peak[k] = acc.peak[k];
            acc.sum[k] = 0.0f;
            acc.peak[k] = 0;
        }
        pub.blocks = acc.blocks;
        pub.two_cores = (uint8_t)plat_cpu2_on();
        pub.drone_core = drone_core;
        acc.budget = 0.0f;
        acc.blocks = acc.frames = 0;
        __asm__ volatile("" ::: "memory");
        pub_serial++;
    }
}

/* ------------------------------------------------------- overload guard --- */
/* past the CPU (a block over 92%, or 85% on average) the drone voices fade down to two oscillators
 * each; after 3 s back under 65% they return. Off during the load test, which measures the full cost */
#define GUARD_ON_LAST 92u
#define GUARD_ON_AVG 85u
#define GUARD_OFF 65u
#define GUARD_CALM_FRAMES (3u * 44100u)
static uint8_t guard_on, guard_applied, guard_enabled = 1;
static uint32_t guard_avg_q8, guard_calm;
volatile uint32_t eng_guard_count;
int engine_guard_active(void) { return guard_on; }
void engine_load(uint32_t pct, uint32_t frames)
{
    guard_avg_q8 = (guard_avg_q8 * 15u + pct * 256u) / 16u;
    if (!guard_enabled) {
        guard_on = 0;
        guard_calm = 0;
    } else if (!guard_on) {
        if (pct > GUARD_ON_LAST || guard_avg_q8 > GUARD_ON_AVG * 256u) {
            guard_on = 1;
            guard_calm = 0;
            eng_guard_count++;
        }
    } else if (pct >= GUARD_OFF || guard_avg_q8 >= GUARD_OFF * 256u) {
        guard_calm = 0;
    } else if ((guard_calm += frames) >= GUARD_CALM_FRAMES) {
        guard_on = 0;
    }
}
static void guard_apply(void)
{
    if (guard_on == guard_applied)
        return;
    guard_applied = guard_on;
    drone_set_lite(&dn, guard_on);
}

/* ------------------------------------------------------- command queue --- */
/* uint32 commands, single producer (main loop) / single consumer (audio ISR): type:4 | a:8 | b:8 | c:12 */
enum { C_DRONE_KEY, C_TEST, C_MIDI_CH, C_PULSE, C_WHITE, C_LOOPER, C_TRAVEL, C_LOADED,
       C_PERF, C_FX, C_FREEZE, C_MORPH, C_BRANGE, C_MIDIOUT, C_LPLAYER, C_SWAP };   /* (four bits: all sixteen) */
#define CQ 256u
static uint32_t cq[CQ];
static volatile uint32_t cq_w, cq_r;
static void cq_put(uint32_t type, uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t w = cq_w;
    if (w - cq_r >= CQ)
        return;                                  /* full: dropped (nothing queued here is a flood) */
    cq[w % CQ] = (type << 28) | ((a & 0xFFu) << 20) | ((b & 0xFFu) << 12) | (c & 0xFFFu);
    __asm__ volatile("" ::: "memory");
    cq_w = w + 1;
}
void engine_drone_key(int voice) { cq_put(C_DRONE_KEY, (uint32_t)voice, 0, 0); }
static volatile uint8_t vox_sounding;
int engine_vox_sounding(void) { return vox_sounding; }
int engine_vox_sounds(void)                      /* (tests) the VOX sounds with a note held now (bit s) */
{
    int i, m = 0;
    for (i = 0; i < VOX_VOICES; i++)
        if (vox.v[i].gate)
            m |= 1 << vox.v[i].snd;
    return m;
}
static volatile uint8_t testing;
void engine_load_test(int on) { cq_put(C_TEST, (uint32_t)(on != 0), 0, 0); }
int engine_load_testing(void) { return testing; }
void engine_midi_ch(int ch) { cq_put(C_MIDI_CH, (uint32_t)ch, 0, 0); }
void engine_pulse(int which, int vel) { cq_put(C_PULSE, (uint32_t)which, 0, (uint32_t)vel); }
void engine_white_key(int w, int down, int oct) { cq_put(C_WHITE, (uint32_t)w, (uint32_t)(down != 0), (uint32_t)(oct + 8)); }
void engine_looper(int op) { cq_put(C_LOOPER, (uint32_t)op, 0, 0); }
void engine_loop_layer(int layer, int field, int value) { cq_put(C_LPLAYER, (uint32_t)layer, (uint32_t)field, (uint32_t)value); }
void engine_freeze(void) { cq_put(C_FREEZE, 0, 0, 0); }
void engine_morph(int detents) { cq_put(C_MORPH, 0, 0, (uint32_t)(detents + 2048)); }
void engine_bend_range(int semitones) { cq_put(C_BRANGE, (uint32_t)semitones, 0, 0); }
static float bend_range = 2.0f, midi_bend;      /* semitones either way; MIDI's bend now, semitones */
void engine_travel(int scene) { cq_put(C_TRAVEL, (uint32_t)scene, 0, 0); }
void engine_scene_swap(int a, int b) { cq_put(C_SWAP, (uint32_t)a, (uint32_t)b, 0); }
void engine_journey_loaded(void) { cq_put(C_LOADED, 0, 0, 0); }
void engine_perf(int i, int value) { cq_put(C_PERF, (uint32_t)i, 0, (uint32_t)(value + 128)); }
void engine_fx(int i, int value) { cq_put(C_FX, (uint32_t)i, 0, (uint32_t)value); }
void engine_midi_send(int status, int d1, int d2) { cq_put(C_MIDIOUT, (uint32_t)status, (uint32_t)d1, (uint32_t)d2); }
static float duck_env, duck_g = 1.0f;           /* DUCK: each kick's dip, falling (~0.35 s); the gain on the rest */
static uint8_t land_cur = 0xFFu;                 /* the scene whose key is in, as last seen (0xFF: none yet) */
static void hit(int which, float vel)            /* (ISR) a PULSE hit; the kicks are counted for the screen */
{
    pulse_hit(&pulse, which, vel);
    if (which == PULSE_KICK) {
        eng_kicks++;
        if (vel > duck_env)
            duck_env = vel;
    }
}
int engine_drone_on(int voice) { return voice >= 0 && voice < DRONE_VOICES && dn.v[voice].on; }
float engine_drone_level(int voice)
{
    return voice >= 0 && voice < DRONE_VOICES && dn.v[voice].level > 0.0f ? fm_minf(dn.v[voice].amp / dn.v[voice].level, 1.0f) : 0.0f;
}

/* --------------------------------------------------------------- the scene --- */
/* the test scene, after the prototype's "Cinematic" (drone-proto/drone.html, in the history up to 1.0): an A minor drone (root,
 * fifth, octave, minor third, high octave on DR1-DR5; the prototype's second fifth went with the sixth
 * voice), each voice a little off true like a Solar tuned by ear, spread across the field; VOX a soft
 * pad of two saws; all of it into a long shimmering reverb and a worn ping-pong tape delay, dotted
 * quarters */
static const float MIX_BASE[NPARTS] = {1.0f, 0.57f, 0.9f, 1.0f, 0.8f};   /* VOX 3 dB under 0.10's */
static float mix_level[NPARTS] = {1.0f, 0.57f, 0.9f, 1.0f, 0.8f}, mix_rev[NPARTS], mix_dly[NPARTS];
static float rev_base[NPARTS], dly_base[NPARTS], space_k = 1.0f;
static float pan_pot[NPARTS] = {64.0f, 64.0f, 64.0f, 64.0f, 64.0f};   /* PAN, the tide's sway in it (conduct) */

/* the FX page's settings (settings.c keeps them; they come here as commands), the hands' moves on top */
static int16_t perf[PF_N];
#define EF_NONE 0xFF                             /* (WARP's range: the engine's own, not the bus's) */
static const uint8_t EF_PARAM[EF_N] = {FX_RV_DECAY, FXX_RV_SIZE, FXX_RV_SHIMMER, FX_RV_TONE, FX_DL_TIME, FX_DL_FDBK,
                                       FX_DL_TONE, FX_DL_WEAR, FXX_RV_MOD, FX_RV_HPF, FXX_RV_INTERVAL, FX_RV_LEVEL,
                                       FX_DL_LEVEL, FX_DL_HPF, FX_DL_PING, EF_NONE};
static const uint8_t EF_EXT[EF_N] = {0, 1, 1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0};
static uint8_t fx_set[EF_N] = {91, 89, 25, 57, 10, 82, 57, 44, 64, 62, 0, 106, 85, 62, 1, 64};
static const param_t *ef_param(int i)            /* the bus's description of a setting (0: WARP's) */
{
    if (i < 0 || i >= EF_N || EF_PARAM[i] == EF_NONE)
        return 0;
    return EF_EXT[i] ? fxbus_ext_param(EF_PARAM[i]) : fxbus_param(EF_PARAM[i]);
}
int engine_fx_max(int i) { return ef_param(i) ? ef_param(i)->max : 127; }
const char *engine_fx_value_name(int i, int value)
{
    const param_t *p = ef_param(i);
    return p && p->names && value >= 0 && value <= p->max ? p->names[value] : 0;
}
static void fx_apply(int i)
{
    if (i < 0 || i >= EF_N || EF_PARAM[i] == EF_NONE)
        return;
    if (EF_EXT[i])
        fxbus_ext_set(&fx, EF_PARAM[i], fx_set[i]);
    else
        fxbus_set(&fx, EF_PARAM[i], fx_set[i]);
}
static void voice_level(int v, int lv)          /* LEVEL into the mix: 100 is as made, the square law */
{
    static const uint8_t PART[EV_N] = {P_DRONE, P_VOX, P_PULSE, P_TEX};
    float l = (float)lv * (1.0f / 100.0f);
    mix_level[PART[v]] = MIX_BASE[PART[v]] * l * l;
    if (v == EV_PULSE)                           /* (the bloom with the kick: PULSE's LEVEL) */
        mix_level[P_BLOOM] = MIX_BASE[P_BLOOM] * l * l;
}

static void scene_default(void)
{
    static const uint8_t NOTE[DRONE_VOICES] = {24, 31, 36, 39, 48};       /* 0 +7 +12 +15 +24 */
    static const uint8_t FINE[DRONE_VOICES] = {64, 61, 66, 60, 67};       /* 0 -4 +3 -7 +5 cents */
    static const uint8_t PAN[DRONE_VOICES] = {64, 38, 89, 26, 102};
    int v, i;
    for (v = 0; v < DRONE_VOICES; v++) {
        for (i = 0; i < DN_NPARAMS; i++)
            drone_set(&dn, v, i, drone_param(v, i)->def);
        drone_set(&dn, v, DN_NOTE, NOTE[v]);
        drone_set(&dn, v, DN_FINE, FINE[v]);
        drone_set(&dn, v, DN_PAN, PAN[v]);
    }
    drone_set(&dn, 4, DN_SPREAD, 30);            /* the high octave: a wider, shimmering cluster */
    for (i = 0; i < DB_NPARAMS; i++)
        drone_set(&dn, DRONE_KIT, i, drone_param(DRONE_KIT, i)->def);
    for (i = 0; i < VX_NPARAMS; i++)
        vox_set(&vox, i, vox_param(i)->def);
    for (i = 0; i < PL_NPARAMS; i++)
        pulse_set(&pulse, i, pulse_param(i)->def);
    pulse_root(&pulse, 33);                      /* the kick on the drone's root, A1 */
    for (i = 0; i < TX_NPARAMS; i++)
        texture_set(&tex, i, texture_param(i)->def);
    for (i = 0; i < fxbus_nparams(); i++)
        fxbus_set(&fx, i, fxbus_param(i)->def);
    for (i = 0; i < fxbus_ext_nparams(); i++)
        fxbus_ext_set(&fx, i, fxbus_ext_param(i)->def);
    for (i = 0; i < EF_N; i++)                   /* (1/4. delay, long and worn: the FX page's) */
        fx_apply(i);
    for (v = 0; v < NPARTS; v++) {
        rev_base[v] = 64.0f / 127.0f;
        dly_base[v] = 41.0f / 127.0f;
    }
    rev_base[P_VOX] = 104.0f / 127.0f;           /* VOX far back, most of it the shimmer's */
    dly_base[P_VOX] = 52.0f / 127.0f;
    rev_base[P_PULSE] = 12.0f / 127.0f;          /* the kick dry and close, a breath of room; no echo */
    dly_base[P_PULSE] = 0.0f;
    rev_base[P_TEX] = 70.0f / 127.0f;            /* the wind far off */
    dly_base[P_TEX] = 20.0f / 127.0f;
    rev_base[P_BLOOM] = 96.0f / 127.0f;          /* the bloom deep in the reverb, a little echo */
    dly_base[P_BLOOM] = 28.0f / 127.0f;
    for (v = 0; v < NPARTS; v++) {
        mix_rev[v] = rev_base[v];
        mix_dly[v] = dly_base[v];
    }
    for (v = 0; v < EV_N; v++)
        voice_level(v, eng_jr.shape[v][SH_LEVEL]);
}

/* ------------------------------------------------------------- the journey --- */
/* what the journey plays goes out to the voices here (audio ISR) */
static void hit(int which, float vel);
/* a drone voice's note: the journey's, in the octave its black key's OCTAVE puts it (in the voice's
 * range, 9 .. 69: an octave in where it would leave it) */
static int dn_note[DRONE_VOICES] = {33, 40, 45, 48, 57};
static void drone_note_apply(int v)
{
    int m = dn_note[v] + 12 * ((int)(eng_jr.dvoice[v][DV_OCT] > 2 ? 1 : eng_jr.dvoice[v][DV_OCT]) - 1);
    while (m > 69)
        m -= 12;
    while (m < 9)
        m += 12;
    drone_set(&dn, v, DN_NOTE, m - 9);           /* (ROOT A1: NOTE 24 = 33) */
}
static void js_drone_note(void *x, int v, int midi)
{
    (void)x;
    if (v < 0 || v >= DRONE_VOICES)
        return;
    dn_note[v] = midi;
    drone_note_apply(v);
}
static void js_drone_latch(void *x, uint32_t m)
{
    int v;
    (void)x;
    for (v = 0; v < DRONE_VOICES; v++)
        if ((m >> v & 1u) && !dn.v[v].on)
            drone_trigger(&dn, v, 1.0f);
}
static void js_drone_release(void *x)
{
    int v;
    (void)x;
    for (v = 0; v < DRONE_VOICES; v++)
        if (dn.v[v].on)
            drone_trigger(&dn, v, 1.0f);         /* (latched: the key again lets it fall) */
}
/* a drone voice's key, or the journey: drone_trigger, and a swell with HOLDS bars stays up that long from now
 * (at the tempo now), so it falls on a bar line */
static void drone_hit(int v)
{
    const int h = JR_DT_HOLD[eng_jr.dhold[v % DRONE_VOICES] % JR_DT_HOLD_N];
    drone_trigger(&dn, v, 1.0f);
    if (h && dn.v[v].pot[DN_MODE] == DN_MODE_SWELL && dn.v[v].on)
        dn.v[v].hold_left = (int32_t)((float)h * 4.0f * 60.0f / fm_maxf(tclock_tempo(&eng_clock), 20.0f) * 44100.0f);
}
static void js_drone_drop(void *x, int v)         /* a latched voice lets go (its HOLDS) */
{
    (void)x;
    if (v >= 0 && v < DRONE_VOICES && dn.v[v].on && dn.v[v].pot[DN_MODE] == DN_MODE_HOLD)
        drone_trigger(&dn, v, 1.0f);
}
static void js_drone_swell(void *x, int v)
{
    (void)x;
    if (v < 0 || v >= DRONE_VOICES || !(eng_jr.dswell >> v & 1u))
        return;
    if (dn.v[v].pot[DN_MODE] != DN_MODE_SWELL)    /* (the clock's first step at power-on comes before the sound
                                                   * is applied: the journey's word is the one that counts) */
        drone_set(&dn, v, DN_MODE, DN_MODE_SWELL);
    drone_hit(v);
}
/* whose a VOX note is (vox.h's owner): the same note of two owners is two voices, and only its owner lets
 * it go (a key let go does not end the loop's same note) */
enum { OWN_HANDS, OWN_SING, OWN_LOOP };          /* (the loop's: OWN_LOOP + its layer) */
static int vox_on(int midi, int vel, int snd, int owner);
volatile uint8_t eng_sung;                       /* (tests) the sounds that have sung a note (bit s) */
static uint8_t sing_note[JR_VSOUNDS];             /* each sound's note singing (its octave in it) */
static void js_sing(void *x, int midi, int vel, int snd)   /* VOX singing by itself: not the looper's, not MIDI's */
{
    (void)x;
    if (testing)
        return;
    if (vel)
    {
        const int oct = eng_jr.sing[JR_SG_OCT][snd % JR_VSOUNDS], m = midi + 12 * (oct - 1);
        eng_sung |= (uint8_t)(1u << (snd & 7));
        sing_note[snd % JR_VSOUNDS] = (uint8_t)(m < 0 ? m + 12 : m > 127 ? m - 12 : m);
        vox_on(sing_note[snd % JR_VSOUNDS], vel, snd, OWN_SING);
    }
    else
        vox_note_off_o(&vox, sing_note[snd % JR_VSOUNDS], snd, OWN_SING);
}
volatile uint32_t eng_blooms;                    /* (tests) BLOOM by itself, so far */
static void js_bloom(void *x)                    /* BLOOM by itself: not the looper's */
{
    (void)x;
    if (testing)
        return;
    eng_blooms++;
    hit(PULSE_BLOOM, 0.6f);
}
static const jr_sink_t JSINK = {0, js_drone_note, js_drone_latch, js_drone_release, js_drone_swell, js_drone_drop, js_sing, js_bloom};

/* VOX's notes, the hands' (keys, MIDI) and the looper's: counted for the tests and the screen's stars.
 * The looper keeps a note as its degree in the scene (jr_note_code), and plays it in the scene playing
 * then; what each of its notes sounds as is kept, so its off ends that one whatever the scene is now.
 * A note keeps the VOX sound it was played with: the hands' the one in hand then, the looper's the one it
 * was recorded with (its tag, the sound + 1; 0, a loop from before 1.5: the sound in hand) */
_Static_assert(JR_VSOUNDS == VOX_SOUNDS, "a VOX sound each");
volatile uint32_t eng_vox_notes;
static uint8_t lp_midi[LP_LAYERS][256] POOL, lp_snd[LP_LAYERS][256] POOL, hand_code[128], hand_snd[128];
static uint8_t voice_layer[VOX_VOICES];         /* the loop's layer each VOX voice plays for, + 1 (0: none) */
static int vox_on(int midi, int vel, int snd, int owner)
{
    const int i = vox_note_on_o(&vox, midi, (float)vel * (1.0f / 127.0f), snd, owner);
    voice_layer[i] = 0;                          /* (the hands', a sound singing: their own as made) */
    eng_vox_notes++;
    return i;
}
/* a layer's own on its notes: its place, drifting round it on the tide (each layer a quarter tide behind the
 * one before, as PAN 2's OFFSET), its TONE (the filter: three octaves either way, a little resonance as it
 * brightens) and its SWELL (ATTACK and RELEASE together: shorter one way, slower and longer the other) */
static float tide_ago(float lag);
static void layer_mod(int y, vox_mod_t *m)
{
    const lp_layer_t *ly = &lp.lay[y % LP_LAYERS];
    m->pan = (float)ly->pan;
    if (ly->drift)
        m->pan += tide_ago((float)(y % 4) * 0.25f) * (float)ly->drift * (63.0f / 127.0f);
    m->fc_oct = (float)(ly->tone - 64) * (3.0f / 64.0f);
    m->reso_add = ly->tone > 64 ? (float)(ly->tone - 64) * (0.2f / 63.0f) : 0.0f;
    m->atk_off = (int)ly->swell - 64;
    m->rel_off = ((int)ly->swell - 64) * 4 / 5;
}
/* a sound singing: its place, drifting round it on the tide (each sound an eighth of a tide off the layers'
 * and a quarter behind the one before), its own sound's filter and envelope */
static void sing_mod(int s, vox_mod_t *m)
{
    const int drift = eng_jr.sing[JR_SG_DRIFT][s % JR_VSOUNDS];
    m->pan = (float)eng_jr.sing[JR_SG_PLACE][s % JR_VSOUNDS];
    if (drift)
        m->pan += tide_ago((float)(s % JR_VSOUNDS) * 0.25f + 0.125f) * (float)drift * (63.0f / 127.0f);
    m->fc_oct = m->reso_add = 0.0f;
    m->atk_off = m->rel_off = 0;
}
static void layers_apply(void)                   /* each block: what each layer's notes are now (a drift moves),
                                                  * and each sound singing */
{
    vox_mod_t m;
    int i;
    for (i = 0; i < VOX_VOICES; i++)
        if (voice_layer[i]) {
            layer_mod(voice_layer[i] - 1, &m);
            vox_voice_mod(&vox, i, &m);
        } else if (vox.v[i].owner == OWN_SING && vox.v[i].note >= 0) {
            sing_mod(vox.v[i].snd, &m);
            vox_voice_mod(&vox, i, &m);
        }
}
float engine_layer_place(int y)                  /* (main loop) a layer's place now, 0 .. 127 (its drift in it) */
{
    vox_mod_t m;
    layer_mod(y, &m);
    return m.pan < 0.0f ? 0.0f : m.pan > 127.0f ? 127.0f : m.pan;
}
int engine_vox_probe(int what)                   /* (tests) a looped note sounding: 0 its place, 1 its filter x100;
                                                  * a sound singing: 2 its place, 3 its note; 4 the voices held */
{
    int i, n = 0;
    for (i = 0; i < VOX_VOICES; i++) {
        if (what == 4) {
            n += vox.v[i].gate != 0;
            continue;
        }
        if (!vox.v[i].gate)
            continue;
        if (what < 2 && voice_layer[i])
            return what ? (int)(vox.v[i].fc_mul * 100.0f + 0.5f) : (int)(vox.v[i].pan_pot + 0.5f);
        if (what >= 2 && vox.v[i].owner == OWN_SING)
            return what == 3 ? (int)vox.v[i].note : (int)(vox.v[i].pan_pot + 0.5f);
    }
    return what == 4 ? n : -1;
}
static void lo_on(int m, int vel);              /* (the loop's notes out: below, with MIDI) */
static void lo_off(int m);
static void lo_flush(void);
static uint32_t lo_chan(void);
static volatile uint8_t loop_out;
static uint8_t lo_n[128], lo_ch, lo_any;
static void ls_on(void *x, int code, int vel, int tag, int layer)
{
    const int snd = tag & 15, m = jr_code_note(&jr, code) + 12 * ((tag >> 4) - 1);   /* (the layer's octave) */
    uint8_t *midi = &lp_midi[layer % LP_LAYERS][code & 255], *s = &lp_snd[layer % LP_LAYERS][code & 255];
    (void)x;
    *midi = (uint8_t)(m < 0 ? m + 12 : m > 127 ? m - 12 : m);
    *s = (uint8_t)((snd ? snd - 1 : eng_jr.vcur) % JR_VSOUNDS);
    lo_on(*midi, vel);
    {
        const int i = vox_on(*midi, vel, *s, OWN_LOOP + layer % LP_LAYERS);
        vox_mod_t md;
        voice_layer[i] = (uint8_t)(layer % LP_LAYERS + 1);
        layer_mod(layer % LP_LAYERS, &md);
        vox_voice_mod(&vox, i, &md);
    }
}
static void ls_off(void *x, int code, int layer)
{
    (void)x;
    lo_off(lp_midi[layer % LP_LAYERS][code & 255]);
    vox_note_off_o(&vox, lp_midi[layer % LP_LAYERS][code & 255], lp_snd[layer % LP_LAYERS][code & 255],
                   OWN_LOOP + layer % LP_LAYERS);
}
static void ls_hit(void *x, int which, int vel) { (void)x; hit(which, (float)vel * (1.0f / 127.0f)); }
static const lp_sink_t LSINK = {0, ls_on, ls_off, ls_hit};
static void hand_on(int note, int vel)
{
    hand_snd[note & 127] = (uint8_t)(eng_jr.vcur % JR_VSOUNDS);
    vox_on(note, vel, hand_snd[note & 127], OWN_HANDS);
    hand_code[note & 127] = (uint8_t)jr_note_code(&jr, note);
    looper_note(&lp, hand_code[note & 127], vel, hand_snd[note & 127] + 1);
}
static void hand_off(int note)
{
    vox_note_off_o(&vox, note, hand_snd[note & 127], OWN_HANDS);
    looper_note(&lp, hand_code[note & 127], 0, 0);
}

/* the sound (the SHAPE pages, the drone voices' own), the scene, the HOME macros and the hands' moves
 * into the voices, each block. The drone is the backbone: only its sound and TONE move it, never the
 * scene. VOX is the colour: the scene's brightness, the shape's, a bend. TONE brightens everything,
 * SPACE scales every send, the wind follows the moon. Each pot is set only when its value moves */
enum { KV_CUT, KV_ATK, KV_REL, KV_VIB, KV_LEVEL, KV_OF, KV_N = KV_OF + 8 };   /* a VOX sound's, each of the four */
enum { K_DCUT, K_DRESO, K_SWARM, K_PPITCH, K_PDEC, K_PTICK, K_TLVL, K_TCOL,
       K_TSWEEP, K_TRATE, K_TWIDTH, K_ROOT, K_SHIM, K_FDBK, K_DECAY, K_DIP, K_BLVL, K_BLEN, K_BHGT, K_B5TH,
       K_PTUNE, K_PDRIVE, K_LEVEL, K_DWAVE = K_LEVEL + EV_N, K_DLVL = K_DWAVE + DRONE_VOICES, K_DTONE = K_DLVL + DRONE_VOICES,
       K_DSPREAD = K_DTONE + DRONE_VOICES, K_DOCT = K_DSPREAD + DRONE_VOICES, K_DMODE = K_DOCT + DRONE_VOICES,
       K_VX = K_DMODE + DRONE_VOICES, K_SIZE = K_VX + VOX_SOUNDS * KV_N, K_DM = K_SIZE + 1, K_WARP = K_DM + DM_N, NK = K_WARP + 1 };
static int16_t cache[NK];
static int moved(int k, int v)
{
    if (cache[k] == v)
        return 0;
    cache[k] = (int16_t)v;
    return 1;
}
static int clamp127(float x) { return x < 0.0f ? 0 : x > 127.0f ? 127 : (int)(x + 0.5f); }

/* TIDES: one slow swell under everything. An even sine and a wandering one (a new random height every
 * half tide, eased into), blended by SHAPE; the same every time it starts (a fixed seed) */
static float tide_ph, tide_wph, tide_from, tide_to, tide_now;
static uint32_t tide_rng = 0x7A1DEu;
#define TH_PER 64                                /* the tide's past: samples a tide, */
#define TH_N 128                                 /* two tides of them (OFFSET's furthest: a tide and a half) */
static float tide_hist[TH_N];
static uint32_t tide_steps;                      /* samples taken (the newest at tide_steps % TH_N) */
static int tide_s;                               /* the sample tide_ph is in */
static float tide_rand(void)
{
    tide_rng = tide_rng * 1664525u + 1013904223u;
    return (float)(tide_rng >> 8) * (2.0f / 16777216.0f) - 1.0f;
}
/* PAN's RATE: 0 the sway on the tide, else a cycle of its own, 60 s (1) .. 0.5 s (127), evenly in octaves */
static float sway_ph;
float engine_sway_period(int rate) { return 60.0f * fm_exp2f((float)(rate - 1) * (-6.9068906f / 126.0f)); }
static void tide_tick(uint32_t n)
{
    if (eng_jr.sway_rate) {
        sway_ph += (float)n / (44100.0f * engine_sway_period(eng_jr.sway_rate));
        if (sway_ph >= 1.0f)
            sway_ph -= 1.0f;
    }
    const uint8_t *td = eng_jr.tide;
    float period = 8.0f * fm_exp2f((float)td[TD_RATE] * (5.0f / 127.0f)), inc = (float)n / (44100.0f * period);
    float w = (float)td[TD_SHAPE] * (1.0f / 127.0f), ease;
    tide_ph += inc;
    if (tide_ph >= 1.0f)
        tide_ph -= 1.0f;
    tide_wph += 2.0f * inc;                      /* (the wandering one: a new height each half tide) */
    if (tide_wph >= 1.0f) {
        tide_wph -= 1.0f;
        tide_from = tide_to;
        tide_to = tide_rand();
    }
    ease = 0.5f - 0.5f * fm_sin_turns(0.25f - 0.5f * tide_wph);   /* 0 .. 1, cosine-eased */
    tide_now = (1.0f - w) * fm_sin_turns(tide_ph) + w * (tide_from + (tide_to - tide_from) * ease);
    {   /* its past, TH_PER a tide: PAN 2's OFFSET has a part follow it behind */
        int s = (int)(tide_ph * (float)TH_PER), k = (s - tide_s + TH_PER) % TH_PER;
        for (; k; k--)
            tide_hist[++tide_steps % TH_N] = tide_now;
        tide_s = s;
    }
}
float engine_tide(void) { return tide_now; }
/* the tide lag tides ago (0 .. TH_N / TH_PER - 1), between its samples; before it began: the middle */
static float tide_ago(float lag)
{
    float x;
    int32_t i;
    if (lag <= 0.0f)
        return tide_now;
    x = (float)tide_steps + (tide_ph * (float)TH_PER - (float)tide_s) - lag * (float)TH_PER;
    if (x < 0.0f)
        return 0.0f;
    i = (int32_t)x;
    x -= (float)i;
    return tide_hist[(uint32_t)i % TH_N] * (1.0f - x) +
           ((uint32_t)i + 1u > tide_steps ? tide_now : tide_hist[((uint32_t)i + 1u) % TH_N]) * x;
}

static void conduct(void)
{
    const jr_out_t *o = &jr.out;
    const uint8_t (*sh)[SH_N] = eng_jr.shape;
    const float tone = jr.macro_s[MAC_TONE] - 64.0f, freeze = (float)perf[PF_FREEZE] * (1.0f / 127.0f);
    const float dmac = jr.macro_s[MAC_DRONE] - 64.0f, bright = o->bright + tone + (jr.macro_s[MAC_VOX] - 64.0f) * 0.9f;
    const uint8_t *vs = eng_jr.vsound[eng_jr.vcur % JR_VSOUNDS];
    const uint8_t *td = eng_jr.tide, *dm = eng_jr.dmotion;
    /* the tide's reach: the drone's filter (pot steps), VOX's brightness, the sends (a share) */
    const float t_drone = tide_now * (float)td[TD_DRONE] * (36.0f / 127.0f);
    const float t_vox = tide_now * (float)td[TD_VOX] * (30.0f / 127.0f);
    const float t_space = 1.0f + tide_now * (float)td[TD_SPACE] * (0.5f / 127.0f);
    const float room = o->room - 64.0f, halo = o->halo - 64.0f;   /* the scene's space, over the FX page's */
    int v, x, swarm = sh[EV_DRONE][SH_K3];
    static const uint8_t DM_OF[DM_N] = {DB_LFORATE, DB_LFOCUT, DB_LFOPAN, DB_DRIFT};
    {   /* PAN: each part where it is put (the mix glides it there). PAN 2: how far each sways, all the way out
         * at 127 (VOX's echoes half as far), on the tide or PAN's RATE; its OFFSET has each swaying part follow
         * the one before up to half a cycle behind (two: mirrored; four at half of it: each its turn round) */
        static const uint8_t PART[EV_N] = {P_DRONE, P_VOX, P_PULSE, P_TEX};
        const float off = (float)eng_jr.sway_off * (0.5f / 127.0f);
        float l, r, echo = 0.0f;
        int e, n = 0;
        for (e = 0; e < EV_N; e++) {
            const float depth = (float)eng_jr.sway[e] * (63.0f / 127.0f);
            float t = 0.0f;
            if (eng_jr.sway[e]) {
                const float lag = (float)n++ * off;
                t = eng_jr.sway_rate ? fm_sin_turns(sway_ph - lag) : tide_ago(lag);
            }
            pan_pot[PART[e]] = fm_clampf((float)eng_jr.pan[e] + t * depth, 0.0f, 127.0f);
            if (e == EV_VOX)
                echo = t * depth;
        }
        pan_pot[P_BLOOM] = pan_pot[P_PULSE];
        pan_gains_f(64.0f + 0.5f * echo, &l, &r);
        fxbus_set_balance(&fx, l, r);
    }
    for (v = 0; v < DM_N; v++)                   /* the drone's own movement */
        if (moved(K_DM + v, dm[v]))
            drone_set(&dn, DRONE_KIT, DM_OF[v], dm[v]);
    for (v = 0; v < EV_N; v++)
        if (moved(K_LEVEL + v, x = v == EV_VOX ? 100 : sh[v][SH_LEVEL]))   /* (VOX: each sound's own, below) */
            voice_level(v, x);
    /* DRONE: HOME's DRONE opens its filter and its body together */
    if (moved(K_DCUT, x = clamp127((float)sh[EV_DRONE][SH_K1] + tone * 0.66f + dmac * 0.8f + t_drone)))
        drone_set(&dn, DRONE_KIT, DB_CUTOFF, x);
    if (moved(K_DRESO, x = clamp127((float)sh[EV_DRONE][SH_K2] + dmac * 0.4f)))
        drone_set(&dn, DRONE_KIT, DB_RESO, x);
    if (moved(K_SWARM, swarm))
        drone_set(&dn, DRONE_KIT, DB_SWARM, swarm);
    for (v = 0; v < DRONE_VOICES; v++) {
        const uint8_t *dv = eng_jr.dvoice[v];
        if (moved(K_DWAVE + v, sh[EV_DRONE][SH_K4]))
            drone_set(&dn, v, DN_WAVE, sh[EV_DRONE][SH_K4]);
        if (moved(K_DLVL + v, dv[DV_LEVEL]))
            drone_set(&dn, v, DN_LEVEL, dv[DV_LEVEL]);
        if (moved(K_DTONE + v, dv[DV_TONE]))
            drone_set(&dn, v, DN_TONE, dv[DV_TONE]);
        if (moved(K_DSPREAD + v, x = clamp127((float)(swarm / 4 + (v == 4 ? 10 : 0) + dv[DV_DETUNE] - 64))))
            drone_set(&dn, v, DN_SPREAD, x);     /* (the detune follows SWARM: the high octave a wider cluster) */
        if (moved(K_DOCT + v, dv[DV_OCT]))
            drone_note_apply(v);
        if (moved(K_DMODE + v, x = (eng_jr.dswell >> v & 1u) ? DN_MODE_SWELL : DN_MODE_HOLD) && dn.v[v].pot[DN_MODE] != x) {
            drone_set(&dn, v, DN_MODE, x);       /* held -> comes and goes: a latched voice swells out now */
            if (x == DN_MODE_SWELL && dn.v[v].on)
                drone_trigger(&dn, v, 1.0f);
        }                                        /* (comes and goes -> held: one sounding stays, latched) */
    }
    /* VOX: its four sounds, each its own (a note keeps the one it was played with), the scene's brightness
     * and the tide on all of them; the hands' bends on the one in hand */
    {
        static const uint8_t VX_OF[] = {VX_WAVE, VX_FMODE, VX_RESO, VX_GLIDE, VX_DETUNE, VX_OCTB, VX_MIXB, VX_ENVAMT};
        int s;
        for (s = 0; s < JR_VSOUNDS; s++) {
            const uint8_t *q = eng_jr.vsound[s];
            const int hand = s == eng_jr.vcur % JR_VSOUNDS, k = K_VX + s * KV_N;
            if (moved(k + KV_CUT, x = clamp127(30.0f + bright * 0.47f +
                                               (float)(q[VS_BRIGHT] - 64 + (hand ? perf[PF_BRIGHT] : 0)) + t_vox)))
                vox_set_s(&vox, s, VX_CUTOFF, x);
            if (moved(k + KV_ATK, q[VS_ATTACK]))
                vox_set_s(&vox, s, VX_ATTACK, q[VS_ATTACK]);
            if (moved(k + KV_REL, x = clamp127((float)(q[VS_RELEASE] + (hand ? perf[PF_VREL] : 0)))))
                vox_set_s(&vox, s, VX_RELEASE, x);
            if (moved(k + KV_VIB, x = clamp127((float)(q[VS_VIB] + (hand ? perf[PF_VIB] : 0)))))
                vox_set_s(&vox, s, VX_VIB, x);
            if (moved(k + KV_LEVEL, q[VS_LEVEL]))
                vox_set_s(&vox, s, VX_LEVEL, q[VS_LEVEL]);
            for (v = 0; v < 8; v++)
                if (moved(k + KV_OF + v, q[VS_WAVE + v]))
                    vox_set_s(&vox, s, VX_OF[v], q[VS_WAVE + v]);
        }
    }
    vox_bend(&vox, (float)perf[PF_PITCH] * bend_range * (1.0f / 127.0f) + midi_bend);
    layers_apply();
    /* PULSE */
    if (moved(K_PPITCH, sh[EV_PULSE][SH_K1]))
        pulse_set(&pulse, PL_PITCH, sh[EV_PULSE][SH_K1]);
    if (moved(K_PDEC, sh[EV_PULSE][SH_K2]))
        pulse_set(&pulse, PL_DECAY, sh[EV_PULSE][SH_K2]);
    if (moved(K_PTICK, sh[EV_PULSE][SH_K3]))
        pulse_set(&pulse, PL_CLICK, sh[EV_PULSE][SH_K3]);
    {   /* its TUNE (in the key: the root, the fourth, the fifth, the octave over) and DRIVE */
        static const uint8_t TUNE_SEMI[JR_KTUNE_N] = {0, 5, 7, 12};
        if (moved(K_PTUNE, eng_jr.kick[JR_KK_TUNE] % JR_KTUNE_N))
            pulse_set(&pulse, PL_TUNE, 12 + TUNE_SEMI[eng_jr.kick[JR_KK_TUNE] % JR_KTUNE_N]);
        if (moved(K_PDRIVE, eng_jr.kick[JR_KK_DRIVE]))
            pulse_set(&pulse, PL_DRIVE, eng_jr.kick[JR_KK_DRIVE]);
    }
    if (moved(K_ROOT, o->root_midi))
        pulse_root(&pulse, o->root_midi);
    if (moved(K_BLVL, sh[EV_PULSE][SH_HIDE]))    /* BLOOM */
        pulse_set(&pulse, PL_BLOOM, sh[EV_PULSE][SH_HIDE]);
    if (moved(K_BLEN, eng_jr.bloom[BL_LENGTH]))
        pulse_set(&pulse, PL_BLEN, eng_jr.bloom[BL_LENGTH]);
    if (moved(K_BHGT, eng_jr.bloom[BL_HEIGHT]))
        pulse_set(&pulse, PL_BHEIGHT, eng_jr.bloom[BL_HEIGHT]);
    if (moved(K_B5TH, eng_jr.bloom[BL_FIFTH]))
        pulse_set(&pulse, PL_BFIFTH, eng_jr.bloom[BL_FIFTH]);
    /* TEXTURE */
    if (moved(K_TLVL, x = clamp127(o->tex * o->fade * 0.85f)))
        texture_set(&tex, TX_LEVEL, x);
    if (moved(K_TCOL, x = clamp127(o->colour + tone * 0.5f + (float)(sh[EV_TEX][SH_K1] - 64))))
        texture_set(&tex, TX_COLOUR, x);
    if (moved(K_TSWEEP, sh[EV_TEX][SH_K2]))
        texture_set(&tex, TX_SWEEP, sh[EV_TEX][SH_K2]);
    if (moved(K_TRATE, sh[EV_TEX][SH_K3]))
        texture_set(&tex, TX_RATE, sh[EV_TEX][SH_K3]);
    if (moved(K_TWIDTH, sh[EV_TEX][SH_K4]))
        texture_set(&tex, TX_WIDTH, sh[EV_TEX][SH_K4]);
    /* the reverb: the FX page's, the scene's ROOM and HALO over it, the throws over that */
    if (moved(K_SIZE, x = clamp127((float)fx_set[EF_RV_SIZE] + room * 0.75f)))
        fxbus_ext_set(&fx, FXX_RV_SIZE, x);      /* (the lines slew there: spacevb.h) */
    if (moved(K_SHIM, x = clamp127((float)fx_set[EF_RV_SHIMMER] + halo * 0.75f + (float)perf[PF_SHIMMER])))
        fxbus_ext_set(&fx, FXX_RV_SHIMMER, x);
    if (moved(K_FDBK, x = clamp127((float)fx_set[EF_DL_FDBK] + (float)perf[PF_FDBK] * (fm_maxf(118.0f - (float)fx_set[EF_DL_FDBK], 0.0f) / 127.0f))))
        fxbus_set(&fx, FX_DL_FDBK, x);           /* (up to 118: it swells, it never runs away) */
    {
        float dec = fm_clampf((float)fx_set[EF_RV_DECAY] + room * 0.5f, 0.0f, 127.0f);
        if (moved(K_DECAY, x = clamp127(dec + (127.0f - dec) * freeze)))
            fxbus_set(&fx, FX_RV_DECAY, x);
    }
    if (moved(K_DIP, x = perf[PF_DIP] > -3 && perf[PF_DIP] < 3 ? 64     /* (open) */
                         : perf[PF_DIP] < 0 ? 59 + perf[PF_DIP] * 59 / 127   /* left: the low-pass closing */
                         : 69 + perf[PF_DIP] * 58 / 127))                    /* right: the high-pass opening */
        master_dip(&mst, x);
    if (moved(K_WARP, perf[PF_WARP]))            /* WARP: the delay's time bent, up to the FX page's range */
        fxbus_set_warp(&fx, fm_exp2f((float)perf[PF_WARP] * (float)fx_set[EF_DL_WARP] * (1.0f / (127.0f * 64.0f))));
    {   /* SPACE: the scene's x the macro, 64 x 64 as made; each voice's own send on top (VOX's bent); a
         * FREEZE closes what goes in, so the reverb holds what it has */
        static const uint8_t SEND[NPARTS] = {64, 0, 0, 64, 64};
        float shut = 1.0f - 0.9f * freeze;
        space_k = fm_clampf(o->space * jr.macro_s[MAC_SPACE] * (1.0f / (80.0f * 64.0f)) * t_space, 0.0f, 1.8f);
        for (v = 0; v < NPARTS; v++) {
            int snd = v == P_VOX ? vs[VS_SHIMMER] + perf[PF_VSEND] : v == P_PULSE ? sh[EV_PULSE][SH_K4] : SEND[v];
            float s = space_k * (float)(snd < 0 ? 0 : snd) * (1.0f / 64.0f);
            mix_rev[v] = fm_minf(rev_base[v] * s, 1.0f) * shut;
            mix_dly[v] = fm_minf(dly_base[v] * s, 1.0f);
        }
    }
}
static void conduct_reset(void)
{
    int k;
    for (k = 0; k < NK; k++)
        cache[k] = -1;
}

/* the load test: the heaviest the voices get. Every drone voice latched on its thickest stack
 * (Min9, four oscillators) with SWARM full, all of VOX's eight voices held (a new chord every two seconds,
 * taking the sounding voices), PULSE on every 8th, the wind full, the reverb long and shimmering. Off, the scene
 * comes back and the drones are latched as they were */
static uint8_t test_latched;                     /* the voices that were latched before the test */
static uint32_t test_left, test_i;
static void test_set(int on)
{
    int v;
    if (on == testing)
        return;
    if (on) {
        test_latched = 0;
        for (v = 0; v < DRONE_VOICES; v++) {
            if (dn.v[v].on)
                test_latched |= (uint8_t)(1u << v);
            drone_set(&dn, v, DN_MODE, DN_MODE_HOLD);
            drone_set(&dn, v, DN_STACK, 3);
            drone_set(&dn, v, DN_SPREAD, 60);
            if (!dn.v[v].on)
                drone_trigger(&dn, v, 1.0f);
        }
        drone_set(&dn, DRONE_KIT, DB_SWARM, 127);
        drone_set(&dn, DRONE_KIT, DB_WIND, 64);
        fxbus_ext_set(&fx, FXX_RV_SHIMMER, 127);
        texture_set(&tex, TX_LEVEL, 127);
        vox_set(&vox, VX_WAVE, 127);             /* VOX's dearest: the pulses (four saws), the band-pass */
        vox_set(&vox, VX_FMODE, 64);
        looper_quiet(&lp, &LSINK);               /* (the test plays its own) */
        for (v = 0; v < VOX_VOICES; v++)
            voice_layer[v] = 0;
        test_left = test_i = 0;
        guard_enabled = 0;
    } else {
        scene_default();
        conduct_reset();
        for (v = 0; v < DRONE_VOICES; v++)
            if (dn.v[v].on != (int32_t)((test_latched >> v) & 1u))
                drone_trigger(&dn, v, 1.0f);
        vox_all_off(&vox);
        jr_restart(&jr, &JSINK);                 /* the drone back in the journey's chord */
        guard_enabled = 1;
    }
    testing = (uint8_t)on;
}
static void test_tick(uint32_t n)                /* VOX's chords, PULSE's 8ths */
{
    static const uint8_t CHORD[2][VOX_VOICES] = {{45, 52, 57, 60, 64, 67, 71, 76},    /* Am9, Fmaj9: a voice each */
                                                 {41, 48, 53, 57, 60, 64, 67, 72}};
    int k;
    if (!testing)
        return;
    if (test_left > n) {
        test_left -= n;
        return;
    }
    hit(PULSE_BLOOM, 0.7f);                      /* PULSE: a bloom each eighth, the kick each quarter */
    if (!(test_i & 1u))
        hit(PULSE_KICK, 1.0f);
    if ((test_i & 7u) == 0u) {
        vox_all_off(&vox);
        for (k = 0; k < VOX_VOICES; k++)
            vox_note_on(&vox, CHORD[(test_i >> 3) & 1u][k], 1.0f);
    }
    test_i++;
    test_left = 44100u / 4u;
}

/* ------------------------------------------------------------- MIDI, clock --- */
static uint8_t midi_ch = 1;                      /* VOX's notes in: 1..16, 0 off */
static void clk_midi(void *x, uint8_t st)
{
    (void)x;
    plat_midi_out(0x0Fu | ((uint32_t)st << 8));
}
/* the clock (SEQ here, or a START from outside): its start swells the scene's drones in, the looper
 * plays on its 16ths (LP_TPS ticks each, the frames since the last one counted between them), STOP
 * lets everything fall away (a loop keeps, and plays again at the next start) */
static uint32_t lp_frames, lp_last;            /* frames since the clock's last 16th; the looper's last tick */
static void clk_step(void *x, uint32_t n)
{
    const int jumped = n != eng_steps;          /* (SONG POSITION while playing: not the next 16th) */
    (void)x;
    eng_steps = n + 1u;
    lp_frames = 0;
    if (testing)
        return;                                  /* (the load test plays its own) */
    if (!jr.playing) {
        jr_start(&jr, &JSINK);
        lp_last = n * LP_TPS;
        if (n)                                   /* (a DAW's CONTINUE from a SONG POSITION: the loop there) */
            looper_seek(&lp, n * LP_TPS, &LSINK);
        else
            looper_restart(&lp, &LSINK);
    } else if (jumped) {
        lp_last = n * LP_TPS;
        looper_seek(&lp, n * LP_TPS, &LSINK);
    }
    jr_step(&jr, n, &JSINK);
    {   /* the kick by itself (its key held, ALGO; PULSE 2): on the clock, a bar of 16 16ths. Not looped */
        const uint32_t s = n % 16u, bar = n / 16u;
        float v = 0.0f;
        switch (eng_jr.kick[JR_KK_AUTO]) {
        case JR_KA_HEART: v = s == 0u ? 0.85f : s == 3u ? 0.55f : 0.0f; break;   /* lub .. dub */
        case JR_KA_BAR: v = s == 0u ? 0.85f : 0.0f; break;
        case JR_KA_HALF: v = s == 0u ? 0.85f : s == 8u ? 0.65f : 0.0f; break;
        case JR_KA_TWO: v = s == 0u && !(bar & 1u) ? 0.9f : 0.0f; break;
        default: break;
        }
        if (v > 0.0f)
            hit(PULSE_KICK, v);
    }
}
static void clk_stopped(void *x)
{
    (void)x;
    drone_end_swells(&dn);
    looper_quiet(&lp, &LSINK);
    lo_flush();
    if (jr.playing)
        jr_stop(&jr, &JSINK);
}
static void looper_tick(uint32_t n)             /* each block: the looper on to where the clock is */
{
    uint32_t step = (uint32_t)(44100.0f * 15.0f / fm_maxf(tclock_tempo(&eng_clock), 20.0f)), now, sub;
    if (lo_any && (!loop_out || !midi_ch || lo_ch != lo_chan()))
        lo_flush();                              /* (LOOP NOTES OUT off, or another channel: what was sent, let go) */
    if (!eng_clock.playing || !eng_steps || testing)
        return;
    lp_frames += n;
    sub = lp_frames * LP_TPS / (step ? step : 1u);
    now = (eng_steps - 1u) * LP_TPS + (sub < LP_TPS - 1u ? sub : LP_TPS - 1u);
    if (now > lp_last) {
        looper_advance(&lp, now - lp_last, &LSINK);
        lp_last = now;
    }
}
static const tclock_sink_t CLK_SINK = {0, clk_midi, clk_step, clk_stopped};

/* what the UI takes from MIDI (engine_midi_take): CCs and program changes on the channel, the black keys'
 * notes on the next one, as the packets came */
#define UQ 64u
static uint32_t ui_q[UQ];
static volatile uint32_t ui_qw, ui_qr;
int engine_midi_take(uint32_t *pkt)
{
    if (ui_qr == ui_qw)
        return 0;
    *pkt = ui_q[ui_qr % UQ];
    ui_qr++;
    return 1;
}
static void to_ui(uint32_t pkt)
{
    if (ui_qw - ui_qr < UQ) {
        ui_q[ui_qw % UQ] = pkt;
        ui_qw++;
    }
}
static uint8_t notes_out = 1;                    /* the white keys' notes out on the channel */
void engine_midi_notes_out(int on) { notes_out = (uint8_t)(on != 0); }
static void midi_send(uint32_t st, uint32_t d1, uint32_t d2)   /* (audio ISR: the one that writes the ring) */
{
    plat_midi_out((st >> 4) | st << 8 | (d1 & 0x7Fu) << 16 | (d2 & 0x7Fu) << 24);
}
/* the loop's notes out (SYSTEM's LOOP NOTES OUT): every layer's, as they sound, on MIDI's channel + 2. Each note
 * sent is counted (two layers can play the same one), so every one gets its note-off: when its layer lets it go,
 * or at once if the setting or the channel changes or the clock stops */
void engine_midi_loop_out(int on) { loop_out = (uint8_t)(on != 0); }
static uint32_t lo_chan(void) { return (midi_ch + 1u) % 16u; }   /* (channel midi_ch + 2, 0-based) */
static void lo_flush(void)
{
    int m;
    for (m = 0; m < 128; m++)
        for (; lo_n[m]; lo_n[m]--)
            midi_send(0x80u | lo_ch, (uint32_t)m, 0u);
    lo_any = 0;
}
static void lo_on(int m, int vel)
{
    if (!loop_out || !midi_ch || testing)
        return;
    if (lo_any && lo_ch != lo_chan())
        lo_flush();
    lo_ch = (uint8_t)lo_chan();
    midi_send(0x90u | lo_ch, (uint32_t)(m & 127), (uint32_t)(vel > 0 ? vel : 1));
    if (lo_n[m & 127] < 255u)
        lo_n[m & 127]++;
    lo_any = 1;
}
static void lo_off(int m)
{
    if (!lo_n[m & 127])
        return;
    lo_n[m & 127]--;
    midi_send(0x80u | lo_ch, (uint32_t)(m & 127), 0u);
}

static void midi_in(uint32_t pkt)
{
    uint8_t st = (uint8_t)(pkt >> 8), d1 = (uint8_t)(pkt >> 16) & 0x7F, d2 = (uint8_t)(pkt >> 24) & 0x7F;
    uint8_t ty = st & 0xF0;
    switch (st) {
    case 0xF8:                                   /* (a tick timed where it came: usb.c midi_stamp) */
        if ((pkt & 0xF0u) == 0x10u)
            tclock_ext_tick_at(&eng_clock, (uint16_t)(pkt >> 16));
        else
            tclock_ext_tick(&eng_clock);
        return;
    case 0xFA: if (eng_clock.follow) tclock_play(&eng_clock); return;
    case 0xFB: if (eng_clock.follow) tclock_continue(&eng_clock); return;
    case 0xFC: if (eng_clock.follow) tclock_stop(&eng_clock); return;
    case 0xF2: if (eng_clock.follow) tclock_song_pos(&eng_clock, (uint32_t)d2 << 7 | d1); return;
    default: break;
    }
    if (!midi_ch || st >= 0xF0)
        return;
    if ((st & 0x0F) == midi_ch % 16u && (ty == 0x90 || ty == 0x80)) {
        to_ui(pkt);                              /* the next channel: the black keys */
        return;
    }
    if ((st & 0x0F) != midi_ch - 1u)
        return;
    if (ty == 0x90 && d2 == 0)
        ty = 0x80;
    if (ty == 0x90)
        hand_on(d1, d2);
    else if (ty == 0x80)
        hand_off(d1);
    else if (ty == 0xE0)                         /* pitch bend: 14 bits, 8192 the middle */
        midi_bend = (float)((int)(d2 << 7 | d1) - 8192) * (1.0f / 8192.0f) * bend_range;
    else if (ty == 0xB0 && d1 == 123)            /* ALL NOTES OFF */
        vox_all_off(&vox);
    else if (ty == 0xB0 || ty == 0xC0)           /* the CCs, the program changes: the UI's */
        to_ui(pkt);
}

/* a white key plays VOX in the scene's key; let go, it ends the note it started. FREEZE keeps the
 * notes held then sounding when their keys are let go (a frozen key pressed again is the hand's
 * again); FREEZE again lets them ring out, and freezes what is held now */
static int16_t white_note[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static int16_t frozen[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static volatile uint8_t n_frozen;
int engine_frozen(void) { return n_frozen; }
/* the keys' notes, and out on the channel as they sound (a DAW records them; MIDI's own notes in are
 * not sent back) */
static void key_on(int note)
{
    hand_on(note, 100);
    if (notes_out && midi_ch)
        midi_send(0x90u | (midi_ch - 1u), (uint32_t)note, 100u);
}
static void key_off(int note)
{
    hand_off(note);
    if (notes_out && midi_ch)
        midi_send(0x80u | (midi_ch - 1u), (uint32_t)note, 0u);
}
static void white_key(int w, int down, int oct)
{
    if (w < 0 || w > 15)
        return;
    if (!down) {
        if (white_note[w] >= 0 && frozen[w] != white_note[w])
            key_off(white_note[w]);
        white_note[w] = -1;
        return;
    }
    if (frozen[w] >= 0) {                        /* (frozen: back in the hand) */
        key_off(frozen[w]);
        frozen[w] = -1;
        n_frozen--;
    }
    if (white_note[w] >= 0)
        key_off(white_note[w]);
    white_note[w] = (int16_t)jr_key_note(&jr, w, oct);
    key_on(white_note[w]);
}
static void freeze(void)
{
    int w;
    for (w = 0; w < 16; w++)
        if (frozen[w] >= 0) {
            if (white_note[w] != frozen[w])
                key_off(frozen[w]);
            frozen[w] = -1;
        }
    n_frozen = 0;
    for (w = 0; w < 16; w++)
        if (white_note[w] >= 0) {
            frozen[w] = white_note[w];
            n_frozen++;
        }
}

static void drain(void)
{
    uint32_t r = cq_r, pkt;
    int guard = 64;
    while (r != cq_w) {
        uint32_t c = cq[r % CQ], type = c >> 28, a = (c >> 20) & 0xFFu, b = (c >> 12) & 0xFFu;
        (void)c;
        r++;
        if (type == C_DRONE_KEY && !testing)
            drone_hit((int)a);
        else if (type == C_TEST)
            test_set((int)a);
        else if (type == C_PULSE) {
            hit((int)a, (float)(c & 127u) * (1.0f / 127.0f));
            looper_hit(&lp, (int)a, (int)(c & 127u));
        }
        else if (type == C_MIDI_CH)
            midi_ch = (uint8_t)(a <= 16u ? a : 0u);
        else if (type == C_WHITE)
            white_key((int)a, (int)b, (int)(c & 0xFFFu) - 8);
        else if (type == C_LOOPER && !testing) {
            if (a == LOOPER_REC)
                looper_rec(&lp, &LSINK);
            else if (a == LOOPER_PLAY)
                looper_play(&lp, &LSINK);
            else if (a == LOOPER_UNDO)
                looper_undo(&lp, &LSINK);
            else if (a == LOOPER_SLOWER || a == LOOPER_FASTER)
                looper_speed(&lp, a == LOOPER_FASTER ? 1 : -1);
            else
                looper_clear(&lp, &LSINK);
        } else if (type == C_LPLAYER && !testing) {  /* a layer's setting (LL_*), or LOOP_LAYER_DELETE */
            if (b == LOOP_LAYER_DELETE)
                looper_layer_delete(&lp, (int)a, &LSINK);
            else
                looper_layer_set(&lp, (int)a, (int)b, (int)(c & 0xFFFu), &LSINK);
        } else if (type == C_FREEZE)
            freeze();
        else if (type == C_MORPH)
            jr_morph(&jr, (int)(c & 0xFFFu) - 2048);
        else if (type == C_BRANGE)
            bend_range = (float)(a >= 1u && a <= 24u ? a : 2u);
        else if (type == C_MIDIOUT)
            midi_send(a, b, c & 0x7Fu);
        else if (type == C_TRAVEL)
            jr_travel(&jr, (int)a);
        else if (type == C_SWAP && a < JR_SCENES && b < JR_SCENES && a != b) {   /* two scenes change places */
            const scene_t t = eng_jr.scene[a];
            uint8_t *ix[6];
            int k;
            eng_jr.scene[a] = eng_jr.scene[b];
            eng_jr.scene[b] = t;
            ix[0] = &jr.cur, ix[1] = &jr.from, ix[2] = &jr.dest, ix[3] = &jr.mbase, ix[4] = &jr.mto, ix[5] = &eng_jr.at;
            for (k = 0; k < 6; k++)              /* (the one playing, and where it goes: followed) */
                *ix[k] = (uint8_t)(*ix[k] == a ? b : *ix[k] == b ? a : *ix[k]);
            land_cur = jr.cur;                   /* (no landing kick: the same scene, in a new place) */
        }
        else if (type == C_LOADED) {
            jr_restart(&jr, &JSINK);
            conduct_reset();
            land_cur = 0xFFu;                    /* (a journey opened: its scene is not one arrived at) */
        } else if (type == C_PERF && a < PF_N) {
            int v = (int)(c & 0xFFFu) - 128;
            perf[a] = (int16_t)(v < -127 ? -127 : v > 127 ? 127 : v);
        } else if (type == C_FX && a < EF_N) {
            fx_set[a] = (uint8_t)((int)(c & 0xFFFu) > engine_fx_max((int)a) ? engine_fx_max((int)a) : (int)(c & 0xFFFu));
            if (!testing)
                fx_apply((int)a);
            cache[K_SIZE] = cache[K_SHIM] = cache[K_DECAY] = cache[K_FDBK] = cache[K_WARP] = -1;   /* (conduct puts the
                                                     * scene's space and the throws back over the page's, at once) */
        }
    }
    cq_r = r;
    while (guard-- && plat_midi_in(&pkt))
        midi_in(pkt);
}

/* ------------------------------------------------------------------ output --- */
/* the output's scale: Felucca's -6 dBFS ceiling of the 24-bit codec (2^22), or its full scale (LOUD); the
 * clamp keeps an over from wrapping */
static volatile float out_scale = 4194303.0f, out_lim = 2.0f;
void engine_out_loud(int on)
{
    out_scale = on ? 8388607.0f : 4194303.0f;
    out_lim = on ? 1.0f : 2.0f;
}
/* USB AUDIO FULL: the render at full level, for the USB tap, and the MASTER knob after it, for the
 * speaker, headphones and line out (with the master's ~10 ms glide). USB ONLY (2): the same, and while a
 * computer takes the USB audio those three glide to silence (unplugged, or not streaming: as FULL) */
static volatile int usb_full;
static float vol_after = -1.0f;
void engine_usb_full(int on) { usb_full = on; }
void engine_drone_core(int mode) { drone_core = (uint8_t)(mode >= DRONE_CORE1 && mode <= DRONE_SPLIT ? mode : DRONE_SPLIT); }
static volatile uint32_t eng_quiet_frames;
uint32_t engine_quiet_ms(void) { return eng_quiet_frames / 44u; }

void engine_volume(int32_t *out_lr, uint32_t n)
{
    float vol = usb_full == 2 && plat_usb_audio_on() ? 0.0f : (float)plat_master() / 4096.0f;
    float v = vol_after < 0.0f ? vol : vol_after;
    uint32_t i;
    if (!usb_full) {
        vol_after = -1.0f;
        return;
    }
    for (i = 0; i < n; i++) {
        if (v != vol) {
            v += (vol - v) * 0.0022651f;
            if (fm_fabsf(vol - v) < 1e-5f)
                v = vol;
        }
        out_lr[2u * i] = (int32_t)((float)out_lr[2u * i] * v);
        out_lr[2u * i + 1u] = (int32_t)((float)out_lr[2u * i + 1u] * v);
    }
    vol_after = v;
}

/* ------------------------------------------------------------------- mix --- */
/* a mix gain that glides to its target (one pole, ~10 ms) instead of stepping each block. cur < 0:
 * never used, takes the target at once; settled, cur IS the target */
typedef struct { float cur, tgt; } glide_t;
#define GLIDE_A 0.0022651f                       /* 1 - exp(-1 / (10 ms * 44.1 kHz)) */
static void glide_set(glide_t *g, float t)
{
    g->tgt = t;
    if (g->cur < 0.0f)
        g->cur = t;
}
__attribute__((noinline)) static void add_glide(float *dst, const float *src, glide_t *g, uint32_t n)
{
    uint32_t i;
    float c = g->cur, t = g->tgt;
    if (c == t) {
        if (c != 0.0f)
            for (i = 0; i < n; i++)
                dst[i] += src[i] * c;
        return;
    }
    for (i = 0; i < n; i++) {
        c += (t - c) * GLIDE_A;
        dst[i] += src[i] * c;
    }
    if (fm_fabsf(t - c) < 1e-5f)
        c = t;
    g->cur = c;
}
enum { GL_L, GL_R, GL_REV, GL_DLY, GL_N };
static glide_t mix_glide[NPARTS][GL_N] = {{{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}, {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}},
                                          {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}},
                                          {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}, {{-1, 0}, {-1, 0}, {-1, 0}, {-1, 0}}};
float engine_pan_now(int voice)
{
    static const uint8_t PART[EV_N] = {P_DRONE, P_VOX, P_PULSE, P_TEX};
    return voice >= 0 && voice < EV_N ? pan_pot[PART[voice]] : 64.0f;
}
float engine_echo(float *gain, int *ping)
{
    *gain = fx.dl_fdbk;
    *ping = fx.dl_ping != 0;
    return mix_dly[P_VOX] * fx.dl_level > 0.02f ? fx.dl_use_ms * fx.warp : 0.0f;
}
static void mix_targets(int p)
{
    float gl, gr;
    pan_gains_f(pan_pot[p], &gl, &gr);           /* (the middle: 1 both sides, the mix as it always was) */
    glide_set(&mix_glide[p][GL_L], mix_level[p] * gl);
    glide_set(&mix_glide[p][GL_R], mix_level[p] * gr);
    glide_set(&mix_glide[p][GL_REV], mix_level[p] * mix_rev[p]);
    glide_set(&mix_glide[p][GL_DLY], mix_level[p] * mix_dly[p]);
}

/* ---------------------------------------------------------------- render --- */
/* the reverb and the delay run a block behind: each block keeps its sends (fx_send[fx_par]) and
 * hears the returns of the block before, which the first core works out while the second renders:
 * time it would otherwise spend waiting. The delay reads FX_LEAD sooner to make up (fxbus_set_lead) */
#define FX_LEAD 256
static float fx_send[2][2][256] POOL;           /* [block parity][rev, dly][sample] */
static float wet_l[256] POOL, wet_r[256] POOL;
static uint8_t fx_par;
/* the drone's bus runs a block behind too, on the second core: each block's voices (both cores'
 * shares) are summed into dbus[bus_par], and the next block's core 2 runs the bus on them in place
 * while core 1 renders that block's own share. The drone is heard 5.8 ms later; nothing else is */
static float dbus[2][2][256] POOL;              /* [block parity][L, R][sample] */
static float dn2_l[256] POOL, dn2_r[256] POOL;
static float mono[256] POOL, vox_l[256] POOL, vox_r[256] POOL;
static float out_l[256] POOL, out_r[256] POOL, rev[256] POOL, dly[256] POOL;
static uint8_t vox_was_active, pulse_was_active, bus_par;
static float pulse_l[256] POOL, pulse_r[256] POOL, tex_l[256] POOL, tex_r[256] POOL, bloom_l[256] POOL, bloom_r[256] POOL;
static uint8_t bloom_was_active;
static uint8_t tex_was_active;
static uint8_t bus_due, bus_plan;               /* the last block planned voices: its bus runs now, on its plan */
static uint32_t bus_n;

/* SPLIT balances itself: what each core does besides the drone voices, and what one drone
 * oscillator costs, kept as running averages of the blocks' own timings (24 MHz ticks). Each block's
 * voices then go where the two cores finish closest together: of every way to share the sounding
 * voices, the one whose busier core is least busy. The split only changes when another is better by
 * more than BAL_HYST of the block, so voices do not hop from core to core on noise. Until the first
 * timings, the second core takes half the oscillators. */
#define BAL_A 0.0625f                           /* averaging: about 16 blocks (0.1 s) */
#define BAL_HYST 0.03f
static float bal_fix1, bal_fix2, bal_osc;       /* core 1's own work, core 2's, a drone oscillator */
static uint32_t bal_mask, bal_osc1, bal_osc2;   /* the split, and the oscillators each core rendered */
static uint32_t drone_mask2(uint32_t n)
{
    uint32_t all = (1u << DRONE_VOICES) - 1u;
    float cost[DRONE_VOICES];
    int v, total = 0;
    if (drone_core == DRONE_CORE1)
        return 0;
    if (drone_core == DRONE_CORE2)
        return all;
    for (v = 0; v < DRONE_VOICES; v++)
        total += drone_cost(&dn, v);
    if (bal_osc <= 0.0f) {                       /* no timings yet: half the oscillators */
        uint32_t m = 0;
        int two = 0;
        for (v = 0; v < DRONE_VOICES && 2 * two < total; v++)
            if (drone_cost(&dn, v)) {
                two += drone_cost(&dn, v);
                m |= 1u << v;
            }
        return bal_mask = m;
    }
    for (v = 0; v < DRONE_VOICES; v++)
        cost[v] = (float)drone_cost(&dn, v) * bal_osc;
    return bal_mask = balance_pick(bal_fix1, bal_fix2, cost, DRONE_VOICES, bal_mask,
                                   BAL_HYST * (float)PLAT_TICKS_PER_BLOCK(n));
}
static void balance_learn(void)                 /* after a block, from its stages' times */
{
    float osc = (float)(bal_osc1 + bal_osc2);
    bal_fix1 += ((float)(st_t[ST_CTRL] + st_t[ST_FXWET]) - bal_fix1) * BAL_A;
    bal_fix2 += ((float)(st_t[ST_DRNBUS] + st_t[ST_VOX] + st_t[ST_PULSE] + st_t[ST_TEX]) - bal_fix2) * BAL_A;
    if (osc > 0.0f) {
        float per = (float)(st_t[ST_DRN1] + st_t[ST_DRN2]) / osc;
        bal_osc = bal_osc > 0.0f ? bal_osc + (per - bal_osc) * BAL_A : per;
    }
}
static uint32_t mask_osc(uint32_t m)
{
    uint32_t o = 0;
    int v;
    for (v = 0; v < DRONE_VOICES; v++)
        if (m >> v & 1u)
            o += (uint32_t)drone_cost(&dn, v);
    return o;
}

/* the second core's job (or the first's, with one core): with arg bit 15 the drone's bus on the last
 * block's voices (DRN BUS), its drone voices (arg bits 9..13, the voices' mask) into dn2, VOX, PULSE
 * and TEXTURE. It times itself on the 24 MHz timer, which both cores read, and touches only the bus, its own
 * voices and buffers: nothing here is mixed */
#define C2_BUS 0x8000u
static void core2_job(uint32_t arg)
{
    uint32_t n = arg & 0xFFu ? arg & 0xFFu : 256u, mask = (arg >> 9) & 0x1Fu, t0 = plat_ticks24(), t = t0, i;
    if (arg & C2_BUS) {
        float *bl = dbus[bus_par ^ 1u][0], *br = dbus[bus_par ^ 1u][1];
        drone_bus_filter(&dn, bus_plan, bl, br);
        drone_bus_swarm(&dn, bus_plan, bl, br);
        st_t[ST_DRNBUS] = plat_ticks24() - t;
        t = plat_ticks24();
    }
    if (mask) {
        uint32_t tv = t;
        for (i = 0; i < n; i++)
            dn2_l[i] = dn2_r[i] = 0.0f;
        drone_voices(&dn, mask, dn2_l, dn2_r);
        t = plat_ticks24();
        st_t[ST_DRN2] = t - tv;
    }
    vox_was_active = (uint8_t)vox_active(&vox);
    if (vox_was_active) {
        uint32_t tv = t;
        for (i = 0; i < n; i++)
            vox_l[i] = vox_r[i] = 0.0f;
        vox_render(&vox, vox_l, vox_r, (int)n);
        t = plat_ticks24();
        st_t[ST_VOX] = t - tv;
    }
    vox_sounding = vox_was_active;
    pulse_was_active = (uint8_t)pulse_active(&pulse);
    if (pulse_was_active) {
        for (i = 0; i < n; i++)
            pulse_l[i] = pulse_r[i] = bloom_l[i] = bloom_r[i] = 0.0f;
        bloom_was_active = (uint8_t)pulse_blooming(&pulse);
        pulse_render(&pulse, pulse_l, pulse_r, bloom_l, bloom_r, (int)n);
        st_t[ST_PULSE] = plat_ticks24() - t;
    }
    t = plat_ticks24();
    tex_was_active = (uint8_t)texture_active(&tex);
    if (tex_was_active) {
        for (i = 0; i < n; i++)
            tex_l[i] = tex_r[i] = 0.0f;
        texture_render(&tex, tex_l, tex_r, (int)n);
        st_t[ST_TEX] = plat_ticks24() - t;
    }
    st_t[ST_CORE2] = plat_ticks24() - t0;
}

void engine_render(int32_t *out_lr, uint32_t n)
{
    uint32_t t0 = plat_ticks24(), t, i, k, done, arg, mask2 = 0;
    float vol = usb_full ? 1.0f : (float)plat_master() / 4096.0f, pk = 0.0f;
    float *dl = dbus[bus_par][0], *dr = dbus[bus_par][1];
    int on2, planned = 0, plan = 0;
    if (n > 256u)
        n = 256u;
    for (k = 0; k < ST_N; k++)
        st_t[k] = 0;
    /* CTRL: commands, MIDI in, the clock (its events at their sample), the drone's control steps */
    guard_apply();
    drain();
    test_tick(n);
    tclock_advance(&eng_clock, 0, &CLK_SINK);
    for (done = 0; done < n; done += k) {
        k = tclock_until(&eng_clock, n - done);
        tclock_advance(&eng_clock, k, &CLK_SINK);
    }
    {   /* the delay's tempo. Following a clock, the measured one wanders ~2% (its ticks are read at block
         * edges): averaged over ~half a second, and taken only when that is 0.4 BPM away */
        static float avg, dl_bpm;
        const float t = tclock_tempo(&eng_clock);
        if (!eng_clock.ext || avg < 1.0f)
            avg = dl_bpm = t;
        avg += (t - avg) * 0.01f;
        if (fm_fabsf(avg - dl_bpm) > 0.4f)
            dl_bpm = avg;
        fxbus_set_bpm(&fx, dl_bpm);
    }
    looper_tick(n);
    if (!testing) {                              /* the scene's glides, then the sound into the voices */
        jr_tick(&jr, n, &JSINK);
        if (land_cur != 0xFFu && jr.cur != land_cur && eng_jr.kick_land && jr.playing)
            hit(PULSE_KICK, 0.9f);               /* a new scene's key comes in (PRESET, MORPH, travelling): a kick lands */
        land_cur = jr.cur;
        tide_tick(n);
        conduct();
    }
    if (drone_active(&dn)) {                     /* before either core's voices */
        planned = 1;
        plan = drone_plan(&dn, (int)n);
        mask2 = drone_mask2(n);
    }
    t = plat_ticks24();
    st_t[ST_CTRL] = t - t0;
    /* core 2 starts (the last block's drone bus, its share of the voices, the rest); core 1 renders its
     * share of the voices and the effects returns meanwhile */
    arg = (n & 0xFFu) | (mask2 << 9) | (bus_due ? C2_BUS : 0u);
    on2 = plat_cpu2_run(core2_job, arg);
    t = plat_ticks24();                          /* (the simulator runs core 2's job inside the hand-off) */
    if (planned) {
        for (i = 0; i < n; i++)
            dl[i] = dr[i] = 0.0f;
        drone_voices(&dn, ~mask2 & ((1u << DRONE_VOICES) - 1u), dl, dr);
        st_t[ST_DRN1] = plat_ticks24() - t;
        t = plat_ticks24();
    }
    fxbus_wet_st(&fx, fx_send[fx_par ^ 1u][0], fx_send[fx_par ^ 1u][1], wet_l, wet_r, (int)n);
    st_t[ST_FXWET] = plat_ticks24() - t;
    t = plat_ticks24();
    if (!on2 || plat_cpu2_wait())
        core2_job(arg);                          /* one core (or the second failed): here */
    else
        st_t[ST_WAIT] = plat_ticks24() - t;
    t = plat_ticks24();
    bal_osc2 = planned && on2 ? mask_osc(mask2) : 0;   /* (one core: its job's voices ran here, untimed as DRONE 2) */
    bal_osc1 = planned ? mask_osc(~mask2 & ((1u << DRONE_VOICES) - 1u)) : 0;
    if (planned && mask2)                        /* this block's voices, both shares: the next block's bus */
        for (i = 0; i < n; i++) {
            dl[i] += dn2_l[i];
            dr[i] += dn2_r[i];
        }
    /* MIX: the voices by their gains into dry and the sends; out = dry + the returns, then the
     * distortion and the glue compressor */
    for (i = 0; i < n; i++)
        out_l[i] = out_r[i] = rev[i] = dly[i] = 0.0f;
    mix_targets(P_DRONE);
    mix_targets(P_VOX);
    mix_targets(P_PULSE);
    mix_targets(P_TEX);
    mix_targets(P_BLOOM);
    if (bus_due) {                               /* the drone: the last block's voices, through the bus */
        const float *bl = dbus[bus_par ^ 1u][0], *br = dbus[bus_par ^ 1u][1];
        uint32_t m = bus_n < n ? bus_n : n;      /* (the device's blocks are all 256: equal) */
        for (i = 0; i < m; i++)
            mono[i] = (bl[i] + br[i]) * 0.5f;
        add_glide(out_l, bl, &mix_glide[P_DRONE][GL_L], m);
        add_glide(out_r, br, &mix_glide[P_DRONE][GL_R], m);
        add_glide(rev, mono, &mix_glide[P_DRONE][GL_REV], m);
        add_glide(dly, mono, &mix_glide[P_DRONE][GL_DLY], m);
    }
    if (vox_was_active) {
        for (i = 0; i < n; i++)
            mono[i] = (vox_l[i] + vox_r[i]) * 0.5f;
        add_glide(out_l, vox_l, &mix_glide[P_VOX][GL_L], n);
        add_glide(out_r, vox_r, &mix_glide[P_VOX][GL_R], n);
        add_glide(rev, mono, &mix_glide[P_VOX][GL_REV], n);
        add_glide(dly, mono, &mix_glide[P_VOX][GL_DLY], n);
    }
    if (tex_was_active) {
        for (i = 0; i < n; i++)
            mono[i] = (tex_l[i] + tex_r[i]) * 0.5f;
        add_glide(out_l, tex_l, &mix_glide[P_TEX][GL_L], n);
        add_glide(out_r, tex_r, &mix_glide[P_TEX][GL_R], n);
        add_glide(rev, mono, &mix_glide[P_TEX][GL_REV], n);
        add_glide(dly, mono, &mix_glide[P_TEX][GL_DLY], n);
    }
    {   /* DUCK (PULSE 2): each kick dips the drone, VOX and the wind (and what they send), then lets them swell
         * back; the kick and BLOOM, added after, stay whole. Down in ~2 ms, back with the hit's ~0.35 s fall */
        const float depth = (float)eng_jr.kick[JR_KK_DUCK] * (0.8f / 127.0f);
        if (duck_env > 1e-4f || duck_g < 0.99999f) {
            float env = duck_env, g = duck_g;
            for (i = 0; i < n; i++) {
                g += (1.0f - depth * env - g) * 0.011f;
                env *= 0.999935f;
                out_l[i] *= g;
                out_r[i] *= g;
                rev[i] *= g;
                dly[i] *= g;
            }
            duck_env = fm_flush(env);
            duck_g = g;
        }
    }
    if (pulse_was_active) {
        for (i = 0; i < n; i++)
            mono[i] = (pulse_l[i] + pulse_r[i]) * 0.5f;
        add_glide(out_l, pulse_l, &mix_glide[P_PULSE][GL_L], n);
        if (bloom_was_active) {
            float *bm = dly;                         /* (its mono into the sends straight away: mono is the kick's) */
            uint32_t j;
            add_glide(out_l, bloom_l, &mix_glide[P_BLOOM][GL_L], n);
            add_glide(out_r, bloom_r, &mix_glide[P_BLOOM][GL_R], n);
            for (j = 0; j < n; j++)
                bloom_l[j] = (bloom_l[j] + bloom_r[j]) * 0.5f;
            add_glide(rev, bloom_l, &mix_glide[P_BLOOM][GL_REV], n);
            add_glide(bm, bloom_l, &mix_glide[P_BLOOM][GL_DLY], n);
        }
        add_glide(out_r, pulse_r, &mix_glide[P_PULSE][GL_R], n);
        add_glide(rev, mono, &mix_glide[P_PULSE][GL_REV], n);
    }
    {
        float *sr = fx_send[fx_par][0], *sd = fx_send[fx_par][1];
        for (i = 0; i < n; i++) {
            sr[i] = rev[i];                      /* for the next block */
            sd[i] = dly[i];
            out_l[i] += wet_l[i];
            out_r[i] += wet_r[i];
        }
        for (i = n; i < 256u; i++)               /* (a shorter block: the rest sends nothing) */
            sr[i] = sd[i] = 0.0f;
    }
    fx_par ^= 1u;
    bus_due = (uint8_t)planned;                  /* this block's voices: the next block's bus */
    bus_plan = (uint8_t)plan;
    bus_n = n;
    bus_par ^= 1u;
    /* the master stage, then the codec's scale (OUTPUT: all of it, from the mix on) */
    master_process_st(&mst, out_l, out_r, (int)n, vol);
    for (i = 0; i < n; i++) {
        float l = out_l[i], r = out_r[i];
        eng_out_clips += (fm_fabsf(l) > out_lim) + (fm_fabsf(r) > out_lim);
        l = l > out_lim ? out_lim : l < -out_lim ? -out_lim : l;
        r = r > out_lim ? out_lim : r < -out_lim ? -out_lim : r;
        out_lr[2u * i] = (int32_t)(l * out_scale);
        out_lr[2u * i + 1u] = (int32_t)(r * out_scale);
        pk = fm_maxf(pk, fm_maxf(fm_fabsf(l), fm_fabsf(r)));
    }
    eng_quiet_frames = pk < 2.5e-4f ? (eng_quiet_frames + n > 0x7FFFFFFFu ? 0x7FFFFFFFu : eng_quiet_frames + n) : 0;
    {
        uint32_t q = (uint32_t)(fm_minf(pk, 1.0f) * 32767.0f);
        if (q > eng_level)
            eng_level = (uint16_t)q;
    }
    st_t[ST_OUT] = plat_ticks24() - t;
    st_t[ST_CORE1] = plat_ticks24() - t0;
    if (on2)
        balance_learn();                         /* (one core: there is nothing to balance) */
    if (!on2)
        st_t[ST_CORE2] = 0;                      /* (its job ran on the first core: counted there) */
    bench_block(n);
}

void engine_init(void)
{
    drone_init(&dn);
    drone_glide(&dn, 5.0f);                      /* a voice moving to a new scene's note: slowly */
    drone_swarm_buffer(&dn, swarm_l, swarm_r);
    vox_init(&vox);
    pulse_init(&pulse);
    texture_init(&tex);
    fxbus_init(&fx, dly_buf, DLY_LEN);
    fxbus_reverb_buffers(&fx, rv_buf, rv_ps);
    fxbus_set_lead(&fx, FX_LEAD);
    master_init(&mst);
    tclock_init(&eng_clock);
    scene_default();
    conduct_reset();
    jr_preset(0, &eng_jr);                       /* (until settings.c loads the saved one: journey_load_work) */
    jr_init(&jr, &eng_jr);
    looper_init(&lp);
    jr_restart(&jr, &JSINK);                     /* the drone in its key */
}
