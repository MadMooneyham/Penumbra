/* SPDX-License-Identifier: GPL-3.0-only */
/* Penumbra's user interface: HOME, where you play, and a page one press away for everything else.
 *
 *   HOME     the corona: the Lunar Eclipse Forge mark on the eclipsed moon, its corona pulsing with
 *            the music, a bead on the rim for each drone voice, a star for each note you play. Under
 *            it the scene, the looper, FREEZE. KNOBS 1-4: the macros DRONE (its filter and body), VOX
 *            (its brightness), SPACE, TONE.
 *   SHAPE    a voice's sound, four knobs each, ALGO its level (ENV again, or SELECT: the next page):
 *            DRONE filter, body, swarm, wave; DRONE 2 its own movement: rate, sweep, width, drift; VOX
 *            (the sound playing) bright, attack, release, shimmer; VOX 2 wave, filter, reso, glide; VOX 3
 *            detune, B octave, B mix, env; PULSE drop, decay, click, space; TEXTURE colour, sweep, rate,
 *            width; TIDES the slow swell under it all: rate, drone, space, vox (ALGO its shape). Saved
 *            with the journey. ENV from elsewhere opens the page of what a hold last shaped
 *   SCENE    the journey's scenes, field by field (SELECT: the field, KNOB 1: the scene, 2-4: change
 *            it), ROOM and HALO its space; SEL stores the moment as a new scene
 *   FX       the reverb and the delay, each with a second row (SELECT: the row)
 *   JOURNEY  the 6 presets and 8 user slots: SEL opens one, SAVE stores the one playing in a slot
 *   SYSTEM   the settings, a list: SELECT moves, any knob (or SEL) changes the row
 *   BENCH    the benchmark: each stage of the render, average and worst block; SEL: the load test
 *
 * Buttons, one job each (they act when let go; held, they say what they do instead):
 *   HOME home, ENV SHAPE, EDIT SCENE, FX FX, LFO JOURNEY, GLO SYSTEM then BENCH, SEQ the clock (starts
 *   and stops, with a fade), SAVE saves now, SEL the page's action, OCT- / OCT+ the white keys' octave.
 *   The looper: REC records (again: it plays; again: a layer over it), PLAY plays or stops it (held:
 *   the last layer undone), REC with PLAY clears it. ARP: FREEZE, the notes held keep sounding.
 * Keys: white VOX in the scene's key; black 1-5 latch the drone voices (when let go; a SWELL voice:
 * played when pressed), 6 PULSE's kick, 7 its BLOOM (held: shape it), 8-11 pick VOX's sound (held: shape it). ALGO: the tempo
 * (SHAPE: the voice's level). PRESET: the next scene, or the one before (on JOURNEY: the list).
 * SELECT on HOME: MORPH, the way to the next scene (or the one before) by hand. Every page but BENCH
 * goes home after 30 s idle.
 *
 * Holds: the knobs play something else while one is held, on any page.
 *   a drone key   that voice's LEVEL, TONE, DETUNE, OCTAVE, ALGO HELD or SWELL; it stays (the key
 *                 does not latch)
 *   FX            THROWS: SHIMMER, FEEDBACK, FREEZE, DIP (left a low-pass, right a high-pass), ALGO WARP
 *                 (the delay's time bent); let go, they drift back
 *   a white key   BENDS VOX: BRIGHT, VIBRATO, SHIMMER, RELEASE; let go, they drift back
 * SAVE while holding FX or a white key keeps what the knobs did: the bends go into VOX's sound, the
 * throws stay where they are until FX is held again.
 *
 * The screen is three bands (header, main, knob strip), each drawn into Felucca's canvas and
 * blitted only where its pixels changed: SPI time is the scarce thing. */
#include "penumbra.h"
#include "../dsp/fastmath.h"

/* ================================================================ model === */
static const int8_t KEY_WHITE[NKEYS] = {0, -1, 1, -1, 2, -1, 3, 4, -1, 5, -1, 6, 7, -1, 8, -1, 9, -1, 10, 11, -1, 12, -1, 13, 14, -1, 15};
static const int8_t KEY_BLACK[NKEYS] = {-1, 0, -1, 1, -1, 2, -1, -1, 3, -1, 4, -1, -1, 5, -1, 6, -1, 7, -1, -1, 8, -1, 9, -1, -1, 10, -1};
static uint8_t BLACK_KEY[11], WHITE_KEY[16];

enum { V_HOME, V_SHAPE, V_SCENE, V_FX, V_JOURNEY, V_SYSTEM, V_BENCH, V_SOUNDS, V_LOOP, V_SCENES, NVIEWS };
static const char *const VIEW_N[NVIEWS] = {"HOME", "SHAPE", "SCENE", "FX", "JOURNEY", "SYSTEM", "BENCH", "SOUNDS", "LOOP", "SCENES"};

#define HELP_MS 600u                       /* held this long, a button says what it does instead */
#define HELP_HOLD_MS 1500u                 /* (FX, a hold too: later, and not once the knobs have moved) */
#define IDLE_HOME_MS 30000u
#define BACK_S 2.0f                        /* a throw or a bend let go drifts back over this, from all the way */

enum { L_PAGE, L_DRONE, L_VSOUND, L_BLOOM, L_THROW, L_BEND, L_SOUND, L_KICK };   /* what the controls play: the page's, or a hold's */
#define AB_GLIDE_S 2.0f                    /* A/B: the blend follows SELECT, all the way in this */
#define LOAD_GLIDE_S 2.0f                  /* a sound from the library glides in over this */
#define NCC 66                             /* the controls MIDI CCs reach (CCMAP) */

typedef struct {
    uint8_t view;
    int8_t oct;                        /* the white keys' octave, -2..+2 */
    uint8_t row;                       /* SYSTEM's row */
    uint8_t vsel, ssel, srow, fxrow, jrow;
    uint8_t lrow, ldel, lpage;         /* LOOP: the layer shown; SEL pressed once on it (again takes it out);
                                        * its knobs' page (0 LEVEL..MUTE, 1 PAN..SWELL: ENV) */
    uint32_t ldel_t;
    int8_t sdest;                      /* the scene PRESET sent it to (-1: none) */
    uint32_t btn, keys;                /* held, as last seen */
    uint32_t press_t[NB], helped;      /* when each button went down; held long enough to say its job */
    char msg[28];
    uint32_t msg_until;
    uint32_t frame;
    uint8_t dirty;                     /* the settings or the journey changed since they were saved */
    uint32_t act_t;                    /* the last change (a save waits for quiet) */
    uint32_t touch_t;                  /* the last touch (pages go home when idle) */
    uint32_t enc_t[8];                 /* each knob's last click (EN_*): a fast turn goes further */
    int8_t enc_dir[8];                 /* and which way it went (a click straight back: the detent's snap) */
    uint8_t enc_run[8];                /* its quick clicks in a row */
    uint8_t enc_bounce[8];             /* a click back not taken: the next click the first way, as soon, is its
                                        * bounce back, and not taken either */
    uint8_t mult;                      /* the knob being handled now: 1, 2 or 3 a click (amounts only) */
    uint8_t stars;                     /* notes played since the last frame: a star each */
    /* the holds */
    uint8_t dheld, dturned;            /* drone keys held (bit v); a knob moved while they were */
    uint8_t vheld;                     /* VOX's sound keys held (bit s) */
    uint8_t bheld;                     /* BLOOM's key held */
    uint8_t kheld;                     /* the kick's key held */
    int8_t ctl_last[7];                /* KNOBS: CC RELATIVE: each knob's last turn, + or - steps (the screen's) */
    uint8_t bring_j, bring_s;          /* SCENES' BRING IN (K3): the journey (presets, then user slots), its scene */
    uint8_t bring_on;                  /* K3 turned on the scene shown: SEL brings that one in */
    uint8_t dtv;                       /* SHAPE's DRONE VOICES: the voice shown (0 .. 4) */
    uint8_t bvel[11];                  /* each black key's velocity as MIDI last pressed it (the hands: 110) */
    uint16_t wheld;                    /* white keys held (bit w) */
    uint32_t used;                     /* buttons held as a hold this press: they do not act when let go */
    float thr[4], bend[4];             /* THROWS 0..127 (PF_SHIMMER..; DIP -127..127), BENDS -64..64 (PF_BRIGHT..) */
    float warp;                        /* WARP (ALGO, FX held): -127 .. 127 */
    float thr_base[4], warp_base;      /* where the throws rest (HOME's THROWS page, or kept): FX let go, back there */
    int16_t sent[PF_N];                /* what the engine has */
    uint8_t thr_kept, thr_back, bend_back;
    float pitch;                       /* PITCH (ALGO, a white key held): -127 .. 127 of the bend range */
    uint8_t pitch_kept, pitch_back;    /* SAVE: it stays until the next note */
    uint8_t sleep, sleep_step;         /* SLEEP's choice; how far its letting go has got */
    uint32_t sleep_at;                 /* when it is all gone */
    uint32_t lp_edits;                 /* the loop's, as last seen (a change: it is saved) */
    uint8_t rs_what;                   /* RESET asked for (a SHAPE page, RS_ALL; 0 none) ... */
    uint32_t rs_until;                 /* ... until then */
    uint32_t perf_t;                   /* the last drift */
    float sb_last;                     /* the scenes' place between A and B last put into the sound (-1: none yet) */
    float ab_goal, ab_now;             /* A/B: where SELECT has sent the blend, where it is (0 A .. 1 B) */
    uint8_t snd_row;                   /* SOUNDS' row */
    float load_t;                      /* a library sound gliding in: 0 .. 1 (1: none) */
    /* MIDI (the DAW) */
    uint32_t midi_keys;                /* the black keys MIDI holds down (bit: key), beside the hands' */
    uint32_t hand_keys;                /* the hands' own, as last seen (their changes go out as notes) */
    uint8_t cc_sent[NCC];              /* each CC's value as last sent or taken (0xFF: not yet known) */
} ui_t;
static ui_t ui;

/* ============================================================ text helpers === */
static char *put_s(char *b, const char *s)
{
    while (*s)
        *b++ = *s++;
    *b = 0;
    return b;
}
static char *put_i(char *b, int v)
{
    char t[12];
    int n = 0, neg = v < 0;
    uint32_t u = (uint32_t)(neg ? -v : v);
    do {
        t[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u);
    if (neg)
        *b++ = '-';
    while (n)
        *b++ = t[--n];
    *b = 0;
    return b;
}
static char *put_d1(char *b, uint32_t x10)        /* 123 -> "12.3" */
{
    b = put_i(b, (int)(x10 / 10u));
    *b++ = '.';
    *b++ = (char)('0' + x10 % 10u);
    *b = 0;
    return b;
}
static char *put_sgn(char *b, int v) { return put_i(put_s(b, v > 0 ? "+" : ""), v); }
/* what the screen shows of a setting (each is kept 0..127): a share, 0 .. 100%; an offset from as made
 * (64), -100 .. +100%. A LEVEL is its own number: 100% as made */
static int pct_of(int x) { return (x * 100 + 63) / 127; }
static char *put_pct(char *b, int x) { return put_s(put_i(b, pct_of(x)), "%"); }
static char *put_spct(char *b, int off)           /* off: -64 .. +63 (or a hand's move, -127 .. 127: halved) */
{
    int p = off >= 0 ? (off * 100 + 31) / 63 : -((-off * 100 + 32) / 64);
    return put_s(put_sgn(b, p > 100 ? 100 : p < -100 ? -100 : p), "%");
}

static void say_as(const char *a, const char *b, uint32_t flags)
{
    const char *p;
    uint32_t n = 0;                               /* the header shows what fits (the reader hears it all) */
    for (p = a; *p && n < sizeof ui.msg - 1u; p++)
        ui.msg[n++] = *p;
    for (p = b; p && *p && n < sizeof ui.msg - 1u; p++)
        ui.msg[n++] = *p;
    ui.msg[n] = 0;
    ui.msg_until = plat_ms() + 1300u;
    ann_say(a, b, flags);                         /* and to a screen reader (announce.c) */
}
static void say(const char *a, const char *b) { say_as(a, b, ANN_NOW); }
static void warn(const char *a, const char *b) { say_as(a, b, ANN_NOW | ANN_KEEP); }
static void say_n(const char *a, int v)
{
    char t[12];
    put_i(t, v);
    say(a, t);
}
enum { D_SET = 1, D_JR = 2, D_LOOP = 4 };        /* what is not saved: the settings, the journey, the loop */
static void changed_as(int what)
{
    ui.dirty |= (uint8_t)what;
    ui.act_t = plat_ms();
}
static void changed(void) { changed_as(D_SET); }
static void changed_jr(void) { changed_as(D_JR); }
static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int wrap_i(int v, int n) { return ((v % n) + n) % n; }

/* MIDI out for a DAW (MIDI CC OUT): a CC or program change on the channel, unless it is MIDI's own being
 * applied (midi_take: a DAW playing its automation back hears nothing echoed) */
static uint8_t midi_applying;
static void midi_ctl_send(int status, int d1, int d2)
{
    if (cfg.midi_ch && !(cfg.midi_quiet & 2u) && !midi_applying)
        engine_midi_send(status | (cfg.midi_ch - 1), d1, d2);
}
/* program changes: 0-7 the journey's scenes, 8-13 the presets, 16-23 the user slots */
#define PC_PRESET 8
#define PC_USER 16

/* ================================================================ settings === */
/* SYSTEM's rows: a setting, its choices, and what a change does */
enum { R_CLKOUT, R_CLKIN, R_MIDICH, R_NOTESOUT, R_LOOPOUT, R_CCOUT, R_KNOBS, R_CORES, R_DRNCORE, R_OUTLOUD, R_USBFULL, R_AUTOPLAY,
       R_BEND, R_SLEEP, R_RESET, R_ABOUT, NROWS };
static const char *const ROW_N[NROWS] = {"MIDI CLOCK OUT", "FOLLOW CLOCK IN", "MIDI CHANNEL", "MIDI NOTES OUT",
                                         "LOOP NOTES OUT", "MIDI CC OUT", "KNOBS", "2ND CORE", "DRONE CORE", "OUTPUT LEVEL", "USB AUDIO",
                                         "PLAY AT POWER-ON", "BEND RANGE", "SLEEP", "RESET SOUND", "ABOUT"};
static const char *const KNOBS_N[] = {"PENUMBRA", "CC ABSOLUTE", "CC RELATIVE"};   /* (on HOME, fixed CCs out: a value, or each turn) */
/* SLEEP: in so many minutes it lets everything go (this session's: not saved) */
#define SLEEPS 5
static const uint8_t SLEEP_MIN[SLEEPS] = {0, 20, 40, 60, 90};
static const char *const ONOFF_N[] = {"OFF", "ON"};
static const char *const CORE_N[] = {"1ST", "2ND", "SPLIT"};
static const char *const LOUD_N[] = {"NORMAL", "LOUD"};
static const char *const USB_N[] = {"MASTER", "FULL", "USB ONLY"};   /* (USB ONLY: the FM-1's own outputs silent
                                                                       * while a computer takes its USB audio) */

static int row_n(int r)                           /* choices; 0: not a setting */
{
    return r == R_MIDICH ? 17 : r == R_DRNCORE || r == R_USBFULL || r == R_KNOBS ? 3 : r == R_BEND ? BEND_RANGES : r == R_SLEEP ? SLEEPS
           : r == R_ABOUT || r == R_RESET ? 0 : 2;
}
static int row_get(int r)
{
    switch (r) {
    case R_CLKOUT: return cfg.clk_out;
    case R_CLKIN: return cfg.clk_in;
    case R_MIDICH: return cfg.midi_ch;
    case R_NOTESOUT: return !(cfg.midi_quiet & 1u);
    case R_LOOPOUT: return cfg.loop_out;
    case R_CCOUT: return !(cfg.midi_quiet & 2u);
    case R_KNOBS: return cfg.knobs;
    case R_CORES: return !cfg.one_core;
    case R_DRNCORE: return cfg.drone_core;
    case R_OUTLOUD: return cfg.out_loud;
    case R_USBFULL: return cfg.usb_full;
    case R_AUTOPLAY: return cfg.autoplay;
    case R_BEND: return cfg.bend % BEND_RANGES;
    case R_SLEEP: return ui.sleep;
    default: return 0;
    }
}
static void row_text(int r, char *b)
{
    int v = row_get(r);
    switch (r) {
    case R_MIDICH:
        if (v)
            put_i(b, v);
        else
            put_s(b, "OFF");
        break;
    case R_DRNCORE: put_s(b, CORE_N[v]); break;
    case R_OUTLOUD: put_s(b, LOUD_N[v]); break;
    case R_USBFULL: put_s(b, USB_N[v]); break;
    case R_KNOBS: put_s(b, KNOBS_N[v % 3]); break;
    case R_BEND: put_s(put_i(b, BEND_SEMIS[v]), " SEMITONES"); break;
    case R_SLEEP:
        if (v)
            put_s(put_i(b, SLEEP_MIN[v]), " MIN");
        else
            put_s(b, "OFF");
        break;
    case R_LOOPOUT:                               /* ON: on its own channel, MIDI CHANNEL's + 2 */
        if (v && cfg.midi_ch)
            put_i(put_s(b, "ON, CH "), (cfg.midi_ch + 1) % 16 + 1);
        else
            put_s(b, v ? "ON (MIDI OFF)" : "OFF");
        break;
    case R_RESET: put_s(b, "SEL TWICE"); break;
    case R_ABOUT: put_s(put_s(put_s(b, FW_NAME), " "), PEN_VERSION); break;
    default: put_s(b, ONOFF_N[v ? 1 : 0]); break;
    }
}
static void row_set(int r, int v)
{
    int n = row_n(r);
    char b[24];
    if (!n)
        return;
    v = wrap_i(v, n);
    if (v == row_get(r))
        return;
    switch (r) {
    case R_CLKOUT: cfg.clk_out = (uint8_t)v; break;
    case R_CLKIN: cfg.clk_in = (uint8_t)v; break;
    case R_MIDICH: cfg.midi_ch = (uint8_t)v; break;
    case R_NOTESOUT: cfg.midi_quiet = (uint8_t)((cfg.midi_quiet & ~1u) | (v ? 0u : 1u)); break;
    case R_LOOPOUT: cfg.loop_out = (uint8_t)v; break;
    case R_CCOUT: cfg.midi_quiet = (uint8_t)((cfg.midi_quiet & ~2u) | (v ? 0u : 2u)); break;
    case R_CORES: cfg.one_core = (uint8_t)!v; break;
    case R_DRNCORE: cfg.drone_core = (uint8_t)v; break;
    case R_OUTLOUD: cfg.out_loud = (uint8_t)v; break;
    case R_USBFULL: cfg.usb_full = (uint8_t)v; break;
    case R_KNOBS: cfg.knobs = (uint8_t)v; break;
    case R_AUTOPLAY: cfg.autoplay = (uint8_t)v; break;
    case R_BEND: cfg.bend = (uint8_t)v; break;
    case R_SLEEP:                                 /* (now: from now) */
        ui.sleep = (uint8_t)v;
        ui.sleep_at = plat_ms() + (uint32_t)SLEEP_MIN[v] * 60000u;
        ui.sleep_step = 0;
        break;
    default: break;
    }
    if (r != R_SLEEP) {
        settings_apply();
        changed();
    }
    row_text(r, b);
    if (r == R_CORES)
        say(v ? "2ND CORE ON" : "2ND CORE OFF", ": AT THE NEXT POWER-ON");
    else {
        char t[40];
        put_s(put_s(put_s(t, ROW_N[r]), " "), b);
        say(t, 0);
    }
}

/* saved when the output has been silent a second and nothing changed for two: a flash erase stops
 * the audio for a moment, so never under a sound (a journey playing never falls silent: SAVE, or
 * STOP, and it saves when its tails have gone). SAVE saves at once, whatever plays. */
#define SAVE_QUIET_MS 2000u
#define SAVE_SILENT_MS 1000u
static void save_now(void)                        /* what changed (SAVE with nothing changed: both) */
{
    int what = ui.dirty ? ui.dirty : D_SET | D_JR | D_LOOP, bad = 0;
    if (bk_holding())
        return;                                   /* (a restore coming in: the unit starts again with it) */
    if (what & D_LOOP) {                          /* (recording: it waits for the next) */
        int r = loop_save_work();
        if (r == 0)
            ui.dirty &= (uint8_t)~D_LOOP;
        else if (r < 0)
            bad = 1;
    }
    if ((what & D_SET) && settings_save() == 0)
        ui.dirty &= (uint8_t)~D_SET;
    else if (what & D_SET)
        bad = 1;
    if ((what & D_JR) && journey_save_work() == 0)
        ui.dirty &= (uint8_t)~D_JR;
    else if (what & D_JR)
        bad = 1;
    if (bad) {
        ui.act_t = plat_ms();                     /* (and again after the next quiet, not every frame) */
        warn("NOT SAVED", 0);
    } else {
        say("SAVED", 0);
    }
}
static void autosave(void)
{
    if (ui.dirty && plat_ms() - ui.act_t >= SAVE_QUIET_MS && engine_quiet_ms() >= SAVE_SILENT_MS)
        save_now();
}

/* ============================================================ the journey === */
static const scene_t *scene_sel(void) { return &eng_jr.scene[ui.ssel % (eng_jr.nscenes ? eng_jr.nscenes : 1)]; }
static const char *const MACRO_N[NMACROS] = {"DRONE", "VOX", "SPACE", "TONE"};

/* SCENE's fields */
/* (ROOM: the reverb's size and decay, HALO: its shimmer, each over the FX page's: they glide with the scene) */
/* (SOUND A-B: where the sound is between A and B in this scene, gliding there with it; TRAVELS: the whole
 * journey's, not the scene's: it moves on by itself) */
enum { SF_KEY, SF_SCALE, SF_PEDAL, SF_VOICING, SF_BRIGHT, SF_REG, SF_SPACE, SF_ROOM, SF_HALO, SF_WIND, SF_COLOUR,
       SF_SOUND, SF_TRAVEL, SF_LAND, NSF };
static const char *const SF_N[NSF] = {"KEY", "SCALE", "DRONE ROOT", "VOICING", "VOX BRIGHTNESS", "VOX REGISTER",
                                      "SPACE", "ROOM", "HALO", "WIND", "WIND COLOUR", "SOUND A-B", "TRAVELS", "LANDS"};
static uint8_t *sf_ptr(scene_t *s, int f)
{
    switch (f) {
    case SF_KEY: return &s->root;
    case SF_SCALE: return &s->scale;
    case SF_PEDAL: return &s->pedal;
    case SF_VOICING: return &s->voicing;
    case SF_BRIGHT: return &s->bright;
    case SF_REG: return &s->reg;
    case SF_SPACE: return &s->space;
    case SF_ROOM: return &s->room;
    case SF_HALO: return &s->halo;
    case SF_WIND: return &s->tex;
    case SF_SOUND: return &s->blend;
    case SF_TRAVEL: return &eng_jr.travel;
    case SF_LAND: return &eng_jr.kick_land;
    default: return &s->colour;
    }
}
static void sf_text(const scene_t *s, int f, char *b)
{
    switch (f) {
    case SF_KEY: put_s(b, jr_root_name(s->root)); break;
    case SF_SCALE: put_s(b, jr_scale_name(s->scale)); break;
    case SF_PEDAL: put_s(b, s->pedal ? jr_root_name(s->pedal - 1) : "THE KEY"); break;
    case SF_VOICING: put_s(b, jr_voicing_name(s->voicing)); break;
    case SF_REG: put_i(b, s->reg); break;
    case SF_SOUND:
        if (s->blend)
            put_s(put_pct(b, s->blend), " B");
        else
            put_s(b, "STAYS");
        break;
    case SF_TRAVEL:
        if (eng_jr.travel)
            put_s(put_i(put_s(b, "EVERY "), JR_TRAVEL_BARS[eng_jr.travel % JR_TRAVEL_N]), " BARS");
        else
            put_s(b, "BY HAND");
        break;
    case SF_LAND: put_s(b, eng_jr.kick_land ? "A KICK" : "QUIETLY"); break;   /* (the journey's: each new key, a kick) */
    case SF_ROOM:
    case SF_HALO: put_spct(b, *sf_ptr((scene_t *)s, f) - 64); break;
    default: put_pct(b, *sf_ptr((scene_t *)s, f)); break;
    }
}
static void sf_turn(int f, int e)
{
    scene_t *s = &eng_jr.scene[ui.ssel % (eng_jr.nscenes ? eng_jr.nscenes : 1)];
    uint8_t *p = sf_ptr(s, f);
    char b[24], t[40];
    switch (f) {
    case SF_KEY: *p = (uint8_t)wrap_i(*p + e, 12); break;
    case SF_SCALE: *p = (uint8_t)wrap_i(*p + e, NSCALES); break;
    case SF_PEDAL: *p = (uint8_t)wrap_i(*p + e, 13); break;   /* (a root not in the key: the key's) */
    case SF_VOICING: *p = (uint8_t)wrap_i(*p + e, NVOICINGS); break;
    case SF_REG: *p = (uint8_t)clamp_i(*p + e, 2, 6); break;
    case SF_TRAVEL: *p = (uint8_t)clamp_i(*p + (e > 0 ? 1 : -1), 0, JR_TRAVEL_N - 1); break;
    case SF_LAND: *p = (uint8_t)(e > 0); break;
    default: *p = (uint8_t)clamp_i(*p + 2 * e * ui.mult, 0, 127); break;
    }
    changed_jr();
    sf_text(s, f, b);
    put_s(put_s(put_s(t, SF_N[f]), " "), b);
    say(t, 0);
}

/* SCENES (EDIT again): the journey, a scene a row, and a row after the last for a scene more (eight at most).
 * SELECT: the scene. K1: how long it STAYS when the journey travels by itself: SKIPPED (travelling, PRESETS and
 * MORPH pass it by; SCENE and MIDI still open it), AS TRAVELS, or 4 .. 128 BARS of its own (it moves on even with
 * TRAVELS by hand). K2: it moves earlier or later (the scene playing plays on). K3: a scene of any journey (the
 * presets, then the user slots that hold one), and SEL brings it in over the scene shown, or after the last.
 * K4: TRAVELS, the journey's. SEL, nothing picked: SCENE, the scene shown's sound */
#define BRING_N (JR_PRESETS + JR_USER)
static const journey_t *bring_src(int j)
{
    static journey_t tmp;
    if (j < JR_PRESETS) {
        jr_preset(j, &tmp);
        return &tmp;
    }
    return journey_slot(j - JR_PRESETS);
}
static const char *bring_name(int j) { return j < JR_PRESETS ? jr_preset_name(j) : journey_slot_name(j - JR_PRESETS); }
static void bring_text(char *b)                   /* "ECLIPSE 3" (b: 24 at least) */
{
    const journey_t *s = bring_src(ui.bring_j % BRING_N);
    put_i(put_s(put_s(b, bring_name(ui.bring_j % BRING_N)), " "), s && s->nscenes ? ui.bring_s % s->nscenes + 1 : 1);
}
static void bring_key(char *b)                    /* the picked scene's key: "D DORIAN" */
{
    const journey_t *s = bring_src(ui.bring_j % BRING_N);
    const scene_t *sc = s && s->nscenes ? &s->scene[ui.bring_s % s->nscenes] : 0;
    if (sc)
        put_s(put_s(put_s(b, jr_root_name(sc->root)), " "), jr_scale_name(sc->scale));
    else
        b[0] = 0;
}
static void bring_step(int dir)                   /* K3: the next scene of them all, journey after journey */
{
    const journey_t *s = bring_src(ui.bring_j % BRING_N);
    int j = ui.bring_j % BRING_N, i = (int)ui.bring_s + dir, n;
    if (!ui.bring_on)                             /* (the first turn: the one picked last, as it was) */
        i = ui.bring_s;
    if (s && i >= 0 && i < s->nscenes) {
        ui.bring_s = (uint8_t)i;
        return;
    }
    for (n = 0; n < BRING_N; n++) {               /* (the empty slots passed by) */
        j = wrap_i(j + dir, BRING_N);
        if ((s = bring_src(j)) != 0 && s->nscenes)
            break;
    }
    ui.bring_j = (uint8_t)j;
    ui.bring_s = (uint8_t)(s && dir < 0 ? s->nscenes - 1 : 0);
}
static int scn_rows(void) { return eng_jr.nscenes < JR_SCENES ? eng_jr.nscenes + 1 : eng_jr.nscenes; }
static void stays_text(const scene_t *s, char *b)
{
    if (s->skip)
        put_s(b, "SKIPPED");
    else if (s->stays && s->stays < JR_STAY_N)
        put_s(put_i(b, JR_STAY_BARS[s->stays]), " BARS");
    else
        put_s(b, "AS TRAVELS");
}
static void scenes_row(int i, char *name, char *val)   /* a row: "3  D DORIAN", "16 BARS" (name: 32) */
{
    if (i >= eng_jr.nscenes) {
        put_s(name, "+ A SCENE MORE");
        val[0] = 0;
        return;
    }
    put_s(put_s(put_s(put_s(put_i(name, i + 1), "  "), jr_root_name(eng_jr.scene[i].root)), " "),
          jr_scale_name(eng_jr.scene[i].scale));
    stays_text(&eng_jr.scene[i], val);
}
static void scenes_knob(int k, int e)
{
    const int n = eng_jr.nscenes;
    char b[24], c[24], t[64];
    if (k == 3) {                                 /* K4: TRAVELS */
        sf_turn(SF_TRAVEL, e);
        return;
    }
    if (k == 2) {                                 /* K3: a scene to bring in */
        bring_step(e > 0 ? 1 : -1);
        ui.bring_on = 1;
        bring_text(b);
        bring_key(c);
        put_s(put_s(put_s(put_s(t, b), ", "), c), ui.ssel < n ? ". SEL BRINGS IT IN" : ". SEL ADDS IT");
        say(t, 0);
        return;
    }
    if (ui.ssel >= n) {
        say("A SCENE MORE: K3 PICKS ONE", 0);
        return;
    }
    if (k == 0) {                                 /* K1: STAYS, SKIPPED below AS TRAVELS */
        scene_t *s = &eng_jr.scene[ui.ssel];
        int v = s->skip ? -1 : s->stays < JR_STAY_N ? s->stays : 0;
        v = clamp_i(v + (e > 0 ? 1 : -1), -1, JR_STAY_N - 1);
        s->skip = (uint8_t)(v < 0);
        s->stays = (uint8_t)(v < 0 ? 0 : v);
        changed_jr();
        stays_text(s, b);
        put_s(put_s(put_i(put_s(t, "SCENE "), ui.ssel + 1), ": "), b);
        say(t, 0);
    } else if (k == 1) {                          /* K2: earlier or later */
        const int to = clamp_i(ui.ssel + (e > 0 ? 1 : -1), 0, n - 1);
        if (to != ui.ssel) {
            engine_scene_swap(ui.ssel, to);
            ui.ssel = (uint8_t)to;
            changed_jr();
        }
        say_n("NOW SCENE ", ui.ssel + 1);
    }
}
static void set_view(int v);
static void scenes_sel(void)                      /* SEL: the scene picked in, or SCENE, the scene shown's sound */
{
    const int n = eng_jr.nscenes, to = ui.ssel < n ? ui.ssel : n;
    const journey_t *src;
    char b[24], t[48];
    if (!ui.bring_on) {
        if (ui.ssel >= n)
            say("A SCENE MORE: K3 PICKS ONE", 0);
        else
            set_view(V_SCENE);
        return;
    }
    src = bring_src(ui.bring_j % BRING_N);
    if (!src || !src->nscenes || to >= JR_SCENES) {
        warn("NOTHING TO BRING IN", 0);
        return;
    }
    eng_jr.scene[to] = src->scene[ui.bring_s % src->nscenes];
    eng_jr.scene[to].skip = 0;                    /* (brought in: it plays) */
    if (to >= n)
        eng_jr.nscenes = (uint8_t)(n + 1);
    ui.bring_on = 0;
    changed_jr();
    bring_text(b);
    put_s(put_s(put_i(put_s(t, to >= n ? "ADDED: SCENE " : "SCENE "), to + 1), ": "), b);
    say(t, 0);
}

static void store_scene(void)
{
    scene_t s;
    int n = eng_jr.nscenes;
    jr_scene_now(engine_jr(), &s);
    s.skip = 0;                                   /* (the moment, stored: it plays) */
    if (n < JR_SCENES) {
        eng_jr.scene[n] = s;
        eng_jr.nscenes = (uint8_t)(n + 1);
        ui.ssel = (uint8_t)n;
        say_n("STORED AS SCENE ", n + 1);
    } else {
        eng_jr.scene[ui.ssel] = s;
        say_n("STORED OVER SCENE ", ui.ssel + 1);
    }
    changed_jr();
}

/* ------------------------------------------------------------ the looper --- */
/* (what it says is what it will be: the engine takes the command at its next block) */
static void rec_button(void)
{
    const looper_t *l = engine_looper_state();
    if (!eng_clock.playing)                       /* it plays on the clock: the clock starts */
        tclock_play(&eng_clock);
    engine_looper(LOOPER_REC);
    say(l->state == LS_EMPTY ? "LOOP: RECORDING" : l->state == LS_REC ? "LOOP: PLAYING" :
        l->state == LS_DUB ? "LAYER KEPT" : l->layers >= LP_LAYERS ? "LAYERS FULL" : "LOOP: OVERDUB", 0);
}
static void loop_play(void)
{
    const looper_t *l = engine_looper_state();
    if (l->state == LS_EMPTY) {
        warn("NO LOOP: REC FIRST", 0);
        return;
    }
    if (l->state == LS_STOP && !eng_clock.playing)
        tclock_play(&eng_clock);
    engine_looper(LOOPER_PLAY);
    say(l->state == LS_PLAY ? "LOOP STOPPED" : "LOOP: PLAYING", 0);
}
static void loop_text(char *b)                     /* HOME's: what it is doing, its layers */
{
    const looper_t *l = engine_looper_state();
    static const char *const LS_N[] = {"LOOP -", "REC", "LOOP", "DUB", "LOOP STOPPED"};
    char *q = put_s(b, LS_N[l->state % 5u]);
    if (l->state != LS_EMPTY && l->state != LS_REC)
        q = put_i(put_s(q, " x"), l->layers);
    if (l->state != LS_EMPTY && l->speed != LP_AS_PLAYED)
        put_s(q, l->speed == LP_HALF ? " HALF" : " DOUBLE");
}

static void scene_go(int to)                       /* the scene glides there (PRESET, a program change) */
{
    char b[40];
    ui.sdest = (int8_t)to;
    engine_travel(to);
    midi_ctl_send(0xC0, to, 0);
    put_s(put_s(put_s(put_i(put_s(b, "TO SCENE "), to + 1), "  "), jr_root_name(eng_jr.scene[to].root)), " ");
    say(b, jr_scale_name(eng_jr.scene[to].scale));
}
static void scene_step(int e)                      /* PRESET: the next scene, or the one before */
{
    const jrun_t *r = engine_jr();
    int n = eng_jr.nscenes ? eng_jr.nscenes : 1, from;
    from = ui.sdest >= 0 && (r->travelling || r->cur != ui.sdest) ? ui.sdest : r->cur;   /* (on the way: from there) */
    (void)n;
    if (jr_next_playing(&eng_jr, from, e > 0 ? 1 : -1) != from)   /* (the next scene that plays: SKIPPED passed by) */
        scene_go(jr_next_playing(&eng_jr, from, e > 0 ? 1 : -1));
}

/* JOURNEY's rows: the presets, then the user slots */
#define JROWS (JR_PRESETS + JR_USER)
static void jrow_name(int r, char *b)
{
    if (r < JR_PRESETS)
        put_s(b, jr_preset_name(r));
    else
        put_s(put_i(put_s(b, "USER "), r - JR_PRESETS + 1), journey_slot_used(r - JR_PRESETS) ? "" : "  -");
}
/* A journey opened brings its own sound, gliding in from the one playing (as a library sound does), so each
 * sounds as it was made. LOCKED (JOURNEY's knobs; saved with the settings), the sound playing stays, and its
 * A and B: the journey brings its scenes (and each part's place in the field) alone */
static jr_sound_t ld_from, ld_to;
static void journey_sel(void)
{
    static jr_sound_t keep;
    static sound_ab_t keep_ab;
    char b[24];
    int k;
    jrow_name(ui.jrow, b);
    if (ui.jrow >= JR_PRESETS && !journey_slot_used(ui.jrow - JR_PRESETS)) {
        warn("EMPTY: SAVE INTO IT", 0);
        return;
    }
    jr_sound_get(&eng_jr, &keep);
    keep_ab = sound_ab;
    if (ui.jrow < JR_PRESETS)
        journey_open_preset(ui.jrow);
    else
        journey_slot_open(ui.jrow - JR_PRESETS);
    if (cfg.sound_lock) {
        sound_ab = keep_ab;
        for (k = 0; k < JR_SCENES; k++)           /* (its scenes do not move the sound either) */
            eng_jr.scene[k].blend = 0;
        ui.load_t = 1.0f;
    } else {
        jr_sound_get(&eng_jr, &ld_to);
        ld_from = keep;
        ui.load_t = 0.0f;                         /* (ab_tick glides it in) */
    }
    jr_sound_put(&eng_jr, &keep);                 /* from the sound playing: no jump */
    midi_ctl_send(0xC0, ui.jrow < JR_PRESETS ? PC_PRESET + ui.jrow : PC_USER + ui.jrow - JR_PRESETS, 0);
    ui.ssel = 0;
    ui.sb_last = -1.0f;                           /* (its scenes' place between A and B: afresh) */
    ui.ab_goal = ui.ab_now = (float)sound_ab.t * (1.0f / 127.0f);
    say("OPENED ", b);
    changed_jr();
}
static void save_button(void)
{
    if (ui.view == V_SOUNDS) {                    /* the sound playing into the slot */
        if (sound_slot_save(ui.snd_row) == 0)
            say_n("SOUND SAVED IN ", ui.snd_row + 1);
        else
            warn("NOT SAVED", 0);
        return;
    }
    if (ui.view == V_JOURNEY) {
        if (ui.jrow < JR_PRESETS) {
            warn("PICK A USER SLOT", 0);
            return;
        }
        if (journey_slot_save(ui.jrow - JR_PRESETS) == 0)
            say_n("SAVED IN USER ", ui.jrow - JR_PRESETS + 1);
        else
            warn("NOT SAVED", 0);
        return;
    }
    save_now();
}

/* ================================================================ the sound === */
static const char *const VOICE_N[EV_N] = {"DRONE", "VOX", "PULSE", "TEXTURE"};
/* SHAPE's pages: each voice's sound (VOX: three, of the sound of its four playing), the drone's own
 * movement, TIDES, PAN and PAN 2 (ENV, SELECT: the next). ALGO: the voice's level (TIDES: its SHAPE; PAN: the
 * sway's RATE; PAN 2: its OFFSET) */
enum { PG_DRONE, PG_DRONE2, PG_VOX, PG_VOX2, PG_VOX3, PG_SING, PG_PULSE, PG_PULSE2, PG_TEX, PG_TIDES, PG_PAN, PG_PAN2, PG_DTIME, NPG };
enum { PK_SHAPE, PK_VSOUND, PK_VSING, PK_DMOTION, PK_KICK, PK_DTIME, PK_TIDE, PK_PAN, PK_PAN2 };   /* where a page's knobs are */
typedef struct {
    uint8_t voice, kind;
    const char *name;
    const char *k[4];
    uint8_t f[4];                                 /* the fields: SH_* (VOX: VS_*, DRONE 2: DM_*, TIDES: TD_*) */
    uint8_t sgn;                                  /* the knobs that are an offset from as made (bit k): -64 .. +63 */
} spage_t;
static const spage_t PAGE[NPG] = {
    {EV_DRONE, PK_SHAPE, "DRONE", {"FILTER", "BODY", "SWARM", "WAVE"}, {SH_K1, SH_K2, SH_K3, SH_K4}, 0},
    {EV_DRONE, PK_DMOTION, "DRONE 2", {"RATE", "SWEEP", "WIDTH", "DRIFT"}, {DM_RATE, DM_SWEEP, DM_WIDTH, DM_DRIFT}, 0},
    {EV_VOX, PK_VSOUND, "VOX", {"BRIGHT", "ATTACK", "RELEASE", "SHIMMER"}, {VS_BRIGHT, VS_ATTACK, VS_RELEASE, VS_SHIMMER}, 0x9},
    {EV_VOX, PK_VSOUND, "VOX 2", {"WAVE", "FILTER", "RESO", "GLIDE"}, {VS_WAVE, VS_FILTER, VS_RESO, VS_GLIDE}, 0},
    {EV_VOX, PK_VSOUND, "VOX 3", {"DETUNE", "B OCT", "B MIX", "ENV"}, {VS_DETUNE, VS_BOCT, VS_BMIX, VS_ENV}, 0},
    {EV_VOX, PK_VSING, "VOX SINGS", {"SINGS", "PLACE", "DRIFT", "OCTAVE"},
     {JR_SG_HOW, JR_SG_PLACE, JR_SG_DRIFT, JR_SG_OCT}, 0x2},
    {EV_PULSE, PK_SHAPE, "PULSE", {"DROP", "DECAY", "CLICK", "SPACE"}, {SH_K1, SH_K2, SH_K3, SH_K4}, 0x8},
    {EV_PULSE, PK_KICK, "PULSE 2", {"TUNE", "DRIVE", "DUCK", "BY ITSELF"}, {JR_KK_TUNE, JR_KK_DRIVE, JR_KK_DUCK, JR_KK_AUTO}, 0},
    {EV_TEX, PK_SHAPE, "TEXTURE", {"COLOUR", "SWEEP", "RATE", "WIDTH"}, {SH_K1, SH_K2, SH_K3, SH_K4}, 0x1},
    {EV_N, PK_TIDE, "TIDES", {"RATE", "DRONE", "SPACE", "VOX"}, {TD_RATE, TD_DRONE, TD_SPACE, TD_VOX}, 0},
    {EV_N, PK_PAN, "PAN", {"DRONE", "VOX", "PULSE", "TEXTURE"}, {EV_DRONE, EV_VOX, EV_PULSE, EV_TEX}, 0xF},
    {EV_N, PK_PAN2, "PAN 2", {"DRONE", "VOX", "PULSE", "TEXTURE"}, {EV_DRONE, EV_VOX, EV_PULSE, EV_TEX}, 0},
    {EV_DRONE, PK_DTIME, "DRONE VOICES", {"VOICE", "PLAYS", "ENTERS", "HOLDS"}, {0, 0, 0, 0}, 0}};
/* the tabs across SHAPE's top: the voices, then TIDES (with PAN: the movement; the page shown lights its own) */
#define NTABS 5
static const char *const TAB_N[NTABS] = {"DRONE", "VOX", "PULSE", "TEXTURE", "TIDES"};
static int pg_tab(int pg) { return PAGE[pg % NPG].kind >= PK_TIDE ? 4 : PAGE[pg % NPG].voice; }
static uint8_t *vsound(void) { return eng_jr.vsound[eng_jr.vcur % JR_VSOUNDS]; }
/* DRONE VOICES: each drone voice's timing (journey.h JR_DT_*). PLAYS: HELD, now and then (the voices that come and
 * go), or every 2 .. 32 bars; ENTERS: at once, or that many bars after the clock starts; HOLDS: a swell's own
 * seconds (a held voice: it stays), or that many bars */
#define DPLAYS_N 7
static const char *const DPLAYS_SHORT[DPLAYS_N] = {"HELD", "AT TIMES", "EVERY 2", "EVERY 4", "EVERY 8", "EVERY 16", "EVERY 32"};
static const char *const DENTER_SHORT[JR_DT_ENT_N] = {"AT ONCE", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS", "32 BARS"};
static const char *const DHOLD_SHORT[JR_DT_HOLD_N] = {"AS MADE", "1 BAR", "2 BARS", "4 BARS", "8 BARS", "16 BARS", "32 BARS"};
static int dt_plays(int v)
{
    if (!(eng_jr.dswell >> v & 1u))
        return 0;
    return 1 + eng_jr.dcycle[v] % JR_DT_CYC_N;
}
static void dt_set_plays(int v, int m)
{
    if (m <= 0) {
        eng_jr.dswell &= (uint8_t)~(1u << v);
        return;
    }
    eng_jr.dswell |= (uint8_t)(1u << v);
    eng_jr.dcycle[v] = (uint8_t)((m - 1) % JR_DT_CYC_N);
}
static int dt_enter(int v) { return eng_jr.dentry[v] % JR_DT_ENT_N; }
static void dt_set_enter(int v, int i) { eng_jr.dentry[v] = (uint8_t)i; }
static int dt_hold(int v) { return eng_jr.dhold[v] % JR_DT_HOLD_N; }
static const char *dt_hold_short(int v)           /* "AS MADE" a swell's own seconds; a held voice "STAYS" */
{
    return !dt_hold(v) && !(eng_jr.dswell >> v & 1u) ? "STAYS" : DHOLD_SHORT[dt_hold(v)];
}
static char *dt_hold_long(char *b, int v)         /* "HOLDS 4 BARS", "LETS GO AFTER 4 BARS", "HOLDS AS MADE", "STAYS" */
{
    const int sw = eng_jr.dswell >> v & 1u, h = dt_hold(v);
    if (!h)
        return put_s(b, sw ? "HOLDS AS MADE" : "STAYS");
    return put_s(put_s(b, sw ? "HOLDS " : "LETS GO AFTER "), DHOLD_SHORT[h]);
}
static char *dt_plays_long(char *b, int m)        /* "HELD", "SWELLS NOW AND THEN", "SWELLS EVERY 4 BARS" */
{
    if (m <= 0)
        return put_s(b, "HELD");
    if (m == 1)
        return put_s(b, "SWELLS NOW AND THEN");
    return put_s(put_i(put_s(b, "SWELLS EVERY "), JR_DT_CYCLE[(m - 1) % JR_DT_CYC_N]), " BARS");
}
static char *dt_enter_long(char *b, int i)        /* "ENTERS AT ONCE", "ENTERS AFTER 4 BARS" */
{
    if (!i)
        return put_s(b, "ENTERS AT ONCE");
    return put_s(put_s(put_s(b, "ENTERS AFTER "), DENTER_SHORT[i % JR_DT_ENT_N]), "");
}
static uint8_t *pg_ptr(int pg, int k)             /* k: a knob, or -1 ALGO's (the level; TIDES: its SHAPE) */
{
    const spage_t *p = &PAGE[pg % NPG];
    static uint8_t dt_shown;                      /* (DRONE VOICES' PLAYS and ENTERS: read, never written through) */
    switch (p->kind) {
    case PK_DTIME:
        if (k < 0)
            return &eng_jr.shape[EV_DRONE][SH_LEVEL];
        if (k == 0)
            return &ui.dtv;
        dt_shown = (uint8_t)(k == 1 ? dt_plays(ui.dtv % ENG_DRONES) : k == 2 ? dt_enter(ui.dtv % ENG_DRONES)
                                                                           : dt_hold(ui.dtv % ENG_DRONES));
        return &dt_shown;
    case PK_VSOUND: return &vsound()[k < 0 ? VS_LEVEL : p->f[k]];
    case PK_VSING: return k < 0 ? &vsound()[VS_LEVEL] : &eng_jr.sing[p->f[k]][eng_jr.vcur % JR_VSOUNDS];
    case PK_DMOTION: return k < 0 ? &eng_jr.shape[EV_DRONE][SH_LEVEL] : &eng_jr.dmotion[p->f[k]];
    case PK_KICK: return k < 0 ? &eng_jr.shape[EV_PULSE][SH_LEVEL] : &eng_jr.kick[p->f[k]];
    case PK_TIDE: return &eng_jr.tide[k < 0 ? TD_SHAPE : p->f[k]];
    case PK_PAN: return k < 0 ? &eng_jr.sway_rate : &eng_jr.pan[p->f[k]];
    case PK_PAN2: return k < 0 ? &eng_jr.sway_off : &eng_jr.sway[p->f[k]];
    default: return &eng_jr.shape[p->voice][k < 0 ? SH_LEVEL : p->f[k]];
    }
}
static const char *pg_algo(int pg)
{
    switch (PAGE[pg % NPG].kind) {
    case PK_TIDE: return "SHAPE";
    case PK_PAN: return "RATE";
    case PK_PAN2: return "OFFSET";
    default: return "LEVEL";
    }
}
static char *put_pan(char *b, int x, int brief)   /* "MIDDLE", "LEFT 50%", "RIGHT 100%" (brief: "MID", "L 50%") */
{
    if (x == 64)
        return put_s(b, brief ? "MID" : "MIDDLE");
    b = put_s(b, x < 64 ? (brief ? "L " : "LEFT ") : (brief ? "R " : "RIGHT "));
    return put_s(put_i(b, x < 64 ? (64 - x) * 100 / 64 : (x - 64) * 100 / 63), "%");
}
static int pg_octave(int pg, int k)               /* an octave: down, as is, up */
{
    const spage_t *p = &PAGE[pg % NPG];
    return k >= 0 && ((p->kind == PK_VSOUND && p->f[k] == VS_BOCT) || (p->kind == PK_VSING && p->f[k] == JR_SG_OCT));
}
static int pg_steps(int pg, int k)                /* a knob of a few steps (else 0 .. 127): its top */
{
    if (k >= 0 && PAGE[pg % NPG].kind == PK_DTIME)   /* (DRONE VOICES: the voice, PLAYS, ENTERS, HOLDS) */
        return k == 0 ? ENG_DRONES - 1 : k == 1 ? DPLAYS_N - 1 : k == 2 ? JR_DT_ENT_N - 1 : JR_DT_HOLD_N - 1;
    if (pg_octave(pg, k))
        return 2;
    if (k >= 0 && PAGE[pg % NPG].kind == PK_KICK && PAGE[pg % NPG].f[k] == JR_KK_TUNE)
        return JR_KTUNE_N - 1;
    if (k >= 0 && PAGE[pg % NPG].kind == PK_KICK && PAGE[pg % NPG].f[k] == JR_KK_AUTO)
        return JR_KA_N - 1;
    return k >= 0 && PAGE[pg % NPG].kind == PK_VSING && PAGE[pg % NPG].f[k] == JR_SG_HOW ? JR_SING_N - 1 : 0;
}
/* the kick's TUNE, in the key; by itself (short for a knob, whole for the header and a screen reader) */
static const char *const KTUNE_N[JR_KTUNE_N] = {"ROOT", "4TH", "5TH", "OCT"};
static const char *const KTUNE_LONG[JR_KTUNE_N] = {"ON THE ROOT", "ON THE FOURTH", "ON THE FIFTH", "AN OCTAVE UP"};
static const char *const KAUTO_N[JR_KA_N] = {"HAND", "HEART", "1 BAR", "HALF", "2 BARS"};
static const char *const KAUTO_LONG[JR_KA_N] = {"BY HAND", "A HEARTBEAT", "EVERY BAR", "EVERY HALF BAR", "EVERY 2 BARS"};
static const char *const SING_SHORT[JR_SING_N] = {"NOT", "RARELY", "AT TIMES", "OFTEN"};
static char *put_secs(char *b, float s)           /* "14 S", "2M 10" */
{
    int n = (int)(s + 0.5f);
    if (n < 100)
        return put_s(put_i(b, n), " S");
    return put_i(put_s(put_i(b, n / 60), "M "), n % 60);
}
static void shape_text(int pg, int k, char *b)
{
    const spage_t *p = &PAGE[pg % NPG];
    int x = *pg_ptr(pg, k);
    if (pg_octave(pg, k))
        put_s(b, x == 0 ? "-1" : x == 2 ? "+1" : "0");
    else if (p->kind == PK_DTIME && k == 0)
        put_i(b, x + 1);
    else if (p->kind == PK_DTIME && k == 1)
        put_s(b, DPLAYS_SHORT[x % DPLAYS_N]);
    else if (p->kind == PK_DTIME && k == 2)
        put_s(b, DENTER_SHORT[x % JR_DT_ENT_N]);
    else if (p->kind == PK_DTIME && k == 3)
        put_s(b, dt_hold_short(ui.dtv % ENG_DRONES));
    else if (p->kind == PK_KICK && k == 0)        /* the kick's note in the key */
        put_s(b, KTUNE_N[x % JR_KTUNE_N]);
    else if (p->kind == PK_KICK && k == 3)        /* by itself */
        put_s(b, KAUTO_N[x % JR_KA_N]);
    else if (p->kind == PK_VSING && k == 0)       /* how often it sings */
        put_s(b, SING_SHORT[x % JR_SING_N]);
    else if (p->kind == PK_VSING && k == 1)       /* its place */
        put_pan(b, x, 1);
    else if (p->kind == PK_VSING && k == 2 && !x)
        put_s(b, "STILL");
    else if (p->kind == PK_TIDE && k == 0)        /* a tide's length */
        put_secs(b, 8.0f * fm_exp2f((float)x * (5.0f / 127.0f)));
    else if (p->kind == PK_TIDE && k < 0)         /* SHAPE: how even it is */
        put_s(b, x < 22 ? "EVEN" : x > 105 ? "WANDERING" : x < 64 ? "SWAYING" : "UNEVEN");
    else if (p->kind == PK_PAN && k >= 0)         /* a place in the field */
        put_pan(b, x, 0);
    else if (p->kind == PK_PAN && !x)             /* RATE: on the tide, or a sway every so long */
        put_s(b, "TIDE");
    else if (p->kind == PK_PAN) {
        float s = engine_sway_period(x);
        if (s < 9.95f)
            put_s(put_d1(b, (uint32_t)(s * 10.0f + 0.5f)), " S");
        else
            put_secs(b, s);
    } else if (p->kind == PK_PAN2 && k >= 0 && !x)   /* how far a part sways */
        put_s(b, "STILL");
    else if (p->kind == PK_PAN2 && k >= 0)
        put_pct(b, x);
    else if (p->kind == PK_PAN2 && !x)            /* OFFSET: each part behind the one before */
        put_s(b, "IN SYNC");
    else if (p->kind == PK_PAN2)
        put_pct(b, x);
    else if (p->kind == PK_DMOTION && k == 0)     /* the drone's LFO, a cycle */
        put_secs(b, 1.0f / (0.01f * fm_exp2f((float)x * (8.64f / 127.0f))));
    else if (k >= 0 && (p->sgn >> k & 1u))
        put_spct(b, x - 64);
    else if (k < 0)                               /* a LEVEL: 100% as made */
        put_s(put_i(b, x), "%");
    else
        put_pct(b, x);
}
static void dtime_turn(int k, int e)              /* DRONE VOICES: K1 the voice, K2 PLAYS, K3 ENTERS, K4 HOLDS */
{
    const int v = ui.dtv % ENG_DRONES;
    char t[48];
    if (k == 0) {
        ui.dtv = (uint8_t)clamp_i(v + (e > 0 ? 1 : -1), 0, ENG_DRONES - 1);
        put_s(dt_enter_long(put_s(dt_plays_long(put_s(put_i(put_s(t, "DRONE "), ui.dtv + 1), ": "), dt_plays(ui.dtv)), ", "),
                            dt_enter(ui.dtv)), "");
        say(t, 0);
        return;
    }
    if (k == 1)
        dt_set_plays(v, clamp_i(dt_plays(v) + (e > 0 ? 1 : -1), 0, DPLAYS_N - 1));
    else if (k == 2)
        dt_set_enter(v, clamp_i(dt_enter(v) + (e > 0 ? 1 : -1), 0, JR_DT_ENT_N - 1));
    else
        eng_jr.dhold[v] = (uint8_t)clamp_i(dt_hold(v) + (e > 0 ? 1 : -1), 0, JR_DT_HOLD_N - 1);
    changed_jr();
    put_s(put_i(put_s(t, "DRONE "), v + 1), " ");
    if (k == 1)
        dt_plays_long(t + 8, dt_plays(v));
    else if (k == 2)
        dt_enter_long(t + 8, dt_enter(v));
    else
        dt_hold_long(t + 8, v);
    say(t, 0);
}
static void shape_turn(int k, int e)
{
    char t[40], b[12];
    uint8_t *p;
    if (PAGE[ui.vsel].kind == PK_DTIME && k >= 0) {
        dtime_turn(k, e);
        return;
    }
    p = pg_ptr(ui.vsel, k);
    *p = (uint8_t)(pg_steps(ui.vsel, k) ? clamp_i(*p + (e > 0 ? 1 : -1), 0, pg_steps(ui.vsel, k)) : clamp_i(*p + 2 * e * ui.mult, 0, 127));
    changed_jr();
    shape_text(ui.vsel, k, b);
    if (PAGE[ui.vsel].kind == PK_KICK && (k == 0 || k == 3)) {   /* (the kick's steps, said whole) */
        put_s(put_s(t, k == 0 ? "KICK " : "KICK BY ITSELF: "), k == 0 ? KTUNE_LONG[*p % JR_KTUNE_N] : KAUTO_LONG[*p % JR_KA_N]);
        say(t, 0);
        return;
    }
    put_s(put_s(put_s(put_s(put_s(t, PAGE[ui.vsel].name), " "), k < 0 ? pg_algo(ui.vsel) : PAGE[ui.vsel].k[k]), " "), b);
    say(t, 0);
}

/* VOX's four sounds, black keys 8 .. 11: pressed, that one plays (mid-phrase too); held, the knobs
 * shape it (BRIGHT, WAVE, FILTER, RELEASE) */
#define VS_KEY0 (ENG_DRONES + 2)                  /* the first of their keys (black: the drones, PULSE's two) */
static const uint8_t VSH_F[4] = {VS_BRIGHT, VS_WAVE, VS_FILTER, VS_RELEASE};
static const char *const VSH_N[4] = {"BRIGHT", "WAVE", "FILTER", "RELEASE"};
static void vsound_pick(int s)
{
    eng_jr.vcur = (uint8_t)(s % JR_VSOUNDS);
    changed_jr();
    say("VOX ", jr_vsound_name(s));
}

/* ---------------------------------------------------------------- the holds --- */
static int layer(void)
{
    const int keys = ui.view != V_SHAPE;          /* on SHAPE the knobs stay the page's: keys there are for
                                                   * playing while you shape (a key hold would take the knob
                                                   * and send SHAPE to that part's page) */
    if (keys && ui.dheld)
        return L_DRONE;
    if (keys && ui.vheld)
        return L_VSOUND;
    if (keys && ui.bheld)
        return L_BLOOM;
    if (keys && ui.kheld)
        return L_KICK;
    if (ui.btn >> B_ENV & 1u)
        return L_SOUND;
    if (ui.btn >> B_FX & 1u)
        return L_THROW;
    if (keys && ui.wheld)
        return L_BEND;
    return L_PAGE;
}
static int lowest_bit(uint32_t m)
{
    int i;
    for (i = 0; i < 31 && !(m >> i & 1u); i++)
        ;
    return i;
}
static const char *const DVF_N[DV_N] = {"LEVEL", "TONE", "DETUNE", "OCTAVE"};
static const char *const THR_N[4] = {"SHIMMER", "FEEDBACK", "FREEZE", "DIP"};
static const char *const BEND_N[4] = {"BRIGHT", "VIBRATO", "SHIMMER", "RELEASE"};
static int round_i(float x) { return (int)(x + (x < 0.0f ? -0.5f : 0.5f)); }
static void dv_text(int v, int f, char *b)
{
    int x = eng_jr.dvoice[v][f];
    if (f == DV_OCT)
        put_s(b, x == 0 ? "-1" : x == 2 ? "+1" : "0");
    else if (f == DV_DETUNE)
        put_spct(b, x - 64);
    else
        put_pct(b, x);
}
static void drone_knob(int k, int e)              /* the drone voices held, each the same way */
{
    char t[40], b[12];
    int v, first = lowest_bit(ui.dheld);
    for (v = 0; v < ENG_DRONES; v++)
        if (ui.dheld >> v & 1u) {
            uint8_t *p = &eng_jr.dvoice[v][k];
            *p = (uint8_t)(k == DV_OCT ? clamp_i(*p + (e > 0 ? 1 : -1), 0, 2) : clamp_i(*p + 2 * e * ui.mult, 0, 127));
        }
    ui.dturned |= ui.dheld;
    ui.vsel = PG_DRONE;                           /* (ENV next: the page of what the hands last shaped) */
    changed_jr();
    dv_text(first, k, b);
    put_s(put_s(put_s(put_s(put_i(put_s(t, "DRONE "), first + 1), " "), DVF_N[k]), " "), b);
    say(t, 0);
}
/* BLOOM, black key 7 held: its LEVEL, LENGTH, HEIGHT (the root, an octave over, two), FIFTH */
static const char *const BLM_N[4] = {"LEVEL", "LENGTH", "HEIGHT", "FIFTH"};
static uint8_t *bloom_ptr(int k) { return k == 0 ? &eng_jr.shape[EV_PULSE][SH_HIDE] : &eng_jr.bloom[k - 1]; }
static void bloom_text(int k, char *b)
{
    int x = *bloom_ptr(k);
    if (k == 2)
        put_s(b, x == 0 ? "ROOT" : x == 1 ? "+1 OCT" : "+2 OCT");
    else
        put_pct(b, x);
}
static void bloom_knob(int k, int e)
{
    char t[40], b[12];
    uint8_t *p = bloom_ptr(k);
    *p = (uint8_t)(k == 2 ? clamp_i(*p + (e > 0 ? 1 : -1), 0, 2) : clamp_i(*p + 2 * e * ui.mult, 0, 127));
    ui.vsel = PG_PULSE;
    changed_jr();
    bloom_text(k, b);
    put_s(put_s(put_s(put_s(t, "BLOOM "), BLM_N[k]), " "), b);
    say(t, 0);
}
static void vsh_text(int k, char *b)              /* BRIGHT: from as made; the rest a share */
{
    int x = vsound()[VSH_F[k]];
    if (k == 0)
        put_spct(b, x - 64);
    else
        put_pct(b, x);
}
static void vsound_knob(int k, int e)             /* a VOX sound key held: that sound */
{
    char t[40], b[12];
    uint8_t *p = &vsound()[VSH_F[k]];
    *p = (uint8_t)clamp_i(*p + 2 * e * ui.mult, 0, 127);
    ui.vsel = PG_VOX;
    changed_jr();
    vsh_text(k, b);
    put_s(put_s(put_s(put_s(put_s(t, jr_vsound_name(eng_jr.vcur)), " "), VSH_N[k]), " "), b);
    say(t, 0);
}
/* ALGO, a VOX sound's key held: that sound sings by itself (right: more often; left: less, then not) */
static const char *const SING_N[JR_SING_N] = {"DOES NOT SING", "SINGS RARELY", "SINGS NOW AND THEN", "SINGS OFTEN"};
static void vsing_knob(int e)                     /* (each sound its own: the others sing on as they are) */
{
    char t[40];
    const int s = eng_jr.vcur % JR_VSOUNDS, lv = clamp_i(JR_SING(&eng_jr, s) + (e > 0 ? 1 : -1), 0, JR_SING_N - 1);
    eng_jr.sing[JR_SG_HOW][s] = (uint8_t)lv;
    changed_jr();
    put_s(put_s(put_s(t, jr_vsound_name(s)), " "), SING_N[lv]);
    say(t, 0);
}
/* the kick, black key 6 held: its DROP, DECAY, CLICK (PULSE's page) and TUNE (PULSE 2's); ALGO: by itself */
static const char *const KICK_N[4] = {"DROP", "DECAY", "CLICK", "TUNE"};
static uint8_t *kick_ptr(int k) { return k < 3 ? &eng_jr.shape[EV_PULSE][SH_K1 + k] : &eng_jr.kick[JR_KK_TUNE]; }
static void kick_text(int k, char *b)
{
    if (k == 3)
        put_s(b, KTUNE_N[eng_jr.kick[JR_KK_TUNE] % JR_KTUNE_N]);
    else
        put_pct(b, *kick_ptr(k));
}
static void kick_knob(int k, int e)
{
    char t[40], b[16];
    uint8_t *p = kick_ptr(k);
    *p = (uint8_t)(k == 3 ? clamp_i(*p + (e > 0 ? 1 : -1), 0, JR_KTUNE_N - 1) : clamp_i(*p + 2 * e * ui.mult, 0, 127));
    ui.vsel = k == 3 ? PG_PULSE2 : PG_PULSE;
    changed_jr();
    if (k == 3)
        put_s(put_s(t, "KICK "), KTUNE_LONG[*p % JR_KTUNE_N]);
    else {
        kick_text(k, b);
        put_s(put_s(put_s(put_s(t, "KICK "), KICK_N[k]), " "), b);
    }
    say(t, 0);
}
static void kick_auto_knob(int e)                 /* ALGO, the kick's key held: by hand, a heartbeat, every bar .. */
{
    eng_jr.kick[JR_KK_AUTO] = (uint8_t)clamp_i(eng_jr.kick[JR_KK_AUTO] + (e > 0 ? 1 : -1), 0, JR_KA_N - 1);
    ui.vsel = PG_PULSE2;
    changed_jr();
    say(eng_jr.kick[JR_KK_AUTO] ? "KICK BY ITSELF: " : "KICK ", KAUTO_LONG[eng_jr.kick[JR_KK_AUTO]]);
}
/* ALGO, BLOOM's key held: BLOOM by itself, now and then (right: more often; left: less, then not) */
static const char *const BLOOM_AUTO_N[JR_SING_N] = {"BY HAND", "RARELY", "NOW AND THEN", "OFTEN"};
static void bloom_auto_knob(int e)
{
    eng_jr.bloom_auto = (uint8_t)clamp_i(eng_jr.bloom_auto + (e > 0 ? 1 : -1), 0, JR_SING_N - 1);
    changed_jr();
    say(eng_jr.bloom_auto ? "BLOOM BY ITSELF, " : "BLOOM ", BLOOM_AUTO_N[eng_jr.bloom_auto]);
}
static void drone_mode(int e)                     /* ALGO, a drone key held: how it PLAYS, HELD (left) .. SWELLS
                                                   * now and then, every 2 .. 32 bars (right); the voices held go
                                                   * the first one's way */
{
    char t[48];
    int v, first = lowest_bit(ui.dheld);
    const int m = clamp_i(dt_plays(first) + (e > 0 ? 1 : -1), 0, DPLAYS_N - 1);
    for (v = 0; v < ENG_DRONES; v++)
        if (ui.dheld >> v & 1u)
            dt_set_plays(v, m);
    ui.dturned |= ui.dheld;
    ui.vsel = PG_DTIME;                           /* (ENV next: DRONE VOICES, this voice shown) */
    ui.dtv = (uint8_t)first;
    changed_jr();
    dt_plays_long(put_s(put_i(put_s(t, "DRONE "), first + 1), " "), m);
    say(t, 0);
}
static void thr_text(int k, char *b)              /* DIP: left a low-pass, right a high-pass */
{
    int x = round_i(ui.thr[k]);
    if (k != 3)
        put_pct(b, x);
    else if (x == 0)
        put_s(b, "OPEN");
    else
        put_pct(put_s(b, x < 0 ? "LP " : "HP "), x < 0 ? -x : x);
}
static void throw_knob(int k, int e)
{
    char t[40], b[12];
    ui.thr[k] = fm_clampf(ui.thr[k] + 4.0f * (float)e * (float)ui.mult, k == 3 ? -127.0f : 0.0f, 127.0f);
    ui.thr_kept = ui.thr_back = 0;               /* (a new throw: all of them drift back at the end, unless kept) */
    ui.used |= 1u << B_FX;
    thr_text(k, b);
    put_s(put_s(put_s(put_s(t, THR_N[k]), " THROW"), " "), b);
    say(t, 0);
}
static void warp_text(char *b)                    /* WARP: the delay slower (-) or faster (+) */
{
    int x = round_i(ui.warp);
    if (x == 0)
        put_s(b, "0%");
    else
        put_spct(b, x / 2);
}
static void warp_knob(int e)                      /* ALGO, FX held: the delay's time bent; let go, it springs back */
{
    char t[24], b[12];
    ui.warp = fm_clampf(ui.warp + 6.0f * (float)e * (float)ui.mult, -127.0f, 127.0f);
    ui.thr_kept = ui.thr_back = 0;
    ui.used |= 1u << B_FX;
    warp_text(b);
    put_s(put_s(t, "WARP "), b);
    say(t, 0);
}
static void bend_text(int k, char *b) { put_spct(b, round_i(ui.bend[k])); }
static void bend_knob(int k, int e)
{
    char t[40], b[12];
    ui.bend[k] = fm_clampf(ui.bend[k] + 2.0f * (float)e * (float)ui.mult, -64.0f, 64.0f);
    ui.bend_back = 0;
    ui.vsel = PG_VOX;
    bend_text(k, b);
    put_s(put_s(put_s(t, BEND_N[k]), " "), b);
    say(t, 0);
}
static void pitch_text(char *b)                   /* "+1.5" semitones */
{
    int c = round_i(ui.pitch * (float)BEND_SEMIS[cfg.bend % BEND_RANGES] * (10.0f / 127.0f)), a = c < 0 ? -c : c;
    put_d1(put_s(b, c < 0 ? "-" : c > 0 ? "+" : ""), (uint32_t)a);
}
static void pitch_knob(int e)                     /* ALGO, a white key held: every VOX note up or down */
{
    char t[24], b[12];
    ui.pitch = fm_clampf(ui.pitch + 8.0f * (float)e * (float)ui.mult, -127.0f, 127.0f);
    ui.pitch_back = ui.pitch_kept = 0;
    pitch_text(b);
    put_s(put_s(t, "PITCH "), b);
    say(t, 0);
}
static void perf_send(void)                       /* the moves to the engine, when they change */
{
    int k;
    if (round_i(ui.pitch) != ui.sent[PF_PITCH])
        engine_perf(PF_PITCH, ui.sent[PF_PITCH] = (int16_t)round_i(ui.pitch));
    if (round_i(ui.warp) != ui.sent[PF_WARP])
        engine_perf(PF_WARP, ui.sent[PF_WARP] = (int16_t)round_i(ui.warp));
    for (k = 0; k < 4; k++) {
        int a = round_i(ui.thr[k]), b = round_i(ui.bend[k]);
        if (a != ui.sent[PF_SHIMMER + k])
            engine_perf(PF_SHIMMER + k, ui.sent[PF_SHIMMER + k] = (int16_t)a);
        if (b != ui.sent[PF_BRIGHT + k])
            engine_perf(PF_BRIGHT + k, ui.sent[PF_BRIGHT + k] = (int16_t)b);
    }
}
static void perf_tick(void)                       /* let go: back, over BACK_S from all the way */
{
    uint32_t now = plat_ms();
    float dt = fm_minf((float)(now - ui.perf_t) * 0.001f, 0.1f);
    int k, left;
    ui.perf_t = now;
    if (ui.thr_back) {                            /* (DIP and WARP from either side; to where they rest, HOME's THROWS) */
        float s = dt * (127.0f / BACK_S);
        for (k = left = 0; k < 4; k++) {
            float x = ui.thr[k] - ui.thr_base[k];
            ui.thr[k] = ui.thr_base[k] + (x > s ? x - s : x < -s ? x + s : 0.0f);
            left |= ui.thr[k] != ui.thr_base[k];
        }
        {
            float x = ui.warp - ui.warp_base;
            ui.warp = ui.warp_base + (x > s ? x - s : x < -s ? x + s : 0.0f);
        }
        ui.thr_back = (uint8_t)(left || ui.warp != ui.warp_base);
    }
    if (ui.pitch_back) {
        float s = dt * (127.0f / BACK_S);
        ui.pitch = ui.pitch > s ? ui.pitch - s : ui.pitch < -s ? ui.pitch + s : 0.0f;
        ui.pitch_back = ui.pitch != 0.0f;
    }
    if (ui.bend_back) {
        for (k = left = 0; k < 4; k++) {
            float s = dt * (64.0f / BACK_S), b = ui.bend[k];
            ui.bend[k] = b > s ? b - s : b < -s ? b + s : 0.0f;
            left |= ui.bend[k] != 0.0f;
        }
        ui.bend_back = (uint8_t)left;
    }
    perf_send();
}
static int any_thrown(void)
{
    return ui.thr[0] > 0.5f || ui.thr[1] > 0.5f || ui.thr[2] > 0.5f || fm_fabsf(ui.thr[3]) > 0.5f || fm_fabsf(ui.warp) > 0.5f;
}
/* SAVE in a hold keeps it: a note's bends go into VOX's sound (its SHAPE, and its vibrato), the throws
 * stay where they are */
static int keep_hold(void)
{
    int k;
    if (layer() == L_BEND) {
        static const uint8_t TO[4] = {VS_BRIGHT, VS_VIB, VS_SHIMMER, VS_RELEASE};
        uint8_t *sh = vsound();
        for (k = 0; k < 4; k++) {
            sh[TO[k]] = (uint8_t)clamp_i(sh[TO[k]] + round_i(ui.bend[k]), 0, 127);
            ui.bend[k] = 0.0f;
        }
        ui.bend_back = 0;
        if (ui.pitch != 0.0f) {                   /* the pitch: bent until the next note */
            ui.pitch_kept = 1;
            ui.pitch_back = 0;
        }
        perf_send();
        changed_jr();
        say(ui.pitch_kept ? "KEPT, BENT TILL THE NEXT NOTE" : "KEPT IN VOX", 0);
        return 1;
    }
    if (layer() == L_THROW) {
        ui.thr_kept = 1;
        ui.thr_back = 0;
        ui.used |= 1u << B_FX;
        say(any_thrown() ? "THROWS KEPT" : "NOTHING THROWN", 0);
        return 1;
    }
    return 0;
}

/* -------------------------------------------------------------- A/B, SOUNDS --- */
/* A/B, ENV held: OCT- keeps the sound playing as A, OCT+ as B; then SELECT walks the sound from A to B
 * (JR_MORPH_STEPS detents the way), gliding there over AB_GLIDE_S. The blend writes the sound playing:
 * what you hear is what is saved, and shaped further. A library sound glides in the same way */
static jr_sound_t ld_from, ld_to;
static void ab_keep(int side)
{
    jr_sound_get(&eng_jr, side ? &sound_ab.b : &sound_ab.a);
    sound_ab.have |= (uint8_t)(1u << side);
    ui.ab_goal = ui.ab_now = side ? 1.0f : 0.0f;  /* (you are at what you kept) */
    sound_ab.t = (uint8_t)(side ? 127 : 0);
    ui.used |= 1u << B_ENV | 1u << (side ? B_OCTUP : B_OCTDN);
    changed_jr();
    say(side ? "KEPT AS B" : "KEPT AS A", sound_ab.have == 3u ? ": SELECT BLENDS" : side ? ": OCT- KEEPS A" : ": OCT+ KEEPS B");
}
static void ab_text(char *b) { put_s(put_pct(b, (int)(ui.ab_goal * 127.0f + 0.5f)), " B"); }
static void ab_turn(int e)                        /* SELECT, ENV held */
{
    char t[20], b[12];
    ui.used |= 1u << B_ENV;
    if (sound_ab.have != 3u) {
        warn(sound_ab.have & 1u ? "KEEP B FIRST: OCT+" : "KEEP A FIRST: OCT-", 0);
        return;
    }
    ui.load_t = 1.0f;                             /* (a library sound gliding in: the hand takes over) */
    ui.ab_goal = fm_clampf(ui.ab_goal + (float)e * (1.0f / JR_MORPH_STEPS), 0.0f, 1.0f);
    ab_text(b);
    put_s(put_s(t, "SOUND "), b);
    say(t, 0);
}
/* the scenes' place between A and B (SCENE's SOUND A-B), where the journey is now: gliding from one scene's
 * to the next's as it travels or is MORPHed. 0: this scene (or the one it is going to) leaves the sound be */
static int scene_blend(float *t)
{
    const jrun_t *r = engine_jr();
    const int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
    int a, b;
    float x = 0.0f;
    if (r->travelling) {
        a = eng_jr.scene[r->from % n].blend, b = eng_jr.scene[r->dest % n].blend;
        x = r->xf * r->xf * (3.0f - 2.0f * r->xf);
    } else if (r->mamt > 0.0f) {
        a = eng_jr.scene[r->mbase % n].blend, b = eng_jr.scene[r->mto % n].blend;
        x = r->mamt;
    } else {
        a = b = eng_jr.scene[r->cur % n].blend;
    }
    if (!a || !b || sound_ab.have != 3u)
        return 0;
    *t = ((float)(a - 1) + (float)(b - a) * x) * (1.0f / 126.0f);
    return 1;
}
static void ab_tick(float dt)                     /* (each frame) the glides, into the sound playing */
{
    jr_sound_t s;
    float sb;
    {
        const jrun_t *r = engine_jr();
        if (ui.sdest >= 0 && !r->travelling && r->cur == ui.sdest)
            ui.sdest = -1;                        /* (there: PRESET's next is from where the journey is) */
    }
    if (ui.load_t >= 1.0f && scene_blend(&sb) && sb != ui.sb_last) {
        ui.sb_last = sb;                          /* the scene's: not a change to save (it moves by itself) */
        ui.ab_goal = ui.ab_now = sb;
        sound_ab.t = (uint8_t)(sb * 127.0f + 0.5f);
        jr_sound_mix(&s, &sound_ab.a, &sound_ab.b, sb);
        jr_sound_put(&eng_jr, &s);
        return;
    }
    if (ui.load_t < 1.0f) {
        ui.load_t = fm_minf(ui.load_t + dt * (1.0f / LOAD_GLIDE_S), 1.0f);
        jr_sound_mix(&s, &ld_from, &ld_to, ui.load_t);
    } else if (sound_ab.have == 3u && ui.ab_now != ui.ab_goal) {
        float step = dt * (1.0f / AB_GLIDE_S), d = ui.ab_goal - ui.ab_now;
        ui.ab_now = d > step ? ui.ab_now + step : d < -step ? ui.ab_now - step : ui.ab_goal;
        sound_ab.t = (uint8_t)(ui.ab_now * 127.0f + 0.5f);
        jr_sound_mix(&s, &sound_ab.a, &sound_ab.b, ui.ab_now);
    } else {
        return;
    }
    jr_sound_put(&eng_jr, &s);                    /* (bytes: the engine reads them each block) */
    changed_jr();
}
static void sound_load(int slot)                  /* SOUNDS' SEL: the slot's sound glides in */
{
    const jr_sound_t *s = sound_slot(slot);
    if (!s) {
        warn("EMPTY: SAVE INTO IT", 0);
        return;
    }
    jr_sound_get(&eng_jr, &ld_from);
    ld_to = *s;
    ui.load_t = 0.0f;
    say_n("SOUND IN: ", slot + 1);
}

/* ------------------------------------------------------------------ RESET --- */
/* the sound back as made: SHAPE's SEL the page shown (DRONE with its voices' own; VOX's pages the sound
 * playing), SYSTEM's RESET SOUND all of it (every page, the four VOX sounds, the drone voices coming and going, the
 * FX page, HOME's macros, the hands' moves). The scenes, the loop, the tempo and the settings stay.
 * SEL once asks; again within RESET_MS, it is done */
#define RESET_MS 3000u
#define RS_ALL 0xFF
static void reset_now(int what)
{
    static journey_t d;                           /* (the sound as made: jr_sound_default's part of it) */
    const int all = what == RS_ALL, kind = all ? -1 : PAGE[(what - 1) % NPG].kind;
    const int voice = all ? -1 : kind == PK_DMOTION || kind == PK_KICK || kind == PK_DTIME || kind >= PK_TIDE ? EV_N
                                                                                                    : PAGE[(what - 1) % NPG].voice;
    int v, k;
    jr_sound_default(&d);
    if (all || kind == PK_DMOTION)                /* DRONE 2: the drone's movement as it was made */
        for (k = 0; k < JR_DMOTION; k++)
            eng_jr.dmotion[k] = d.dmotion[k];
    if (all || kind == PK_DTIME) {                /* DRONE VOICES: each voice as made (its PLAYS; at once, as made) */
        if (!all)
            eng_jr.dswell = d.dswell;
        for (v = 0; v < ENG_DRONES; v++)
            eng_jr.dcycle[v] = eng_jr.dentry[v] = eng_jr.dhold[v] = 0;
    }
    if (all || kind == PK_TIDE)
        for (k = 0; k < JR_TIDE; k++)
            eng_jr.tide[k] = d.tide[k];
    if (all || kind == PK_KICK) {                 /* PULSE 2: on the root, its DRIVE as made, no DUCK, by hand */
        jr_kick_default(&eng_jr);
        eng_jr.kick[JR_KK_AUTO] = JR_KA_HAND;
    }
    if (all || kind == PK_PAN) {                  /* PAN: every voice in the middle, on the tide */
        for (k = 0; k < JR_PAN; k++)
            eng_jr.pan[k] = d.pan[k];
        eng_jr.sway_rate = d.sway_rate;
    }
    if (all || kind == PK_PAN2) {                 /* PAN 2: VOX swaying a quarter of the way, in sync */
        for (k = 0; k < JR_PAN; k++)
            eng_jr.sway[k] = d.sway[k];
        eng_jr.sway_off = d.sway_off;
    }
    for (v = 0; v < EV_N; v++)
        if (all || (v == voice && v != EV_VOX))
            for (k = 0; k < SH_N; k++)
                eng_jr.shape[v][k] = d.shape[v][k];
    if (all || voice == EV_PULSE)                 /* (PULSE's page: its BLOOM too) */
        for (k = 0; k < BL_N; k++)
            eng_jr.bloom[k] = d.bloom[k];
    if (all || voice == EV_DRONE)
        for (v = 0; v < ENG_DRONES; v++)
            for (k = 0; k < DV_N; k++)
                eng_jr.dvoice[v][k] = d.dvoice[v][k];
    for (v = 0; v < JR_VSOUNDS; v++)
        if (all || (voice == EV_VOX && kind == PK_VSOUND && v == eng_jr.vcur))
            for (k = 0; k < JR_VS; k++)
                eng_jr.vsound[v][k] = d.vsound[v][k];
    if (kind == PK_VSING)                         /* VOX SINGS: the sound playing quiet, in the middle, as is */
        for (k = 0; k < 4; k++)
            eng_jr.sing[k][eng_jr.vcur % JR_VSOUNDS] = (uint8_t)(k == JR_SG_PLACE ? 64 : k == JR_SG_OCT ? 1 : 0);
    if (all) {
        eng_jr.dswell = d.dswell;
        jr_sing_default(&eng_jr);
        for (k = 0; k < NMACROS; k++)
            eng_jr.macro[k] = 64;
        settings_fx_default();
        settings_apply();
        changed();
        for (k = 0; k < 4; k++)
            ui.thr[k] = ui.bend[k] = ui.thr_base[k] = 0.0f;
        ui.warp_base = 0.0f;
        ui.pitch = ui.warp = 0.0f;
        ui.thr_kept = ui.thr_back = ui.bend_back = ui.pitch_kept = ui.pitch_back = 0;
        perf_send();
        /* Penumbra as a new unit, its settings aside: the user journeys and the sound library empty, the loop gone,
         * A and B gone, and the journey a new unit plays, all of it, its scenes too */
        journey_slots_clear();
        sound_slots_clear();
        engine_looper(LOOPER_CLEAR);
        {
            uint8_t *z = (uint8_t *)&sound_ab;
            uint32_t j;
            for (j = 0; j < sizeof sound_ab; j++)
                z[j] = 0;
        }
        ui.ab_goal = ui.ab_now = 0.0f;
        ui.sdest = -1;
        journey_open_preset(journey_first);
        changed_as(D_SET | D_JR | D_LOOP);
    }
    changed_jr();
    if (all)
        say("FACTORY SOUND", ": JOURNEYS, SOUNDS AND THE LOOP AS NEW");
    else
        say(kind == PK_VSOUND ? jr_vsound_name(eng_jr.vcur) : PAGE[(what - 1) % NPG].name, " RESET");   /* (VOX SINGS too) */
}
static void reset_ask(int what)                   /* SEL: once asks, twice does */
{
    char t[40];
    if (ui.rs_what == what && (int32_t)(ui.rs_until - plat_ms()) > 0) {
        ui.rs_what = 0;
        reset_now(what);
        return;
    }
    ui.rs_what = (uint8_t)what;
    ui.rs_until = plat_ms() + RESET_MS;
    put_s(put_s(t, what == RS_ALL ? "SEL AGAIN: " : "SEL AGAIN: RESET "), what == RS_ALL ? "ALL JOURNEYS, SOUNDS, LOOP"
                                         : PAGE[(what - 1) % NPG].kind == PK_VSOUND ? jr_vsound_name(eng_jr.vcur)
                                                                            : PAGE[(what - 1) % NPG].name);
    warn(t, 0);
}

/* ------------------------------------------------------------------ SLEEP --- */
/* the last three minutes: the loop stops and what is frozen lets go; then every 30 s a drone voice falls
 * away, the top first, into the reverb; at the end the clock stops (and it all fades) */
#define SLEEP_LAST_MS 180000u
static int sleep_left_ms(void) { return (int)(ui.sleep_at - plat_ms()); }
static void sleep_tick(void)
{
    int left, v;
    if (!ui.sleep)
        return;
    left = sleep_left_ms();
    if (left <= 0) {
        if (eng_clock.playing)
            tclock_stop(&eng_clock);
        ui.sleep = 0;
        say("GOOD NIGHT", 0);
        return;
    }
    if (left > (int)SLEEP_LAST_MS)
        return;
    if (ui.sleep_step == 0) {
        const looper_t *l = engine_looper_state();
        if (l->state == LS_PLAY || l->state == LS_DUB || l->state == LS_REC)
            engine_looper(LOOPER_PLAY);           /* (recording: it closes and plays; the next step stops it) */
        if (engine_frozen())
            engine_freeze();
        say("SLEEP: LETTING GO", 0);
        ui.sleep_step = 1;
        return;
    }
    if (ui.sleep_step == 1 && engine_looper_state()->state == LS_PLAY)
        engine_looper(LOOPER_PLAY);
    if (left <= (int)SLEEP_LAST_MS - 30000 * (int)ui.sleep_step) {   /* a drone voice, every 30 s */
        ui.sleep_step++;
        for (v = ENG_DRONES - 1; v >= 0; v--)
            if (engine_drone_on(v) && !(eng_jr.dswell >> v & 1u)) {
                engine_drone_key(v);
                break;
            }
    }
}

/* ================================================================== input === */
static void set_view(int v)
{
    if (v == ui.view)
        return;
    if (ui.view == V_BENCH && engine_load_testing())
        engine_load_test(0);                      /* the load test is the BENCH page's */
    ui.view = (uint8_t)v;
    ui.bring_on = 0;                              /* (SCENES' pick: that page's) */
    ann_say(VIEW_N[v], 0, ANN_NOW);
}

/* FX's rows (SELECT): the reverb and the delay, each with a second row of the finer things */
#define NFXROWS 4
static const char *const FXROW_N[NFXROWS] = {"REVERB", "REVERB 2", "DELAY", "DELAY 2"};
static const uint8_t FXROW_EF[NFXROWS] = {EF_RV_DECAY, EF_RV_MOD, EF_DL_TIME, EF_DL_LEVEL};   /* each row's first */

static const char *const HELP[NB] = {
    [B_FX] = "FX. HELD: THROWS, ALGO WARP", [B_SEL] = "THE PAGE'S. HOME: THE LOOP", [B_ENV] = "SHAPE. HELD: A/B",
    [B_LFO] = "JOURNEYS, SOUNDS",   [B_EDIT] = "SCENE. AGAIN: THE SCENES", [B_GLO] = "SYSTEM, BENCH",
    [B_HOME] = "HOME",              [B_SAVE] = "SAVE. IN A HOLD: KEEP IT", [B_ARP] = "FREEZE THE NOTES HELD",
    [B_SEQ] = "CLOCK: START, STOP", [B_REC] = "LOOP: RECORD, LAYER",
    [B_OCTDN] = "WHITE KEYS DOWN",  [B_OCTUP] = "WHITE KEYS UP"};   /* (PLAY held: the undo) */

static void loop_layer_out(void);                 /* (LOOP's SEL: below, with the page) */
/* a knob's speed: a step a click, unless it keeps spinning fast. Clicks less than KNOB_QUICK_MS apart make a
 * run; KNOB_RUN2 of them in a row go two steps a click, KNOB_RUN3 three. A slow click or a turn back starts
 * again at one, so a quick nudge never jumps. Only amounts use it (a level, a filter, a place): choosing (a
 * scene, a key, a row, a page) is always a step a click */
#define KNOB_QUICK_MS 70u
#define KNOB_RUN2 4u
#define KNOB_RUN3 10u
/* the detents: a knob let go can spring back a detent by itself, a click the other way hard on the last. A
 * click straight back within KNOB_BACK_MS is that, and is not taken; every other click counts, the first after
 * a rest too (no waking click: a knob answers at once). A knob choosing (a behaviour, a row, a page, a key: a
 * step a setting, choosing()) settles harder: a click back within KNOB_BACK_CHOOSE_MS is not taken either, so
 * a setting reached stays put as the hand lets go; an amount (a level, a filter) answers every turn. knobs_exact:
 * 1 a click a step (the simulator's scenarios, unless one asks otherwise), 2 no detents but the speed (the
 * browser's knobs) */
#define KNOB_BACK_MS 80u
#define KNOB_BACK_CHOOSE_MS 300u
uint8_t knobs_exact;
static int choosing(int role);                    /* (below, with the knobs' handlers) */
static int knob_take(int role, int e, uint32_t now)   /* the clicks the knob's handler gets (0: none) */
{
    const int r = role & 7, dir = e > 0 ? 1 : -1;
    const uint32_t dt = now - ui.enc_t[r];
    if (knobs_exact == 1) {
        ui.mult = 1;
        return e;
    }
    const int fresh = !ui.enc_t[r];               /* (never turned yet: no last click to spring back from) */
    const uint32_t win = choosing(role) ? KNOB_BACK_CHOOSE_MS : KNOB_BACK_MS;
    const int bounce = ui.enc_bounce[r];
    ui.enc_t[r] = now ? now : 1u;
    ui.enc_bounce[r] = 0;
    if (!fresh && knobs_exact != 2 && dt < win) {
        if (bounce && dir == ui.enc_dir[r])
            return 0;                             /* (the snap's bounce the first way: settled where it was) */
        if (!bounce && dir != ui.enc_dir[r]) {
            ui.enc_bounce[r] = 1;                 /* (straight back: the snap, not taken) */
            return 0;
        }
    }                                             /* (a second click back: the hand, turning back) */
    if (dir != ui.enc_dir[r] || dt >= KNOB_QUICK_MS)
        ui.enc_run[r] = 0;
    else if (ui.enc_run[r] < 255u)
        ui.enc_run[r]++;
    ui.enc_dir[r] = (int8_t)dir;
    ui.mult = (uint8_t)(ui.enc_run[r] >= KNOB_RUN3 ? 3 : ui.enc_run[r] >= KNOB_RUN2 ? 2 : 1);
    return e;
}
static void button(int i)
{
    switch (i) {
    case B_HOME: set_view(V_HOME); break;
    case B_ENV:
        if (ui.view == V_LOOP) {                  /* LOOP: the layer's other knobs */
            ui.lpage ^= 1u;
            say(ui.lpage ? "PAN, DRIFT, TONE, SWELL" : "LEVEL, SOUND, OCTAVE, MUTE", 0);
        } else if (ui.view == V_SHAPE) {                 /* again: the next voice */
            ui.vsel = (uint8_t)((ui.vsel + 1) % NPG);
            say(PAGE[ui.vsel].name, 0);
        } else {
            set_view(V_SHAPE);
        }
        break;
    case B_EDIT:                                  /* SCENE, and again SCENES, and back */
        if (ui.view == V_SCENE) {
            set_view(V_SCENES);
        } else if (ui.view == V_SCENES) {
            if (ui.ssel >= eng_jr.nscenes)        /* (the row for a scene more: the last) */
                ui.ssel = (uint8_t)(eng_jr.nscenes ? eng_jr.nscenes - 1 : 0);
            set_view(V_SCENE);
        } else {
            ui.ssel = engine_jr()->cur;
            set_view(V_SCENE);
        }
        break;
    case B_SEQ:
        if (eng_clock.playing)
            tclock_stop(&eng_clock);
        else
            tclock_play(&eng_clock);
        say(eng_clock.playing ? "STOP" : "PLAY", 0);
        break;
    case B_FX: set_view(V_FX); break;
    case B_LFO: set_view(ui.view == V_JOURNEY ? V_SOUNDS : V_JOURNEY); break;   /* (again: the sounds) */
    case B_GLO: set_view(ui.view == V_SYSTEM ? V_BENCH : V_SYSTEM); break;
    case B_ARP:
        say(engine_frozen() ? "LET GO" : ui.wheld ? "FROZEN" : "NOTHING HELD", 0);
        engine_freeze();
        break;
    case B_PLAY: loop_play(); break;
    case B_REC: rec_button(); break;
    case B_SAVE:
        if (!keep_hold())
            save_button();
        break;
    case B_OCTDN:
    case B_OCTUP: {
        char t[8];
        ui.oct = (int8_t)clamp_i(ui.oct + (i == B_OCTUP ? 1 : -1), -2, 2);
        put_sgn(t, ui.oct);
        say("OCTAVE ", t);
        break;
    }
    case B_SEL:
        if (ui.view == V_SYSTEM && ui.row == R_RESET)
            reset_ask(RS_ALL);
        else if (ui.view == V_SHAPE)
            reset_ask(ui.vsel + 1);               /* (0 is no page: rs_what's none) */
        else if (ui.view == V_SYSTEM)
            row_set(ui.row, row_get(ui.row) + 1);
        else if (ui.view == V_BENCH) {
            int on = !engine_load_testing();      /* (the engine takes it at its next block) */
            engine_load_test(on);
            say(on ? "LOAD TEST ON" : "LOAD TEST OFF", 0);
        } else if (ui.view == V_SCENE)
            store_scene();
        else if (ui.view == V_SCENES)
            scenes_sel();
        else if (ui.view == V_JOURNEY)
            journey_sel();
        else if (ui.view == V_SOUNDS)
            sound_load(ui.snd_row);
        else if (ui.view == V_LOOP)
            loop_layer_out();
        else if (ui.view == V_HOME)
            set_view(V_LOOP);                     /* HOME's: the loop's layers */
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------- LOOP --- */
/* LOOP (SEL on HOME): the loop's layers, one a row. SELECT: the layer; the knobs its LEVEL (100%: as played),
 * its SOUND (as played: each note the VOX sound it was played with; or one of the four for all of them), its
 * OCTAVE (one down, as played, one up) and MUTE; SEL twice takes the layer out (the ones over it move down).
 * The engine does each (engine_loop_layer); the page shows the looper as it is */
static const char *const LK_N[8] = {"LEVEL", "SOUND", "OCTAVE", "MUTE", "PAN", "DRIFT", "TONE", "SWELL"};
static int loop_layers(void)
{
    const looper_t *l = engine_looper_state();
    return l->state == LS_EMPTY || l->state == LS_REC ? 0 : l->layers;
}
static int loop_row(void)
{
    int n = loop_layers();
    return n ? clamp_i(ui.lrow, 0, n - 1) : 0;
}
/* a layer's notes and hits, and the sound its notes were played with (0 .. 3; -1 more than one, -2 the one
 * in hand: a loop from before 1.5; -3 no notes) */
static void loop_layer_info(int y, int *notes, int *hits, int *snd)
{
    const looper_t *l = engine_looper_state();
    int i, n = l->n > LP_EVENTS ? LP_EVENTS : l->n;
    *notes = *hits = 0;
    *snd = -3;
    for (i = 0; i < n; i++) {
        const lp_ev_t *e = &l->ev[i];
        if (e->layer != y || !e->vel)
            continue;
        if ((e->kind & 15u) == LK_HIT) {
            (*hits)++;
        } else {
            int s = (e->kind >> 4) ? (int)(e->kind >> 4) - 1 : -2;
            (*notes)++;
            *snd = *snd == -3 || *snd == s ? s : -1;
        }
    }
}
static const char *loop_sound_name(int y)          /* what the layer's notes sound with */
{
    const looper_t *l = engine_looper_state();
    int notes, hits, snd;
    if (l->lay[y].snd)
        return jr_vsound_name(l->lay[y].snd - 1);
    loop_layer_info(y, &notes, &hits, &snd);
    return snd >= 0 ? jr_vsound_name(snd) : snd == -1 ? "MIXED" : snd == -2 ? "IN HAND" : hits ? "KICK, BLOOM" : "EMPTY";
}
static void loop_row_text(int y, char *b)
{
    const looper_t *l = engine_looper_state();
    int notes, hits, snd;
    char *q;
    if (l->lay[y].mute) {
        put_s(b, "MUTED");
        return;
    }
    loop_layer_info(y, &notes, &hits, &snd);
    q = put_s(b, loop_sound_name(y));
    if (notes && l->lay[y].oct == 1 && l->lay[y].level == 100 && l->lay[y].pan == 64 && !l->lay[y].drift &&
        l->lay[y].tone == 64 && l->lay[y].swell == 64 && (!l->lay[y].beats || l->lay[y].beats == l->len / LP_BEAT))
        q = put_s(put_i(put_s(q, "  "), notes), notes == 1 ? " NOTE" : " NOTES");   /* (nothing set: its notes) */
    if (l->lay[y].oct != 1)
        q = put_s(q, l->lay[y].oct ? "  +1" : "  -1");
    if (l->lay[y].level != 100)
        q = put_s(put_i(put_s(q, "  "), l->lay[y].level), "%");
    if (l->lay[y].pan != 64)
        q = put_pan(put_s(q, "  "), l->lay[y].pan, 1);   /* (as PAN's knob says it) */
    if (l->lay[y].drift)
        q = put_s(q, "~");
    if (l->lay[y].tone != 64 || l->lay[y].swell != 64)
        q = put_s(q, "  *");
    if (l->lay[y].beats && l->lay[y].beats != l->len / LP_BEAT)
        put_s(put_i(put_s(q, "  "), l->lay[y].beats), "B");   /* (a length of its own, in beats) */
}
static void loop_knob_text(int y, int k, char *b)   /* k: 0 .. 7, the two pages' */
{
    const lp_layer_t *ly = &engine_looper_state()->lay[y];
    switch (k) {
    case 4: put_pan(b, ly->pan, 1); return;
    case 5:
        if (ly->drift)
            put_pct(b, ly->drift);
        else
            put_s(b, "STILL");
        return;
    case 6: put_spct(b, ly->tone - 64); return;
    case 7: put_spct(b, ly->swell - 64); return;
    case 0: put_s(put_i(b, ly->level), "%"); break;
    case 1: put_s(b, ly->snd ? jr_vsound_name(ly->snd - 1) : "PLAYED"); break;
    case 2: put_sgn(b, (int)ly->oct - 1); break;
    default: put_s(b, ly->mute ? "MUTED" : "PLAYS"); break;
    }
}
static void loop_layer_knob(int k, int e)
{
    const looper_t *l = engine_looper_state();
    char t[40], b[16];
    int y = loop_row(), v;
    const lp_layer_t *ly = &l->lay[y];
    if (!loop_layers()) {
        warn("NO LOOP YET: REC RECORDS", 0);
        return;
    }
    ui.ldel = 0;
    k += ui.lpage ? 4 : 0;                        /* (LL_LEVEL .. LL_SWELL: the knobs' order, page by page) */
    switch (k) {
    case 0: v = clamp_i(ly->level + 2 * e * ui.mult, 0, 127); break;
    case 1: v = clamp_i(ly->snd + (e > 0 ? 1 : -1), 0, JR_VSOUNDS); break;
    case 2: v = clamp_i(ly->oct + (e > 0 ? 1 : -1), 0, 2); break;
    case 3: v = e > 0; break;
    default: v = clamp_i((&ly->pan)[k - 4] + 2 * e * ui.mult, 0, 127); break;
    }
    engine_loop_layer(y, k, v);
    switch (k) {                                  /* said as it will be (the engine takes it at its next block) */
    case 0: put_s(put_i(b, v), "%"); break;
    case 1: put_s(b, v ? jr_vsound_name(v - 1) : "AS PLAYED"); break;
    case 2: put_sgn(b, v - 1); break;
    case 3: put_s(b, v ? "MUTED" : "PLAYS"); break;
    case 4: put_pan(b, v, 0); break;
    case 5:
        if (v)
            put_pct(b, v);
        else
            put_s(b, "STILL");
        break;
    default: put_spct(b, v - 64); break;
    }
    put_s(put_s(put_s(put_s(put_i(put_s(t, "LAYER "), y + 1), " "), k == 3 ? "" : LK_N[k]), k == 3 ? "" : " "), b);
    say(t, 0);
}
/* a layer's length: the loop's, or its own in beats (ALGO, 1 .. 64): shorter cuts its end, longer leaves a
 * rest, so it comes round against the others */
static int loop_beats(void) { return (int)(engine_looper_state()->len / LP_BEAT); }
static char *put_len(char *b, int beats)
{
    if (!beats || beats == loop_beats())
        return put_s(b, "AS THE LOOP");
    return put_s(put_i(b, beats), beats == 1 ? " BEAT" : " BEATS");
}
static void loop_len_knob(int e)
{
    const looper_t *l = engine_looper_state();
    char t[40];
    int y = loop_row(), cur = l->lay[y].beats ? l->lay[y].beats : loop_beats(), v = clamp_i(cur + e, 1, 64);
    ui.ldel = 0;
    engine_loop_layer(y, LL_BEATS, v == loop_beats() ? 0 : v);
    put_len(put_s(put_i(put_s(t, "LAYER "), y + 1), " LENGTH "), v);
    say(t, 0);
}
static void loop_layer_out(void)                  /* SEL: once asks, again (within RESET_MS) takes the layer out */
{
    const looper_t *l = engine_looper_state();
    char t[40];
    int y = loop_row();
    if (!loop_layers()) {
        warn("NO LOOP YET: REC RECORDS", 0);
        return;
    }
    if (l->state == LS_DUB) {
        warn("RECORDING A LAYER: REC KEEPS IT", 0);
        return;
    }
    if (!ui.ldel || plat_ms() - ui.ldel_t > 3000u) {
        ui.ldel = 1;
        ui.ldel_t = plat_ms();
        put_s(put_i(put_s(t, "TAKE OUT LAYER "), y + 1), "? SEL AGAIN");
        warn(t, 0);
        return;
    }
    ui.ldel = 0;
    engine_loop_layer(y, LOOP_LAYER_DELETE, 0);
    put_s(put_i(put_s(t, "LAYER "), y + 1), l->layers > 1 ? " TAKEN OUT" : " TAKEN OUT: LOOP CLEARED");
    say(t, 0);
    if (ui.lrow && ui.lrow >= l->layers - 1)
        ui.lrow--;
}

static void select_turn(int e)
{
    char t[40], v[24];
    switch (ui.view) {
    case V_HOME: {                                /* MORPH: by hand toward the next scene, or the one before */
        const jrun_t *r = engine_jr();
        int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
        if (n < 2 || r->travelling) {
            warn(n < 2 ? "ONE SCENE: NOWHERE TO GO" : "ON THE WAY: WAIT", 0);
            break;
        }
        engine_morph(e);
        if (r->mamt <= 0.0f)                      /* (setting out) */
            say_n("MORPH TO SCENE ", jr_next_playing(&eng_jr, r->cur, e > 0 ? 1 : -1) + 1);
        break;
    }
    case V_SYSTEM:
        ui.row = (uint8_t)clamp_i(ui.row + e, 0, NROWS - 1);
        row_text(ui.row, v);
        put_s(put_s(put_s(t, ROW_N[ui.row]), " "), v);
        ann_say(t, 0, ANN_NOW);
        break;
    case V_SHAPE:
        ui.vsel = (uint8_t)clamp_i(ui.vsel + e, 0, NPG - 1);
        ann_say(PAGE[ui.vsel].name, 0, ANN_NOW);
        break;
    case V_SCENE:
        ui.srow = (uint8_t)clamp_i(ui.srow + e, 0, NSF - 1);
        sf_text(scene_sel(), ui.srow, v);
        put_s(put_s(put_s(t, SF_N[ui.srow]), " "), v);
        ann_say(t, 0, ANN_NOW);
        break;
    case V_SCENES: {
        char n[32];
        ui.ssel = (uint8_t)clamp_i(ui.ssel + e, 0, scn_rows() - 1);
        ui.bring_on = 0;
        scenes_row(ui.ssel, n, v);
        put_s(put_s(put_s(t, n), v[0] ? ", " : ""), v);
        ann_say(t, 0, ANN_NOW);
        break;
    }
    case V_FX:
        ui.fxrow = (uint8_t)clamp_i(ui.fxrow + e, 0, NFXROWS - 1);
        ann_say(FXROW_N[ui.fxrow], 0, ANN_NOW);
        break;
    case V_JOURNEY:
        ui.jrow = (uint8_t)clamp_i(ui.jrow + e, 0, JROWS - 1);
        jrow_name(ui.jrow, v);
        ann_say(v, 0, ANN_NOW);
        break;
    case V_SOUNDS:
        ui.snd_row = (uint8_t)clamp_i(ui.snd_row + e, 0, SND_SLOTS - 1);
        put_s(put_i(put_s(v, "SOUND "), ui.snd_row + 1), sound_slot_used(ui.snd_row) ? "" : ": EMPTY");
        ann_say(v, 0, ANN_NOW);
        break;
    case V_LOOP: {
        int n = loop_layers();
        if (!n)
            break;
        ui.lrow = (uint8_t)clamp_i(loop_row() + e, 0, n - 1);
        ui.ldel = 0;
        loop_row_text(ui.lrow, v);
        put_s(put_s(put_i(put_s(t, "LAYER "), ui.lrow + 1), ": "), v);
        ann_say(t, 0, ANN_NOW);
        break;
    }
    default: break;
    }
}

static const char *const FX_N[EF_N] = {"DECAY", "SIZE", "SHIMMER", "TONE", "TIME", "FEEDBACK", "TONE", "WEAR",
                                       "MOTION", "LOW CUT", "INTERVAL", "LEVEL", "LEVEL", "LOW CUT", "PING-PONG", "WARP"};
static int fx_of(int row, int k) { return FXROW_EF[row % NFXROWS] + k; }
static void fx_text(int i, char *b)
{
    const char *n = engine_fx_value_name(i, cfg.fx[i]);
    if (n)
        put_s(b, n);
    else if (i == EF_DL_WARP)                     /* how far WARP bends the time: octaves either way */
        put_s(put_d1(b, (uint32_t)(cfg.fx[i] * 10 + 32) / 64u), " OCT");
    else
        put_pct(b, cfg.fx[i]);
}

static void hk_turn(int k, int e);                /* (HOME's knob pages: below, with MIDI's controls) */
static void home_page_turn(int e);
static void knob_turn(int k, int e)
{
    char t[40], v[16];
    switch (ui.view) {
    case V_SYSTEM: row_set(ui.row, row_get(ui.row) + (e > 0 ? 1 : -1)); break;
    case V_HOME: hk_turn(k, e); break;            /* (the page ALGO chose) */
    case V_SHAPE: shape_turn(k, e); break;
    case V_LOOP: loop_layer_knob(k, e); break;
    case V_JOURNEY:                               /* any knob: the sound locked (right), or the journey's (left) */
        cfg.sound_lock = (uint8_t)(e > 0);
        changed();
        say(cfg.sound_lock ? "SOUND LOCKED: IT STAYS" : "SOUND: EACH JOURNEY'S OWN", 0);
        break;
    case V_SCENE:
        if (k == 0) {
            int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
            ui.ssel = (uint8_t)clamp_i(ui.ssel + e, 0, n - 1);
            say_n("SCENE ", ui.ssel + 1);
        } else {
            sf_turn(ui.srow, e);
        }
        break;
    case V_SCENES: scenes_knob(k, e); break;
    case V_FX: {
        int i = fx_of(ui.fxrow, k), step = engine_fx_max(i) < 127 ? 1 : 2;
        cfg.fx[i] = (uint8_t)clamp_i(cfg.fx[i] + (engine_fx_max(i) <= 2 ? (e > 0 ? 1 : -1) : step * e * ui.mult), 0,
                                     engine_fx_max(i));   /* (a switch: one step a turn) */
        engine_fx(i, cfg.fx[i]);
        changed();
        fx_text(i, v);
        put_s(put_s(put_s(put_s(put_s(t, FXROW_N[ui.fxrow]), " "), FX_N[i]), " "), v);
        say(t, 0);
        break;
    }
    default: break;
    }
}

/* ----------------------------------------------------------- MIDI, the DAW --- */
/* On the channel (SYSTEM's MIDI CHANNEL; OFF: none of it), both ways: VOX's notes (the white keys out as
 * they sound: engine.c), the CCs of CCMAP (a DAW automates them; anything that moves one, a knob, A/B, a
 * load, sends it), the program changes (PC_*: scenes, journeys). On the next channel the black keys as
 * notes 36 .. 46, both ways: a DAW playing them back presses the keys, holds and all. The CCs are in the
 * ranges MIDI leaves free (14-31, 70-73 the sound controllers, 85-90, 102-117) */
enum { CK_MACRO, CK_THROW, CK_WARP, CK_TIDE, CK_DMOTION, CK_LEVEL, CK_PAN, CK_RATE, CK_OFFSET, CK_FX,
       CK_SHAPE, CK_BLOOMS, CK_SWELLS, CK_TRAVEL, CK_MORPH, CK_SCENE, CK_AB };
/* 1.9's (HOME's pages, the kick, the moves): 52-55 DRONE (FILTER BODY SWARM WAVE), 56-59 VOX (the sound
 * playing's BRIGHT FILTER RESO RELEASE), 60-63 ALIVE (SINGS BLOOMS SWELLS TRAVELS), 81-83 the kick's DROP DECAY
 * CLICK, 44-46 its TUNE DRIVE DUCK, 119 BY ITSELF, 3 MORPH (64: at the scene), 9 SCENE (16 a scene), 118 A/B.
 * (74-80: KNOBS' CONTROLLER, never taken.) A knob of a few steps spreads them over 0 .. 127 */
#define CKS(pg, k) ((pg) << 2 | (k))
typedef struct { uint8_t cc, kind, i; } ccmap_t;
static const ccmap_t CCMAP[NCC] = {
    {14, CK_MACRO, MAC_DRONE}, {15, CK_MACRO, MAC_VOX}, {16, CK_MACRO, MAC_SPACE}, {17, CK_MACRO, MAC_TONE},
    {18, CK_THROW, 0}, {19, CK_THROW, 1}, {20, CK_THROW, 2}, {21, CK_THROW, 3}, {22, CK_WARP, 0},   /* SHIMMER FEEDBACK FREEZE DIP */
    {23, CK_TIDE, TD_RATE}, {24, CK_TIDE, TD_DRONE}, {25, CK_TIDE, TD_SPACE}, {26, CK_TIDE, TD_VOX}, {27, CK_TIDE, TD_SHAPE},
    {28, CK_DMOTION, DM_RATE}, {29, CK_DMOTION, DM_SWEEP}, {30, CK_DMOTION, DM_WIDTH}, {31, CK_DMOTION, DM_DRIFT},
    {70, CK_LEVEL, EV_DRONE}, {71, CK_LEVEL, EV_VOX}, {72, CK_LEVEL, EV_PULSE}, {73, CK_LEVEL, EV_TEX},
    {85, CK_PAN, EV_DRONE}, {86, CK_PAN, EV_VOX}, {87, CK_PAN, EV_PULSE}, {88, CK_PAN, EV_TEX}, {89, CK_RATE, 0}, {90, CK_OFFSET, 0},
    {102, CK_FX, 0}, {103, CK_FX, 1}, {104, CK_FX, 2}, {105, CK_FX, 3}, {106, CK_FX, 4}, {107, CK_FX, 5},
    {108, CK_FX, 6}, {109, CK_FX, 7}, {110, CK_FX, 8}, {111, CK_FX, 9}, {112, CK_FX, 10}, {113, CK_FX, 11},
    {114, CK_FX, 12}, {115, CK_FX, 13}, {116, CK_FX, 14}, {117, CK_FX, 15},   /* the FX page, row by row */
    {52, CK_SHAPE, CKS(PG_DRONE, 0)}, {53, CK_SHAPE, CKS(PG_DRONE, 1)}, {54, CK_SHAPE, CKS(PG_DRONE, 2)},
    {55, CK_SHAPE, CKS(PG_DRONE, 3)},
    {56, CK_SHAPE, CKS(PG_VOX, 0)}, {57, CK_SHAPE, CKS(PG_VOX2, 1)}, {58, CK_SHAPE, CKS(PG_VOX2, 2)},
    {59, CK_SHAPE, CKS(PG_VOX, 2)},
    {60, CK_SHAPE, CKS(PG_SING, 0)}, {61, CK_BLOOMS, 0}, {62, CK_SWELLS, 0}, {63, CK_TRAVEL, 0},
    {81, CK_SHAPE, CKS(PG_PULSE, 0)}, {82, CK_SHAPE, CKS(PG_PULSE, 1)}, {83, CK_SHAPE, CKS(PG_PULSE, 2)},
    {44, CK_SHAPE, CKS(PG_PULSE2, 0)}, {45, CK_SHAPE, CKS(PG_PULSE2, 1)}, {46, CK_SHAPE, CKS(PG_PULSE2, 2)},
    {119, CK_SHAPE, CKS(PG_PULSE2, 3)},
    {3, CK_MORPH, 0}, {9, CK_SCENE, 0}, {118, CK_AB, 0}};
#define MIDI_KEY0 36                              /* the first black key's note, on the next channel */
#define CC_PER_FRAME 8                            /* (a load moves them all: the ring has room for these) */
static int signed_cc(float x) { return clamp_i(x < 0.0f ? 64 + round_i(x * (64.0f / 127.0f)) : 64 + round_i(x * (63.0f / 127.0f)), 0, 127); }
static float cc_signed(int v) { return v < 64 ? (float)(v - 64) * (127.0f / 64.0f) : (float)(v - 64) * (127.0f / 63.0f); }
static int cc_spread(int x, int steps) { return steps ? (x * 127 + steps / 2) / steps : x; }   /* (steps 0: 0 .. 127) */
static int cc_unspread(int v, int steps) { return steps ? (v * steps + 63) / 127 : v; }
static int cc_popc(uint32_t m) { int n = 0; for (; m; m &= m - 1u) n++; return n; }
static float cc_morph_now(void)                   /* MORPH: how far, -1 (the scene before) .. 0 (here) .. 1 (the next) */
{
    const jrun_t *r = engine_jr();
    const int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
    if (r->mamt <= 0.0f)
        return 0.0f;
    (void)n;
    return r->mdir > 0 ? r->mamt : -r->mamt;
}
static int cc_scene_now(void)                     /* the scene playing, or the one on its way to */
{
    const jrun_t *r = engine_jr();
    return ui.sdest >= 0 && (r->travelling || r->cur != ui.sdest) ? ui.sdest : r->cur;
}
static int morph_cc = -1;                         /* MORPH's CC as it came (the last of a frame's: midi_take applies it) */
static int cc_get(int c)                          /* the control now, 0 .. 127 */
{
    const ccmap_t *m = &CCMAP[c];
    switch (m->kind) {
    case CK_MACRO: return eng_jr.macro[m->i];
    case CK_THROW: return m->i == 3 ? signed_cc(ui.thr[3]) : clamp_i(round_i(ui.thr[m->i]), 0, 127);   /* (DIP: 64 open) */
    case CK_WARP: return signed_cc(ui.warp);
    case CK_TIDE: return eng_jr.tide[m->i];
    case CK_DMOTION: return eng_jr.dmotion[m->i];
    case CK_LEVEL: return m->i == EV_VOX ? vsound()[VS_LEVEL] : eng_jr.shape[m->i][SH_LEVEL];
    case CK_PAN: return eng_jr.pan[m->i];
    case CK_RATE: return eng_jr.sway_rate;
    case CK_OFFSET: return eng_jr.sway_off;
    case CK_SHAPE: return cc_spread(*pg_ptr(m->i >> 2, m->i & 3), pg_steps(m->i >> 2, m->i & 3));
    case CK_BLOOMS: return cc_spread(eng_jr.bloom_auto, JR_SING_N - 1);
    case CK_SWELLS: return cc_spread(cc_popc(eng_jr.dswell), ENG_DRONES);
    case CK_TRAVEL: return cc_spread(eng_jr.travel, JR_TRAVEL_N - 1);
    case CK_MORPH: return signed_cc(cc_morph_now() * 127.0f);
    case CK_SCENE: return cc_scene_now() * 16;
    case CK_AB: return sound_ab.have == 3u ? clamp_i(round_i(ui.ab_goal * 127.0f), 0, 127) : 0;
    default: {
        int f = fx_of(m->i / 4, m->i % 4), mx = engine_fx_max(f);
        return mx >= 127 ? cfg.fx[f] : (cfg.fx[f] * 127 + mx / 2) / (mx ? mx : 1);   /* (a switch: its steps spread) */
    }
    }
}
static void cc_set(int c, int v)                  /* a CC came: the control there, quietly */
{
    const ccmap_t *m = &CCMAP[c];
    switch (m->kind) {
    case CK_MACRO: eng_jr.macro[m->i] = (uint8_t)v; changed_jr(); break;
    case CK_THROW:                                /* (held where it is put: no drift back) */
        ui.thr[m->i] = ui.thr_base[m->i] = m->i == 3 ? cc_signed(v) : (float)v;
        ui.thr_back = 0;
        break;
    case CK_WARP: ui.warp = ui.warp_base = cc_signed(v); ui.thr_back = 0; break;
    case CK_TIDE: eng_jr.tide[m->i] = (uint8_t)v; changed_jr(); break;
    case CK_DMOTION: eng_jr.dmotion[m->i] = (uint8_t)v; changed_jr(); break;
    case CK_LEVEL:
        if (m->i == EV_VOX)
            vsound()[VS_LEVEL] = (uint8_t)v;
        else
            eng_jr.shape[m->i][SH_LEVEL] = (uint8_t)v;
        changed_jr();
        break;
    case CK_PAN: eng_jr.pan[m->i] = (uint8_t)v; changed_jr(); break;
    case CK_RATE: eng_jr.sway_rate = (uint8_t)v; changed_jr(); break;
    case CK_OFFSET: eng_jr.sway_off = (uint8_t)v; changed_jr(); break;
    case CK_SHAPE: {
        const int pg = m->i >> 2, k = m->i & 3;
        *pg_ptr(pg, k) = (uint8_t)cc_unspread(v, pg_steps(pg, k));
        changed_jr();
        break;
    }
    case CK_BLOOMS: eng_jr.bloom_auto = (uint8_t)cc_unspread(v, JR_SING_N - 1); changed_jr(); break;
    case CK_SWELLS: {                             /* (how many come and go: the top voices first, as ALIVE's) */
        const int n = cc_unspread(v, ENG_DRONES);
        eng_jr.dswell = (uint8_t)((((1u << n) - 1u) << (ENG_DRONES - n)) & ((1u << ENG_DRONES) - 1u));
        changed_jr();
        break;
    }
    case CK_TRAVEL: eng_jr.travel = (uint8_t)cc_unspread(v, JR_TRAVEL_N - 1); changed_jr(); break;
    case CK_MORPH: morph_cc = v; break;           /* (applied after the frame's MIDI: the engine's MORPH moves a block later) */
    case CK_SCENE: {
        const int n = eng_jr.nscenes ? eng_jr.nscenes : 1, to = clamp_i(v / 16, 0, n - 1);
        if (to != cc_scene_now())
            scene_go(to);
        break;
    }
    case CK_AB:
        if (sound_ab.have == 3u) {
            ui.load_t = 1.0f;
            ui.ab_goal = (float)v * (1.0f / 127.0f);
        }
        break;
    default: {
        int f = fx_of(m->i / 4, m->i % 4), mx = engine_fx_max(f);
        cfg.fx[f] = (uint8_t)(mx >= 127 ? v : (v * mx + 63) / 127);
        engine_fx(f, cfg.fx[f]);
        changed();
        break;
    }
    }
}

/* ------------------------------------------------------ HOME's knob pages --- */
/* ALGO on HOME steps through six pages, shaping first: DRONE its filter, body, swarm and wave (SHAPE's DRONE);
 * VOX the sound playing's brightness, filter, resonance and release; MOTION the drone's own sweep, its rate,
 * its drift, and how far the tides reach; SPACE the reverb's and the delay's return, the reverb's decay and
 * shimmer (the FX page's); MIX each part's level; ALIVE what plays by itself (the sound playing's singing,
 * BLOOM, the drone voices that come and go, travelling). All but SPACE are the journey's, saved with it.
 * THROWS (after SPACE): FX's throws DIP, WARP, FEEDBACK and FREEZE, left where they are set (FX held throws from
 * there, and let go they drift back there). (The tempo: ALGO on every other page) */
enum { HP_DRONE, HP_VOX, HP_MOTION, HP_SPACE, HP_THROWS, HP_MIX, HP_ALIVE, HP_N };
static const char *const HP_NAME[HP_N] = {"DRONE", "VOX", "MOTION", "SPACE", "THROWS", "MIX", "ALIVE"};
enum { HK_SHAPE, HK_LEVEL, HK_FX, HK_TIDES, HK_SING, HK_BLOOM, HK_SWELLS, HK_TRAVEL, HK_THROW };
#define HK_WARP 4                                     /* (HK_THROW's i: a throw 0..3, or WARP) */
typedef struct { const char *name; uint8_t kind, i; } hknob_t;
#define HKS(pg, k) ((pg) << 2 | (k))                  /* (a SHAPE page's knob) */
static const hknob_t HKNOB[HP_N][4] = {
    {{"FILTER", HK_SHAPE, HKS(PG_DRONE, 0)}, {"BODY", HK_SHAPE, HKS(PG_DRONE, 1)}, {"SWARM", HK_SHAPE, HKS(PG_DRONE, 2)},
     {"WAVE", HK_SHAPE, HKS(PG_DRONE, 3)}},
    {{"BRIGHT", HK_SHAPE, HKS(PG_VOX, 0)}, {"FILTER", HK_SHAPE, HKS(PG_VOX2, 1)}, {"RESO", HK_SHAPE, HKS(PG_VOX2, 2)},
     {"RELEASE", HK_SHAPE, HKS(PG_VOX, 2)}},
    {{"SWEEP", HK_SHAPE, HKS(PG_DRONE2, 1)}, {"RATE", HK_SHAPE, HKS(PG_DRONE2, 0)}, {"DRIFT", HK_SHAPE, HKS(PG_DRONE2, 3)},
     {"TIDES", HK_TIDES, 0}},
    {{"REVERB", HK_FX, EF_RV_LEVEL}, {"DECAY", HK_FX, EF_RV_DECAY}, {"SHIMMER", HK_FX, EF_RV_SHIMMER}, {"DELAY", HK_FX, EF_DL_LEVEL}},
    {{"DIP", HK_THROW, 3}, {"WARP", HK_THROW, HK_WARP}, {"FEEDBACK", HK_THROW, 1}, {"FREEZE", HK_THROW, 2}},
    {{"DRONE", HK_LEVEL, EV_DRONE}, {"VOX", HK_LEVEL, EV_VOX}, {"PULSE", HK_LEVEL, EV_PULSE}, {"TEXTURE", HK_LEVEL, EV_TEX}},
    {{"SINGS", HK_SING, 0}, {"BLOOMS", HK_BLOOM, 0}, {"SWELLS", HK_SWELLS, 0}, {"TRAVELS", HK_TRAVEL, 0}}};
static int hk_signed(int k);
static const char *const HK_OFTEN[JR_SING_N] = {"-", "RARE", "SOME", "OFTEN"};
static const hknob_t *hknob(int k) { return &HKNOB[cfg.home_page % HP_N][k & 3]; }
static int popc5(uint32_t m) { int n = 0; for (; m; m &= m - 1u) n++; return n; }

static int hk_get(int k, int *max)                /* the knob's value now, 0 .. *max */
{
    const hknob_t *h = hknob(k);
    *max = 127;
    switch (h->kind) {
    case HK_SHAPE: {
        const int st = pg_steps(h->i >> 2, h->i & 3);
        if (st)
            *max = st;
        return *pg_ptr(h->i >> 2, h->i & 3);
    }
    case HK_LEVEL: return h->i == EV_VOX ? vsound()[VS_LEVEL] : eng_jr.shape[h->i][SH_LEVEL];
    case HK_FX: *max = engine_fx_max(h->i); return cfg.fx[h->i];
    case HK_TIDES: return (eng_jr.tide[TD_DRONE] + eng_jr.tide[TD_SPACE] + eng_jr.tide[TD_VOX] + 1) / 3;
    case HK_SING: *max = JR_SING_N - 1; return JR_SING(&eng_jr, eng_jr.vcur % JR_VSOUNDS);
    case HK_BLOOM: *max = JR_SING_N - 1; return eng_jr.bloom_auto;
    case HK_SWELLS: *max = ENG_DRONES; return popc5(eng_jr.dswell);
    case HK_THROW:                                /* (DIP and WARP either way: 127 the middle of 0 .. 254) */
        if (h->i == HK_WARP || h->i == 3) {
            *max = 254;
            return 127 + round_i(h->i == HK_WARP ? ui.warp : ui.thr[3]);
        }
        return clamp_i(round_i(ui.thr[h->i]), 0, 127);
    default: *max = JR_TRAVEL_N - 1; return eng_jr.travel;
    }
}
static int hk_signed(int k)                       /* an offset from as made: its arc fills from the top */
{
    const hknob_t *h = hknob(k);
    return (h->kind == HK_SHAPE && (PAGE[h->i >> 2].sgn >> (h->i & 3) & 1u)) ||
           (h->kind == HK_THROW && (h->i == HK_WARP || h->i == 3));
}

static void hk_text(int k, char *b)               /* short, for the knob */
{
    const hknob_t *h = hknob(k);
    int mx, v = hk_get(k, &mx);
    switch (h->kind) {
    case HK_SHAPE: shape_text(h->i >> 2, h->i & 3, b); break;
    case HK_FX: fx_text(h->i, b); break;
    case HK_SING:
    case HK_BLOOM: put_s(b, HK_OFTEN[v % JR_SING_N]); break;
    case HK_SWELLS: put_s(put_i(b, v), "/5"); break;
    case HK_TRAVEL: if (v) put_i(b, JR_TRAVEL_BARS[v % JR_TRAVEL_N]); else put_s(b, "-"); break;
    case HK_LEVEL: put_s(put_i(b, v), "%"); break;   /* (a level: its own number, 100% as made) */
    case HK_THROW:
        if (h->i == HK_WARP)
            warp_text(b);
        else
            thr_text(h->i, b);
        break;
    default: put_pct(b, v); break;
    }
}

static void hk_turn(int k, int e)
{
    const hknob_t *h = hknob(k);
    const int step = e > 0 ? 1 : -1, amt = 2 * e * ui.mult;
    char t[48], v[16];
    int i;
    switch (h->kind) {
    case HK_SHAPE: {                              /* (as on SHAPE's page: a step a click where it has a few) */
        const int pg = h->i >> 2, kk = h->i & 3, st = pg_steps(pg, kk);
        uint8_t *p = pg_ptr(pg, kk);
        *p = (uint8_t)(st ? clamp_i(*p + step, 0, st) : clamp_i(*p + amt, 0, 127));
        changed_jr();
        shape_text(pg, kk, v);
        put_s(put_s(put_s(put_s(put_s(t, PAGE[pg].voice == EV_VOX ? jr_vsound_name(eng_jr.vcur) : "DRONE"), " "),
                                h->name), " "), v);
        say(t, 0);
        return;
    }
    case HK_LEVEL: {
        uint8_t *p = h->i == EV_VOX ? &vsound()[VS_LEVEL] : &eng_jr.shape[h->i][SH_LEVEL];
        *p = (uint8_t)clamp_i(*p + amt, 0, 127);
        changed_jr();
        break;
    }
    case HK_THROW:                                /* (where it rests: FX held throws from here, and comes back here) */
        if (h->i == HK_WARP)
            ui.warp = ui.warp_base = fm_clampf(ui.warp + 6.0f * (float)e * (float)ui.mult, -127.0f, 127.0f);
        else
            ui.thr[h->i] = ui.thr_base[h->i] =
                fm_clampf(ui.thr[h->i] + 4.0f * (float)e * (float)ui.mult, h->i == 3 ? -127.0f : 0.0f, 127.0f);
        ui.thr_back = 0;
        break;
    case HK_FX: {
        const int mx = engine_fx_max(h->i);
        cfg.fx[h->i] = (uint8_t)clamp_i(cfg.fx[h->i] + (mx < 127 ? step : amt), 0, mx);
        engine_fx(h->i, cfg.fx[h->i]);
        changed();
        break;
    }
    case HK_TIDES:                               /* (all three reaches together, each from where it is) */
        for (i = 0; i < 3; i++) {
            static const uint8_t TD[3] = {TD_DRONE, TD_SPACE, TD_VOX};
            eng_jr.tide[TD[i]] = (uint8_t)clamp_i(eng_jr.tide[TD[i]] + amt, 0, 127);
        }
        changed_jr();
        break;
    case HK_SING: {
        const int s = eng_jr.vcur % JR_VSOUNDS, lv = clamp_i(JR_SING(&eng_jr, s) + step, 0, JR_SING_N - 1);
        eng_jr.sing[JR_SG_HOW][s] = (uint8_t)lv;
        changed_jr();
        put_s(put_s(put_s(t, jr_vsound_name(s)), " "), SING_N[lv]);
        say(t, 0);
        return;
    }
    case HK_BLOOM:
        eng_jr.bloom_auto = (uint8_t)clamp_i(eng_jr.bloom_auto + step, 0, JR_SING_N - 1);
        changed_jr();
        say(eng_jr.bloom_auto ? "BLOOM BY ITSELF, " : "BLOOM ", BLOOM_AUTO_N[eng_jr.bloom_auto]);
        return;
    case HK_SWELLS: {                             /* how many of the drone's voices come and go: the top ones first */
        const int n = clamp_i(popc5(eng_jr.dswell) + step, 0, ENG_DRONES);
        eng_jr.dswell = (uint8_t)((((1u << n) - 1u) << (ENG_DRONES - n)) & ((1u << ENG_DRONES) - 1u));
        changed_jr();
        put_s(put_i(t, n), n == 1 ? " DRONE VOICE COMES AND GOES" : " DRONE VOICES COME AND GO");
        say(t, 0);
        return;
    }
    default:                                      /* (TRAVELS) */
        eng_jr.travel = (uint8_t)clamp_i(eng_jr.travel + step, 0, JR_TRAVEL_N - 1);
        changed_jr();
        if (eng_jr.travel)
            put_s(put_i(put_s(t, "TRAVELS EVERY "), JR_TRAVEL_BARS[eng_jr.travel]), " BARS");
        else
            put_s(t, "TRAVELS BY HAND");
        say(t, 0);
        return;
    }
    hk_text(k, v);
    put_s(put_s(put_s(t, h->name), " "), v);
    say(t, 0);
}

/* ------------------------------------------------------- CONTROLLER (KNOBS) --- */
/* SYSTEM's KNOBS: CC ABSOLUTE or CC RELATIVE. On HOME (no hold, PLAY not held) the seven knobs are a MIDI
 * controller, each its own CC on the MIDI channel, whatever MIDI CC OUT says, and Penumbra's sound is left as it
 * is. ABSOLUTE: each keeps a value 0..127 (kept with the settings) and sends it; a DAW sending the CC back moves
 * the value too, so the two agree. RELATIVE: each turn sends only how far and which way (binary offset: 64 + n
 * clockwise, 64 - n back), so the DAW's own value moves from wherever it is, with no end on the FM-1's side.
 * Penumbra itself takes these CCs for nothing else. Every other page, and the holds, are Penumbra's as ever */
#define KN_ABS 1
#define KN_REL 2
enum { CT_K1, CT_K2, CT_K3, CT_K4, CT_SELECT, CT_ALGO, CT_PRESET, CT_N };
static const uint8_t CTL_CC[CT_N] = {74, 75, 76, 77, 78, 79, 80};
static const char *const CTL_N[CT_N] = {"KNOB 1", "KNOB 2", "KNOB 3", "KNOB 4", "SELECT", "ALGO", "PRESETS"};
/* a knob choosing, not setting an amount: what it turns now (the hold, the page) steps through settings. Its
 * detents settle harder (knob_take) */
static int ctl_on(void);
static int choosing(int role)
{
    const int lay = layer(), k = role - EN_K1;
    int max;
    if (ctl_on())
        return 0;                                 /* (KNOBS: CC, a DAW's) */
    if (role == EN_PRESET)
        return 1;                                 /* (scenes, the journeys list) */
    if (role == EN_ALGO) {
        if ((ui.btn >> B_PLAY & 1u) || lay == L_DRONE || lay == L_VSOUND || lay == L_BLOOM || lay == L_KICK)
            return 1;                             /* (the loop's speed; a hold's by itself, how it plays) */
        if (lay == L_THROW || lay == L_BEND || ui.view == V_SHAPE)
            return 0;                             /* (WARP, the pitch, a level) */
        return ui.view == V_HOME || (ui.view == V_LOOP && loop_layers());   /* (HOME's page, a layer's length; else the tempo) */
    }
    if (role == EN_SELECT)
        return lay != L_SOUND && ui.view != V_HOME;   /* (A to B, and MORPH: amounts; the rows, the pages) */
    switch (lay) {
    case L_DRONE: return k == DV_OCT;
    case L_BLOOM: return k == 2;                  /* (HEIGHT) */
    case L_KICK: return k == 3;                   /* (TUNE) */
    case L_VSOUND:
    case L_THROW:
    case L_BEND:
    case L_SOUND: return 0;
    default: break;
    }
    switch (ui.view) {
    case V_HOME: hk_get(k, &max); return max < 16;
    case V_SHAPE: return pg_steps(ui.vsel, k) > 0;
    case V_SCENE:
        return k == 0 || ui.srow == SF_KEY || ui.srow == SF_SCALE || ui.srow == SF_PEDAL || ui.srow == SF_VOICING ||
               ui.srow == SF_REG || ui.srow == SF_TRAVEL || ui.srow == SF_LAND;
    case V_FX: return engine_fx_max(fx_of(ui.fxrow, k)) <= 8;
    case V_LOOP: return !ui.lpage && k != 0;      /* (SOUND, OCTAVE, MUTE; LEVEL and page 2's: amounts) */
    case V_SCENES:
    case V_JOURNEY:
    case V_SYSTEM: return 1;
    default: return 0;
    }
}
static int ctl_on(void)
{
    return cfg.knobs && ui.view == V_HOME && layer() == L_PAGE && !(ui.btn >> B_PLAY & 1u);
}
static void ctl_turn(int c, int e)
{
    char t[40];
    const int v = clamp_i(cfg.ctl[c] + 2 * e * ui.mult, 0, 127);
    if (cfg.knobs == KN_REL) {                    /* how far and which way: a step a click, faster spun further */
        const int n = clamp_i((e < 0 ? -e : e) * ui.mult, 1, 63);
        ui.ctl_last[c] = (int8_t)(e > 0 ? n : -n);
        if (cfg.midi_ch)
            engine_midi_send(0xB0 | (cfg.midi_ch - 1), CTL_CC[c], e > 0 ? 64 + n : 64 - n);
        put_sgn(put_s(put_i(put_s(put_s(t, CTL_N[c]), "  CC "), CTL_CC[c]), "  "), ui.ctl_last[c]);
        say(t, cfg.midi_ch ? 0 : "  (MIDI CHANNEL OFF)");
        return;
    }
    if (v != cfg.ctl[c]) {
        cfg.ctl[c] = (uint8_t)v;
        changed();
        if (cfg.midi_ch)
            engine_midi_send(0xB0 | (cfg.midi_ch - 1), CTL_CC[c], v);
    }
    put_i(put_s(put_i(put_s(put_s(t, CTL_N[c]), "  CC "), CTL_CC[c]), "  "), v);
    say(t, cfg.midi_ch ? 0 : "  (MIDI CHANNEL OFF)");
}

static void home_page_turn(int e)                 /* ALGO on HOME: the next knob page (round and round) */
{
    char t[48], *q;
    int k;
    cfg.home_page = (uint8_t)wrap_i(cfg.home_page + (e > 0 ? 1 : -1), HP_N);
    changed();
    q = put_s(put_s(t, HP_NAME[cfg.home_page]), ":");
    for (k = 0; k < 4; k++)
        q = put_s(put_s(q, " "), HKNOB[cfg.home_page][k].name);
    say(t, 0);
}
static void midi_take(void)                       /* what MIDI brought, applied as the hands would */
{
    uint32_t pkt;
    int c, guard = 64;
    midi_applying = 1;
    while (guard-- && engine_midi_take(&pkt)) {
        int st = (int)(pkt >> 8) & 0xFF, d1 = (int)(pkt >> 16) & 0x7F, d2 = (int)(pkt >> 24) & 0x7F, ty = st & 0xF0;
        if (ty == 0x90 || ty == 0x80) {           /* (the engine sends only the next channel's) */
            int bk = d1 - MIDI_KEY0;
            if (bk >= 0 && bk < 11) {
                uint32_t bit = 1u << BLACK_KEY[bk];
                ui.midi_keys = ty == 0x90 && d2 ? ui.midi_keys | bit : ui.midi_keys & ~bit;
                if (ty == 0x90 && d2)
                    ui.bvel[bk] = (uint8_t)d2;    /* (the kick and BLOOM hit as hard as it played them) */
            }
        } else if (ty == 0xB0) {
            for (c = 0; c < NCC; c++)
                if (CCMAP[c].cc == d1) {
                    cc_set(c, d2);
                    ui.cc_sent[c] = (uint8_t)cc_get(c);
                }
            for (c = 0; c < CT_N; c++)            /* KNOBS: CC ABSOLUTE: the DAW's value back, so the knob goes on from
                                                   * there (its mouse, its automation) */
                if (CTL_CC[c] == d1 && cfg.knobs == KN_ABS && cfg.ctl[c] != d2) {
                    cfg.ctl[c] = (uint8_t)d2;
                    changed();
                }
        } else if (ty == 0xC0) {
            if (d1 < PC_PRESET && d1 < eng_jr.nscenes) {
                scene_go(d1);
            } else if ((d1 >= PC_PRESET && d1 < PC_PRESET + JR_PRESETS) ||
                       (d1 >= PC_USER && d1 < PC_USER + JR_USER && journey_slot_used(d1 - PC_USER))) {
                ui.jrow = (uint8_t)(d1 < PC_USER ? d1 - PC_PRESET : JR_PRESETS + d1 - PC_USER);
                journey_sel();
            }
        }
    }
    if (morph_cc >= 0) {                          /* MORPH's CC (3): the way there from where MORPH stands now */
        const jrun_t *r = engine_jr();
        const int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
        const float t = cc_signed(morph_cc) * (1.0f / 127.0f);
        const int d = round_i((t - cc_morph_now()) * (float)JR_MORPH_STEPS);
        if (n >= 2 && !r->travelling && d)
            engine_morph(d);
        morph_cc = -1;
        for (c = 0; c < NCC; c++)                 /* (where it lands, a frame on, is taken quietly: no echo) */
            if (CCMAP[c].kind == CK_MORPH)
                ui.cc_sent[c] = 0xFF;
    }
    midi_applying = 0;
}
static void midi_send_moves(void)                 /* the controls that moved since, out (a few a frame) */
{
    int c, n = 0;
    for (c = 0; c < NCC; c++) {
        int v = cc_get(c);
        if (v == ui.cc_sent[c])
            continue;
        if (ui.cc_sent[c] == 0xFF || !cfg.midi_ch || (cfg.midi_quiet & 2u)) {
            ui.cc_sent[c] = (uint8_t)v;           /* (the first look, or not sending: known, quietly) */
            continue;
        }
        if (n++ == CC_PER_FRAME)
            break;
        midi_ctl_send(0xB0, CCMAP[c].cc, v);
        ui.cc_sent[c] = (uint8_t)v;
    }
}
static void midi_keys_out(uint32_t hands)         /* the hands' black keys, out as notes on the next channel */
{
    uint32_t ch = hands ^ ui.hand_keys;
    int i;
    ui.hand_keys = hands;
    if (!ch || !cfg.midi_ch || (cfg.midi_quiet & 1u))
        return;
    for (i = 0; i < NKEYS; i++)
        if ((ch >> i & 1u) && KEY_BLACK[i] >= 0)
            engine_midi_send((hands >> i & 1u ? 0x90 : 0x80) | (cfg.midi_ch % 16), MIDI_KEY0 + KEY_BLACK[i],
                             hands >> i & 1u ? 110 : 0);
}

static void input(void)
{
    uint32_t b = plat_buttons(), hands = plat_keys(), k = hands | ui.midi_keys, now = plat_ms();
    uint32_t down = b & ~ui.btn, up = ui.btn & ~b, kd = k & ~ui.keys, ku = ui.keys & ~k;
    int i, e;
    midi_keys_out(hands);
    if (b || k || down || up)
        ui.touch_t = now;
    ui.btn = b;
    ui.keys = k;
    for (i = 0; i < NKEYS; i++) {
        int w = KEY_WHITE[i], bk = KEY_BLACK[i];
        if (kd >> i & 1u) {
            if (w >= 0) {
                ui.wheld |= (uint16_t)(1u << w);
                if (ui.pitch_kept) {              /* a kept bend: the next note eases it back */
                    ui.pitch_kept = 0;
                    ui.pitch_back = 1;
                }
                engine_white_key(w, 1, ui.oct);
                if (ui.stars < 8u)
                    ui.stars++;
            } else if (bk >= 0 && bk < ENG_DRONES) {
                ui.dheld |= (uint8_t)(1u << bk);  /* (held: it latches when let go, unless the knobs shaped it) */
                if (eng_jr.dswell >> bk & 1u)
                    engine_drone_key(bk);         /* a voice that comes and goes: played, now */
            } else if (bk == ENG_DRONES || bk == ENG_DRONES + 1) {   /* the next two: PULSE's kick and its bloom */
                const int midi = (ui.midi_keys >> i & 1u) && !(hands >> i & 1u);   /* (MIDI's: its velocity) */
                engine_pulse(bk - ENG_DRONES, midi && ui.bvel[bk] ? ui.bvel[bk] : 110);
                if (bk == ENG_DRONES + 1)
                    ui.bheld = 1;                 /* (held: the knobs shape it) */
                else
                    ui.kheld = 1;
            } else if (bk >= VS_KEY0 && bk < VS_KEY0 + JR_VSOUNDS) {  /* the last four: VOX's sounds */
                ui.vheld |= (uint8_t)(1u << (bk - VS_KEY0));
                vsound_pick(bk - VS_KEY0);
            }
        }
        if ((ku >> i & 1u) && w >= 0) {
            engine_white_key(w, 0, ui.oct);
            ui.wheld &= (uint16_t)~(1u << w);
            if (!ui.wheld && (ui.bend[0] != 0.0f || ui.bend[1] != 0.0f || ui.bend[2] != 0.0f || ui.bend[3] != 0.0f))
                ui.bend_back = 1;                 /* the note let go: its bends drift back */
            if (!ui.wheld && ui.pitch != 0.0f && !ui.pitch_kept)
                ui.pitch_back = 1;
        } else if ((ku >> i & 1u) && bk >= 0 && bk < ENG_DRONES) {
            if (!(ui.dturned >> bk & 1u) && !(eng_jr.dswell >> bk & 1u))
                engine_drone_key(bk);
            ui.dheld &= (uint8_t)~(1u << bk);
            ui.dturned &= (uint8_t)~(1u << bk);
        } else if ((ku >> i & 1u) && bk >= VS_KEY0 && bk < VS_KEY0 + JR_VSOUNDS) {
            ui.vheld &= (uint8_t)~(1u << (bk - VS_KEY0));
        } else if ((ku >> i & 1u) && bk == ENG_DRONES + 1) {
            ui.bheld = 0;
        } else if ((ku >> i & 1u) && bk == ENG_DRONES) {
            ui.kheld = 0;
        }
    }
    for (i = 0; i < NB; i++) {                    /* a button acts when let go; held, it says its job */
        uint32_t bit = 1u << i;
        if (down & bit) {
            const uint32_t both = 1u << B_REC | 1u << B_PLAY;
            ui.press_t[i] = now;
            ui.helped &= ~bit;
            ui.used &= ~bit;
            if ((i == B_REC || i == B_PLAY) && (b & both) == both) {   /* REC with PLAY: the loop gone */
                engine_looper(LOOPER_CLEAR);
                ui.used |= both;
                say("LOOP CLEARED", 0);
            }
            if ((i == B_OCTDN || i == B_OCTUP) && (b >> B_ENV & 1u))   /* ENV held: keep the sound as A, B */
                ab_keep(i == B_OCTUP);
        } else if ((b & bit) && !(ui.helped & bit) && !(ui.used & bit) && i != B_PLAY &&
                   now - ui.press_t[i] >= (i == B_FX || i == B_ENV ? HELP_HOLD_MS : HELP_MS)) {
            ui.helped |= bit;
            if (HELP[i])
                say(HELP[i], 0);
        }
        if (up & bit) {
            if (i == B_PLAY && !(ui.used & bit) && now - ui.press_t[i] >= HELP_MS) {
                engine_looper(LOOPER_UNDO);       /* PLAY held (and ALGO not turned): the last layer undone */
                say(engine_looper_state()->layers > 1 ? "LAYER UNDONE" : "LOOP CLEARED", 0);
            } else if (!(ui.helped & bit) && !(ui.used & bit)) {
                button(i);
            }
            if (i == B_FX && (ui.used & bit) && !ui.thr_kept)
                ui.thr_back = 1;                  /* FX let go: the throws drift back */
            ui.used &= ~bit;
        }
    }
    if ((e = plat_enc(EN_SELECT)) != 0 && (e = knob_take(EN_SELECT, e, now)) != 0) {
        ui.touch_t = now;
        if (ctl_on())
            ctl_turn(CT_SELECT, e);               /* KNOBS: CONTROLLER, on HOME */
        else if (layer() == L_SOUND)
            ab_turn(e);                           /* ENV held: A to B */
        else
            select_turn(e);
    }
    if ((e = plat_enc(EN_ALGO)) != 0 && (e = knob_take(EN_ALGO, e, now)) != 0) {           /* the tempo, wherever you are (SHAPE: the voice's level) */
        ui.touch_t = now;
        if (ctl_on()) {
            ctl_turn(CT_ALGO, e);
        } else if (ui.btn >> B_PLAY & 1u) {       /* PLAY held: the loop's speed */
            const looper_t *l = engine_looper_state();
            int s = clamp_i((int)l->speed + (e > 0 ? 1 : -1), LP_HALF, LP_DOUBLE);
            ui.used |= 1u << B_PLAY;
            if (l->state == LS_EMPTY || l->state == LS_REC) {
                warn("NO LOOP YET", 0);
            } else {
                engine_looper(e > 0 ? LOOPER_FASTER : LOOPER_SLOWER);
                say(s == LP_HALF ? "LOOP HALF SPEED" : s == LP_DOUBLE ? "LOOP DOUBLE SPEED" : "LOOP AS PLAYED", 0);
            }
        } else if (layer() == L_DRONE) {
            drone_mode(e);
        } else if (layer() == L_VSOUND) {
            vsing_knob(e);
        } else if (layer() == L_BLOOM) {
            bloom_auto_knob(e);
        } else if (layer() == L_KICK) {
            kick_auto_knob(e);
        } else if (layer() == L_THROW) {
            warp_knob(e);
        } else if (layer() == L_BEND) {
            pitch_knob(e);
        } else if (ui.view == V_SHAPE) {
            shape_turn(-1, e);
        } else if (ui.view == V_LOOP && loop_layers()) {
            loop_len_knob(e);
        } else if (ui.view == V_HOME) {
            home_page_turn(e);                    /* HOME: the knobs' next page (the tempo: ALGO on the other pages) */
        } else {
            int bpm = clamp_i(cfg.bpm_x10 / 10 + e * ui.mult, 20, 300);
            cfg.bpm_x10 = (uint16_t)(bpm * 10);
            settings_apply();
            changed();
            say_n("TEMPO ", bpm);
        }
    }
    if ((e = plat_enc(EN_PRESET)) != 0 && (e = knob_take(EN_PRESET, e, now)) != 0) {         /* the scenes (on JOURNEY: the list) */
        char v[24];
        ui.touch_t = now;
        if (ctl_on()) {
            ctl_turn(CT_PRESET, e);
        } else if (ui.view == V_JOURNEY) {
            ui.jrow = (uint8_t)clamp_i(ui.jrow + e, 0, JROWS - 1);
            jrow_name(ui.jrow, v);
            say(v, 0);
        } else if (ui.view == V_SOUNDS) {
            select_turn(e);
        } else {
            scene_step(e);
        }
    }
    for (i = EN_K1; i <= EN_K4; i++)
        if ((e = plat_enc(i)) != 0 && (e = knob_take(i, e, now)) != 0) {
            ui.touch_t = now;
            if (ctl_on()) {
                ctl_turn(CT_K1 + i - EN_K1, e);
                continue;
            }
            switch (layer()) {
            case L_DRONE: drone_knob(i - EN_K1, e); break;
            case L_VSOUND: vsound_knob(i - EN_K1, e); break;
            case L_BLOOM: bloom_knob(i - EN_K1, e); break;
            case L_KICK: kick_knob(i - EN_K1, e); break;
            case L_THROW: throw_knob(i - EN_K1, e); break;
            case L_BEND: bend_knob(i - EN_K1, e); break;
            default: knob_turn(i - EN_K1, e); break;
            }
        }
    if (ui.view != V_HOME && ui.view != V_BENCH && now - ui.touch_t >= IDLE_HOME_MS)
        set_view(V_HOME);
}

/* ================================================================== drawing === */
#define HDR_H 20
#define MAIN_Y 20
#define MAIN_H 138
#define KNOB_Y 158
#define KNOB_H 82

static uint32_t blit_hash[3];
static uint32_t cv_hash(void)
{
    uint32_t i, h = 2166136261u, n = cv_w * cv_h;
    for (i = 0; i < n; i++)
        h = (h ^ cv_px[i]) * 16777619u;
    return h ^ (cv_w << 16) ^ cv_h;
}
static void cv_commit(int region, uint32_t x, uint32_t y)
{
    uint32_t h = cv_hash();
    if (h != blit_hash[region]) {
        blit_hash[region] = h;
        cv_blit(x, y);
    }
}

/* the main area sends only the rectangle that changed: the panel has no tearing-effect line the
 * FM-1 can see, so a transfer the panel's refresh overtakes shows half old, half new. Rows and
 * 8-pixel column blocks are hashed against the last frame sent; the changed rectangle is packed to
 * the front of the canvas and sent as one transfer. blit_hash[region] == 0 (a reset) sends it all. */
#define MAIN_COLB (240 / 8)
static uint32_t main_rowh[MAIN_H], main_colh[MAIN_COLB];
static void cv_commit_rect(int region, uint32_t x, uint32_t y)
{
    uint32_t rowh[MAIN_H], colh[MAIN_COLB], r, c, r0 = MAIN_H, r1 = 0, c0 = MAIN_COLB, c1 = 0, w, h, k;
    for (c = 0; c < MAIN_COLB; c++)
        colh[c] = 2166136261u;
    for (r = 0; r < MAIN_H; r++) {
        const uint16_t *q = cv_px + r * 240u;
        uint32_t hr = 2166136261u;
        for (c = 0; c < MAIN_COLB; c++) {
            uint32_t hc = colh[c];
            for (k = 0; k < 8u; k++) {
                hr = (hr ^ q[k]) * 16777619u;
                hc = (hc ^ q[k]) * 16777619u;
            }
            colh[c] = hc;
            q += 8;
        }
        rowh[r] = hr;
    }
    if (!blit_hash[region]) {
        r0 = c0 = 0;
        r1 = MAIN_H - 1;
        c1 = MAIN_COLB - 1;
    } else {
        for (r = 0; r < MAIN_H; r++)
            if (rowh[r] != main_rowh[r]) {
                if (r0 == MAIN_H)
                    r0 = r;
                r1 = r;
            }
        for (c = 0; c < MAIN_COLB; c++)
            if (colh[c] != main_colh[c]) {
                if (c0 == MAIN_COLB)
                    c0 = c;
                c1 = c;
            }
        if (r0 == MAIN_H || c0 == MAIN_COLB)
            return;
    }
    blit_hash[region] = 1;
    for (r = 0; r < MAIN_H; r++)
        main_rowh[r] = rowh[r];
    for (c = 0; c < MAIN_COLB; c++)
        main_colh[c] = colh[c];
    w = (c1 - c0 + 1u) * 8u;
    h = r1 - r0 + 1u;
    for (r = 0; r < h; r++) {                         /* pack: the destination never passes the source */
        const uint16_t *src = cv_px + (r0 + r) * 240u + c0 * 8u;
        uint16_t *dst = cv_px + r * w;
        for (k = 0; k < w; k++)
            dst[k] = src[k];
    }
    lcd_blit(x + c0 * 8u, y + r0, w, h, cv_px);
}

static uint16_t blend(uint16_t a, uint16_t b, int t)  /* a..b, t of 16 */
{
    int r = ((a >> 11) * (16 - t) + (b >> 11) * t) >> 4, g = (((a >> 5) & 63) * (16 - t) + ((b >> 5) & 63) * t) >> 4,
        bl = ((a & 31) * (16 - t) + (b & 31) * t) >> 4;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}
static uint16_t dim(uint16_t c, int t) { return blend(C_BG, c, t); }   /* (toward the night, not black) */
#define C_RED RGB(255, 90, 80)

/* a font's capital line, measured once from 'H', so text centres on what the eye sees */
typedef struct { const felucca_font_t *f; int8_t top, bot; } capm_t;
static capm_t capm[6];
static const capm_t *caps(const felucca_font_t *f)
{
    int i;
    for (i = 0; i < 6 && capm[i].f; i++)
        if (capm[i].f == f)
            return &capm[i];
    if (i == 6)
        i = 5;
    {
        uint32_t gi = ((uint32_t)'H' <= f->last ? 'H' : '0') - f->first, w = f->bw[gi], bpr = (w + 1u) / 2u, x, y;
        const uint8_t *gd = f->data + f->off[gi];
        int top = -1, bot = 0;
        for (y = 0; y < f->h; y++)
            for (x = 0; x < w; x++) {
                uint32_t a = gd[y * bpr + x / 2u];
                a = (x & 1u) ? (a & 15u) : (a >> 4);
                if (a >= 8u) {
                    if (top < 0)
                        top = (int)y;
                    bot = (int)y;
                }
            }
        capm[i].f = f;
        capm[i].top = (int8_t)(top < 0 ? 0 : top);
        capm[i].bot = (int8_t)bot;
    }
    return &capm[i];
}
static int32_t vc(const felucca_font_t *f, int32_t y0, int32_t h)   /* f's capitals centred in [y0, y0 + h) */
{
    const capm_t *m = caps(f);
    return y0 + (h - (m->bot - m->top + 1) + 1) / 2 - m->top;
}
static void text_c(int32_t cx, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)
{
    cv_text(cx - text_w(f, s) / 2, y, f, s, c);
}
static void text_r(int32_t rx, int32_t y, const felucca_font_t *f, const char *s, uint16_t c)
{
    cv_text(rx - text_w(f, s), y, f, s, c);
}

/* ---- anti-aliased shapes. Coverage is 0..16; a pixel is blended over what is there. ---- */
static void px_blend(int32_t x, int32_t y, uint16_t c, uint32_t a)
{
    uint16_t *q;
    uint32_t bg;
    y += cv_oy;
    if ((uint32_t)x >= cv_w || y < cv_y0 || y >= cv_y1 || !a)
        return;
    q = &cv_px[(uint32_t)y * cv_w + (uint32_t)x];
    if (a >= 16u) {
        *q = swap16(c);
        return;
    }
    bg = swap16(*q);
    *q = swap16((uint32_t)(((((c >> 11) * a + (bg >> 11) * (16u - a)) >> 4) << 11) |
                           (((((c >> 5) & 63u) * a + ((bg >> 5) & 63u) * (16u - a)) >> 4) << 5) |
                           (((c & 31u) * a + (bg & 31u) * (16u - a)) >> 4)));
}
static void disc(float cx, float cy, float r, uint16_t c)
{
    int32_t x0 = (int32_t)fm_floorf(cx - r - 1.0f), x1 = (int32_t)(cx + r + 1.0f);
    int32_t y0 = (int32_t)fm_floorf(cy - r - 1.0f), y1 = (int32_t)(cy + r + 1.0f), x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, d = fm_sqrtf(dx * dx + dy * dy);
            float a = fm_clampf(r - d + 0.5f, 0.0f, 1.0f);
            px_blend(x, y, c, (uint32_t)(a * 16.0f + 0.5f));
        }
}
static void dot(int32_t x, int32_t y, int32_t r, uint16_t c) { disc((float)x + 0.5f, (float)y + 0.5f, (float)r + 0.3f, c); }

/* ---- the horizon: behind every page but HOME, an eclipsed moon rising from the bottom-right corner, its
 * corona in the page's colour and breathing with the tide, under a sky of stars, some twinkling. The
 * corona is a table by squared distance (no square roots per pixel), rebuilt only when its brightness
 * moves a step; the stars move on a slow tick, so the screen changes a few times a second at most. ---- */
#define HZ_CX 250                                  /* the moon's centre and radius, on the screen */
#define HZ_CY 300
#define HZ_R 175
#define HZ_REACH 60                                /* the corona's reach past the rim */
#define HZ_D2_LO ((HZ_R - 2) * (HZ_R - 2))
#define HZ_D2_HI ((HZ_R + HZ_REACH) * (HZ_R + HZ_REACH))
#define HZ_SH 6
#define HZ_N (((HZ_D2_HI - HZ_D2_LO) >> HZ_SH) + 1)
#define HZ_LEVELS 24                               /* the breath's steps */
#define HZ_NSTAR 56
#define HZ_TICK_MS 400u                            /* (a still page: a few transfers a second, fewer than HOME's) */
static const uint16_t HZ_FACE = RGB(2, 2, 6);
static uint16_t hz_lut[2][HZ_N];                   /* the main area's, the knob strip's (dimmer) */
static uint16_t hz_col;
static int hz_level = -1;
static struct { uint8_t x, y, lvl, tw, rate, ph, warm; } hz_star[HZ_NSTAR];

static uint16_t page_col(void)                     /* each page's own colour: its corona and its selection */
{
    switch (ui.view) {
    case V_SCENE:
    case V_SCENES: return RGB(120, 170, 255);
    case V_FX: return RGB(63, 193, 201);
    case V_JOURNEY: return RGB(169, 139, 255);
    case V_SOUNDS: return RGB(230, 120, 190);
    case V_LOOP: return RGB(120, 210, 140);
    case V_SYSTEM:
    case V_BENCH: return RGB(140, 152, 200);
    default: return C_AMB;
    }
}

static void hz_build(uint16_t col, int level)
{
    const float b = 0.6f + (float)level * (0.55f / (float)(HZ_LEVELS - 1));   /* the breath */
    int i, k;
    for (i = 0; i < HZ_N; i++) {
        const float d = fm_sqrtf((float)(HZ_D2_LO + (i << HZ_SH))) - (float)HZ_R;   /* past the rim, pixels */
        float a;
        if (d < -1.0f)
            a = -1.0f;                             /* (the face) */
        else if (d < 1.0f)
            a = 0.62f + 0.3f * b;                  /* the rim */
        else if (d < 14.0f)
            a = (0.55f + (0.18f - 0.55f) * (d / 14.0f)) * b;
        else
            a = 0.18f * b * (1.0f - (d - 14.0f) / (float)(HZ_REACH - 14));
        for (k = 0; k < 2; k++) {
            const float s = k ? 0.45f : 1.0f;     /* (the knob strip, under its words: dimmer) */
            hz_lut[k][i] = a < 0.0f ? HZ_FACE : mix565(C_BG, col, (uint32_t)(fm_clampf(a * s, 0.0f, 1.0f) * 255.0f));
        }
    }
    hz_col = col;
    hz_level = level;
}

static void hz_paint(int y0, int h, int strip)     /* the canvas (240 wide) is screen rows y0 .. y0 + h */
{
    const uint16_t col = page_col();
    const uint32_t now = plat_ms() / HZ_TICK_MS * HZ_TICK_MS;
    const float tide = engine_tide();
    int level = (int)((tide + 1.0f) * 0.5f * (float)(HZ_LEVELS - 1) + 0.5f), y, x, k;
    level = level < 0 ? 0 : level >= HZ_LEVELS ? HZ_LEVELS - 1 : level;
    if (!hz_star[0].lvl) {                         /* the sky: the same on every page */
        uint32_t s = 0x9E3779B9u;
        for (k = 0; k < HZ_NSTAR; k++) {
            s ^= s << 13, s ^= s >> 17, s ^= s << 5;
            hz_star[k].x = (uint8_t)(s % 240u);
            hz_star[k].y = (uint8_t)(HDR_H + (s >> 8) % (240u - HDR_H));
            hz_star[k].lvl = (uint8_t)(3 + (s >> 16) % 6u);   /* of 16 */
            hz_star[k].tw = ((s >> 20) & 3u) == 0u;
            hz_star[k].rate = (uint8_t)(1 + (s >> 22) % 4u);
            hz_star[k].ph = (uint8_t)(s >> 24);
            hz_star[k].warm = (uint8_t)((s >> 12) % 9u);
            if ((s >> 27) == 0u)
                hz_star[k].lvl = 14;               /* (a few bright ones) */
        }
    }
    if (col != hz_col || level != hz_level)
        hz_build(col, level);
    for (y = 0; y < h && y < (int)cv_h; y++) {
        const int32_t dy = y0 + y - HZ_CY, dy2 = dy * dy;
        uint16_t *q = cv_px + (uint32_t)y * cv_w;
        int32_t dxe = 239 - HZ_CX;
        if (dxe * dxe + dy2 >= HZ_D2_HI)
            continue;                              /* (the corona does not reach this row) */
        for (x = 0; x < 240; x++) {
            const int32_t dx = x - HZ_CX, d2 = dx * dx + dy2;
            if (d2 >= HZ_D2_HI)
                continue;
            q[x] = swap16(d2 < HZ_D2_LO ? HZ_FACE : hz_lut[strip][(d2 - HZ_D2_LO) >> HZ_SH]);
        }
    }
    for (k = 0; k < HZ_NSTAR; k++) {
        const int sy = hz_star[k].y - y0, sx = hz_star[k].x, dx = sx - HZ_CX, dy = hz_star[k].y - HZ_CY;
        int lvl = hz_star[k].lvl;
        uint16_t c;
        if (sy < 0 || sy >= h || dx * dx + dy * dy < HZ_D2_LO)
            continue;                              /* (not in this band, or behind the moon) */
        if (hz_star[k].tw) {                       /* twinkling: slowly, each its own rate */
            const float t = (float)now * 0.00009f * (float)hz_star[k].rate + (float)hz_star[k].ph * (1.0f / 256.0f);
            lvl = (int)((float)lvl * (0.3f + 0.7f * (0.5f + 0.5f * fm_sin_turns(t))) + 0.5f);
        }
        if (strip)
            lvl = lvl * 2 / 3;
        c = hz_star[k].warm == 0u ? RGB(255, 214, 170) : hz_star[k].warm == 1u ? RGB(170, 200, 255) : RGB(220, 222, 255);
        px_blend(sx, sy, c, (uint32_t)lvl);
        if (hz_star[k].lvl >= 14 && !strip) {      /* (a bright one: a little cross) */
            px_blend(sx - 1, sy, c, (uint32_t)lvl / 4u);
            px_blend(sx + 1, sy, c, (uint32_t)lvl / 4u);
            px_blend(sx, sy - 1, c, (uint32_t)lvl / 4u);
            px_blend(sx, sy + 1, c, (uint32_t)lvl / 4u);
        }
    }
}

static void sel_band(int32_t y, int32_t h)         /* the row selected: tinted in the page's colour, the sky through it */
{
    const uint16_t c = page_col();
    int32_t yy, x;
    for (yy = y; yy < y + h; yy++)
        for (x = 0; x < 240; x++)
            px_blend(x, yy, c, x < 3 ? 16u : 4u);
}


/* atan2 in turns, 0..1 from +x going clockwise on screen (y down) */
static float turns(float y, float x)
{
    float ax = fm_fabsf(x), ay = fm_fabsf(y), a = ax < ay ? ax / (ay + 1e-9f) : ay / (ax + 1e-9f), s = a * a, r;
    r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;   /* atan on [0, 1] */
    if (ay > ax)
        r = 1.57079637f - r;
    if (x < 0.0f)
        r = FM_PI - r;
    if (y < 0.0f)
        r = FM_TWO_PI - r;
    return r * (1.0f / FM_TWO_PI);
}

/* ------------------------------------------------------------------ header --- */
static void header_logo(uint16_t c)               /* the mark, small, at the header's left: on every page */
{
    int x, y;
    for (y = 0; y < LOGO_T_H; y++)
        for (x = 0; x < LOGO_T_W; x++) {
            uint32_t a = LOGO_T_PX[y * ((LOGO_T_W + 1) / 2) + x / 2];
            a = (x & 1) ? (a & 15u) : (a >> 4);
            if (a)
                px_blend(3 + x, 1 + y, c, a + (a == 15u));
        }
}
static void draw_header(void)
{
    char b[16];
    cv_begin(240, HDR_H, C_BG);
    cv_rect(0, HDR_H - 1, 240, 1, C_LINE);
    if (ui.msg_until && (int32_t)(ui.msg_until - plat_ms()) > 0) {   /* what was just done */
        cv_rect(0, 0, 240, HDR_H - 1, dim(C_AMB, 4));
        cv_rect(0, HDR_H - 1, 240, 1, C_AMB);
        header_logo(C_WHITE);
        text_c(122, vc(&FONT_B, 0, HDR_H - 1), &FONT_B, ui.msg, C_WHITE);
        cv_commit(0, 0, 0);
        return;
    }
    ui.msg_until = 0;
    header_logo(RGB(226, 224, 236));              /* (in moonlight, as on HOME) */
    cv_text(8 + LOGO_T_W, vc(&FONT_B, 1, 17), &FONT_B, ui.view == V_HOME ? eng_jr.name : VIEW_N[ui.view], C_HI);
    if (ui.dirty)
        dot(132, 9, 2, C_AMB);                    /* not saved yet */
    {   /* following an external clock, the measured tempo wanders a little: the display averages it
         * over about a second, and moves only when that is half a BPM away */
        static float avg;
        static int shown;
        float t = tclock_tempo(&eng_clock);
        if (!eng_clock.ext || avg < 1.0f)
            avg = t;
        avg += (t - avg) * 0.03f;
        if (!eng_clock.ext || fm_fabsf(avg - (float)shown) > 0.6f)
            shown = (int)(avg + 0.5f);
        put_i(b, shown);
    }
    if (eng_clock.ext)
        cv_text(150, vc(&FONT_XS, 1, 17), &FONT_XS, "EXT", C_AMB);
    text_r(212, vc(&FONT_S, 1, 17), &FONT_S, b, eng_clock.ext ? C_AMB : C_HI);
    if (eng_clock.playing) {                      /* the play mark, bright on the beat */
        int i;
        uint16_t c = (eng_steps & 3u) == 1u ? C_WHITE : C_HI;
        for (i = 0; i < 9; i++)
            cv_rect(220 + i / 2, 5 + i / 2, 1, 10 - (i / 2) * 2, c);
    }
    cv_commit(0, 0, 0);
}

/* -------------------------------------------------------- HOME: the corona --- */
#define EC_CX 120
#define EC_CY 56
#define EC_RS 36                                   /* the moon's rim */
#define EC_CW 14                                   /* the corona's reach past it */
#define EC_NSTAR 14
#define EC_DONE 0xFFu                              /* a star's echoes all heard */
static struct { int16_t x, y; uint8_t life, pan, echo; uint32_t t0; } ec_star[EC_NSTAR];
static uint8_t ec_star_w;
static float ec_lvl, ec_flare, ec_ph;
static uint32_t ec_rng = 0x2545F491u, ec_last_step, ec_last_kick;
static uint32_t ec_rand(void)
{
    ec_rng ^= ec_rng << 13;
    ec_rng ^= ec_rng >> 17;
    ec_rng ^= ec_rng << 5;
    return ec_rng;
}
static void ec_star_new(void)                     /* a VOX note: a star comes out, on VOX's side of the field */
{
    float pan = engine_pan_now(EV_VOX), side = (pan - 64.0f) * (1.0f / 64.0f);
    float a = (float)(ec_rand() & 1023u) * (FM_TWO_PI / 1024.0f);
    float r = (float)(EC_RS + EC_CW + 4) + (float)(ec_rand() % 40u);
    int x, y;
    if (fm_cosf(a) * side < 0.0f && (float)(ec_rand() & 63u) < fm_fabsf(side) * 64.0f)
        a = FM_PI - a;                            /* (panned: mostly its side, as far as it is panned) */
    x = EC_CX + (int)(fm_cosf(a) * r * 1.6f + side * 24.0f);
    y = EC_CY + (int)(fm_sinf(a) * r * 0.62f);
    ec_star[ec_star_w].x = (int16_t)(x < 6 ? 6 : x > 234 ? 234 : x);
    ec_star[ec_star_w].y = (int16_t)(y < 6 ? 6 : y > 100 ? 100 : y);
    ec_star[ec_star_w].life = 255;
    ec_star[ec_star_w].pan = (uint8_t)pan;
    ec_star[ec_star_w].echo = 0;
    ec_star[ec_star_w].t0 = plat_ms();
    ec_star_w = (uint8_t)((ec_star_w + 1) % EC_NSTAR);
}

static void ec_stars(void)                        /* the notes' stars: fading, swaying with VOX, echoing */
{
    float gain, pan = engine_pan_now(EV_VOX), ms;
    int ping, k;
    uint32_t now = plat_ms();
    ms = engine_echo(&gain, &ping);
    for (k = 0; k < EC_NSTAR; k++) {
        int x;
        if (ec_star[k].echo != EC_DONE) {         /* each echo lights it again, fainter */
            if (ms < 20.0f || gain < 0.05f || ec_star[k].echo >= 8u)
                ec_star[k].echo = EC_DONE;
            else if ((float)(now - ec_star[k].t0) >= (float)(ec_star[k].echo + 1u) * ms) {
                float g = 1.0f;
                int n;
                ec_star[k].echo++;
                for (n = 0; n < ec_star[k].echo; n++)
                    g *= gain;
                if (g < 0.04f)
                    ec_star[k].echo = EC_DONE;
                else
                    ec_star[k].life = (uint8_t)fm_maxf((float)ec_star[k].life, 255.0f * fm_sqrtf(g));
            }
        }
        if (!ec_star[k].life)
            continue;
        x = ec_star[k].x + (int)((pan - (float)ec_star[k].pan) * 0.6f);   /* the tide's sway takes it along */
        if (ping && ec_star[k].echo != EC_DONE && (ec_star[k].echo & 1u))
            x = 240 - x;                          /* (ping-pong: the echo on the other side) */
        x = x < 4 ? 4 : x > 236 ? 236 : x;
        dot(x, ec_star[k].y, ec_star[k].life > 160 ? 2 : 1, blend(C_BG, RGB(130, 176, 255), ec_star[k].life >> 4));
        ec_star[k].life = (uint8_t)(ec_star[k].life > 5 ? ec_star[k].life - 5 : 0);
    }
}

static float ec_phase(int *dir)                   /* travelling or MORPHing: how far the moon is off the sun (0..1) */
{
    const jrun_t *r = engine_jr();
    const int n = eng_jr.nscenes ? eng_jr.nscenes : 1;
    float t = 0.0f;
    *dir = -1;                                    /* (to the next scene: the moon goes left; to the one before, right) */
    if (r->travelling) {
        t = r->xf;
        *dir = r->dest == jr_next_playing(&eng_jr, r->from, 1) ? -1 : 1;   /* (skipped scenes passed by) */
        (void)n;
    } else if (r->mamt > 0.0f) {
        t = r->mamt;
        *dir = r->mdir > 0 ? -1 : 1;
    }
    return 0.5f - 0.5f * fm_cosf(FM_TWO_PI * fm_clampf(t, 0.0f, 1.0f));   /* off most at the middle, where the key turns */
}

static void loop_layer_info(int y, int *notes, int *hits, int *snd);   /* (LOOP's, below) */
static void ec_orbit(void)                        /* the looper: a satellite round the corona, once a loop */
{
    const looper_t *l = engine_looper_state();
    const float RX = 70.0f, RY = 45.0f, LAP = 64.0f * (float)LP_TPS;   /* (recording the first: a lap is 4 bars) */
    const int rec = l->state == LS_REC || l->state == LS_DUB;
    const uint16_t c = rec ? ((ui.frame >> 4) & 1u ? C_RED : dim(C_RED, 8)) : l->state == LS_PLAY ? C_AMB : C_DIM;
    float t, lap;
    int i;
    if (l->state == LS_EMPTY)
        return;
    lap = l->len ? (float)l->len : LAP;
    t = (float)(l->len ? l->pos % l->len : l->pos % (uint32_t)LAP) / lap;
    for (i = 0; i < 48; i++) {                    /* the orbit, fainter outside the corona; brighter for each layer */
        float a = (float)i * (1.0f / 48.0f), ox = fm_sin_turns(a) * RX, oy = -fm_sin_turns(a + 0.25f) * RY;
        if (ox * ox + oy * oy > (float)((EC_RS + EC_CW) * (EC_RS + EC_CW)))
            cv_pset(EC_CX + (int)ox, EC_CY + (int)oy, blend(C_BG, C_GRAY, 6 + (l->layers > 8 ? 8 : l->layers) / 2));
    }
    if (rec) {   /* recording: a red trail behind it */
        for (i = 20; i >= 1; i--) {
            float a = t - (float)i * 0.012f;
            if (l->state == LS_REC && a < 0.0f && !l->len)
                continue;                         /* (the first recording: from where it began) */
            disc((float)EC_CX + fm_sin_turns(a) * RX, (float)EC_CY - fm_sin_turns(a + 0.25f) * RY, 1.2f,
                 blend(C_BG, C_RED, 12 - i / 2));
        }
    }
    if (l->state != LS_REC) {   /* a bead for each layer, on the orbit's lower arc at its place in the field (left
                                 * to right, drifting as it drifts), in its sound's colour, lit while it sounds */
        static const uint16_t SND_C[JR_VSOUNDS] = {RGB(214, 226, 246), C_AMB, RGB(140, 186, 255), RGB(214, 112, 86)};
        const int n = l->layers > LP_LAYERS ? LP_LAYERS : l->layers;
        for (i = 0; i < n; i++) {
            int notes, hits, snd, on = 0, k;
            float a;
            uint16_t col;
            loop_layer_info(i, &notes, &hits, &snd);
            if (l->lay[i].snd)
                snd = l->lay[i].snd - 1;
            for (k = 0; k < 8; k++)
                on |= l->sounding[i][k] != 0;
            col = snd >= 0 ? SND_C[snd % JR_VSOUNDS] : snd == -2 ? SND_C[eng_jr.vcur % JR_VSOUNDS] : C_GRAY;
            a = 0.5f - (engine_layer_place(i) - 64.0f) * (0.25f / 64.0f) + ((float)i - (float)(n - 1) * 0.5f) * 0.02f;
            if (l->lay[i].mute) {
                disc((float)EC_CX + fm_sin_turns(a) * RX, (float)EC_CY - fm_sin_turns(a + 0.25f) * RY, 1.4f, dim(col, 4));
                continue;
            }
            if (on)
                disc((float)EC_CX + fm_sin_turns(a) * RX, (float)EC_CY - fm_sin_turns(a + 0.25f) * RY, 4.6f, blend(C_BG, col, 5));
            disc((float)EC_CX + fm_sin_turns(a) * RX, (float)EC_CY - fm_sin_turns(a + 0.25f) * RY, on ? 2.6f : 2.0f,
                 on ? col : dim(col, 11));
        }
    }
    {   /* the satellite, in its own glow */
        const float sx = (float)EC_CX + fm_sin_turns(t) * RX, sy = (float)EC_CY - fm_sin_turns(t + 0.25f) * RY;
        disc(sx, sy, 5.0f, blend(C_BG, c, 4));
        disc(sx, sy, 2.6f, c);
    }
}

static void draw_corona(void)
{
    const uint16_t SUN = RGB(255, 244, 222), PALE = RGB(255, 222, 170), CORONA = C_AMB;
    const uint16_t FACE = RGB(12, 13, 24), MOON = RGB(226, 224, 236), bg = C_BG;
    const int R2 = EC_RS + EC_CW;
    float lvl = fm_minf((float)eng_level * (2.5f / 32768.0f), 1.0f), amp, rot, breath, mx;
    int x, y, k, dir;
    eng_level = (uint16_t)(eng_level - (eng_level >> 3));   /* the meter falls (~300 ms) */
    ec_lvl += (lvl - ec_lvl) * (lvl > ec_lvl ? 0.5f : 0.12f);   /* up fast, down slowly: a pulse */
    if (eng_kicks != ec_last_kick) {              /* each kick flares it */
        ec_last_kick = eng_kicks;
        ec_flare = 1.0f;
    } else if (eng_steps != ec_last_step) {       /* else the clock's beats, softly */
        ec_last_step = eng_steps;
        if (eng_steps && ((eng_steps - 1u) & 3u) == 0u)
            ec_flare = fm_maxf(ec_flare, 0.35f);
    }
    ec_flare *= 0.9f;
    breath = 0.5f + 0.5f * fm_sin_turns((float)(ui.frame & 255u) * (1.0f / 256.0f));   /* (quiet: it breathes) */
    amp = 0.22f + 0.08f * breath + 0.7f * ec_lvl + 0.35f * ec_flare;
    rot = (float)(ui.frame & 4095u) * (1.0f / 4096.0f);
    ec_ph += (ec_phase(&dir) - ec_ph) * 0.25f;   /* (eased: a jump in the journey slides, too) */
    if (ec_ph < 0.004f)
        ec_ph = 0.0f;
    mx = (float)EC_CX + (float)dir * ec_ph * (float)EC_RS * 1.15f;
    for (k = 0; k < 40; k++) {                    /* the sky: fixed stars, each twinkling its own way */
        uint32_t h = (uint32_t)k * 2654435761u;
        int sx = (int)(h % 236u) + 2, sy = (int)((h >> 12) % 98u) + 4;
        int tw8 = (int)(((h >> 20) + ui.frame / 6u) & 15u);
        cv_pset(sx, sy, blend(bg, C_GRAY, tw8 < 3 ? 12 : 5));
    }
    ec_stars();
    if (ec_ph > 0.0f) {   /* travelling: the moon slides off the sun and back; the corona fades in its light */
        const float cf = fm_clampf(1.0f - ec_ph * 3.0f, 0.0f, 1.0f), glare = fm_sqrtf(ec_ph);
        const float rm = (float)EC_RS - 1.5f, rin = (rm - 0.5f) * (rm - 0.5f), rout = (rm + 0.5f) * (rm + 0.5f);
        const int x0 = (int)fm_minf((float)(EC_CX - R2), mx - (float)EC_RS) - 1;
        const int x1 = (int)fm_maxf((float)(EC_CX + R2), mx + (float)EC_RS) + 1;
        for (y = EC_CY - R2; y <= EC_CY + R2; y++)
            for (x = x0 < 0 ? 0 : x0; x <= (x1 > 239 ? 239 : x1); x++) {
                float dx = (float)x + 0.5f - (float)EC_CX, dy = (float)y + 0.5f - (float)EC_CY, d2 = dx * dx + dy * dy;
                float mdx = (float)x + 0.5f - mx, dm2 = mdx * mdx + dy * dy, d, a, m;
                uint16_t col;
                /* how much of the pixel the moon covers (a root only on its edge) */
                m = dm2 <= rin ? 1.0f : dm2 >= rout ? 0.0f : fm_clampf(rm - fm_sqrtf(dm2) + 0.5f, 0.0f, 1.0f);
                if (m >= 1.0f) {
                    cv_pset(x, y, FACE);
                    continue;
                }
                if (d2 >= (float)(R2 * R2)) {
                    if (m > 0.0f)
                        px_blend(x, y, FACE, (uint32_t)(m * 16.0f + 0.5f));
                    continue;
                }
                d = fm_sqrtf(d2);
                if (d < (float)EC_RS) {           /* the sun itself, a little darker at its limb */
                    float s = d * (1.0f / (float)EC_RS);
                    col = blend(PALE, SUN, (int)(16.0f * (1.0f - s * s * s)));
                } else {                          /* the corona, fading; the glare of the sun coming out */
                    float w = 1.0f - (d - (float)EC_RS) / (float)EC_CW;
                    float ray = 0.72f + 0.28f * fm_sin_turns(turns(dy, dx) * 7.0f + rot) * (0.4f + ec_lvl);
                    a = fm_clampf(fm_maxf(w * w * amp * ray * 1.3f * cf, w * w * w * glare * 0.9f), 0.0f, 1.0f);
                    if (a < 0.03f && m <= 0.0f)
                        continue;
                    col = blend(bg, blend(CORONA, PALE, (int)(w * w * w * 16.0f)), (int)(a * 16.0f + 0.5f));
                }
                cv_pset(x, y, m > 0.0f ? blend(col, FACE, (int)(m * 16.0f + 0.5f)) : col);
            }
        {   /* the diamond ring: the first and last light, a bead on the rim where the sun comes out */
            const float g = fm_clampf(ec_ph * 33.0f, 0.0f, 1.0f) * fm_clampf((0.22f - ec_ph) * 7.0f, 0.0f, 1.0f);
            if (g > 0.02f) {
                const float gx = (float)EC_CX - (float)dir * (float)EC_RS;
                disc(gx, (float)EC_CY + 0.5f, 2.0f + 5.0f * g, blend(bg, PALE, (int)(g * 9.0f)));
                disc(gx, (float)EC_CY + 0.5f, 1.0f + 2.0f * g, blend(bg, SUN, (int)(g * 16.0f)));
            }
        }
    } else
    /* the corona: a bright rim, glowing out into the dark in slowly turning rays; inside, the face */
    for (y = EC_CY - R2; y <= EC_CY + R2; y++)
        for (x = EC_CX - R2; x <= EC_CX + R2; x++) {
            float dx = (float)x + 0.5f - (float)EC_CX, dy = (float)y + 0.5f - (float)EC_CY, d2 = dx * dx + dy * dy, d, a;
            uint16_t col;
            if (d2 < (float)((EC_RS - 3) * (EC_RS - 3))) {
                cv_pset(x, y, FACE);
                continue;
            }
            if (d2 >= (float)(R2 * R2))
                continue;
            d = fm_sqrtf(d2);
            if (d < (float)EC_RS) {               /* the rim's inner edge, sharp, into the face */
                a = fm_clampf(1.0f - ((float)EC_RS - d) * 0.45f, 0.0f, 1.0f) * fm_minf(1.0f, 0.55f + amp);
                col = blend(FACE, blend(PALE, SUN, (int)(a * 16.0f)), (int)(a * 16.0f + 0.5f));
            } else {
                float w = 1.0f - (d - (float)EC_RS) / (float)EC_CW;
                float ray = 0.72f + 0.28f * fm_sin_turns(turns(dy, dx) * 7.0f + rot) * (0.4f + ec_lvl);
                a = fm_clampf(w * w * amp * ray * 1.3f, 0.0f, 1.0f);
                if (a < 0.03f)
                    continue;
                col = blend(bg, blend(CORONA, PALE, (int)(w * w * w * 16.0f)), (int)(a * 16.0f + 0.5f));
            }
            cv_pset(x, y, col);
        }
    {   /* the mark, in moonlight */
        const int ox = (int)(mx + 0.5f) - LOGO_S_W / 2, oy = EC_CY - LOGO_S_H / 2 + 1;
        for (y = 0; y < LOGO_S_H; y++)
            for (x = 0; x < LOGO_S_W; x++) {
                uint32_t a = LOGO_S_PX[y * ((LOGO_S_W + 1) / 2) + x / 2];
                a = (x & 1) ? (a & 15u) : (a >> 4);
                if (a)
                    px_blend(ox + x, oy + y, MOON, a + (a == 15u));
            }
    }
    {   /* the drones: a bead each on the rim, from the top, clockwise. They slide round the rim toward the
         * side DRONE is panned to (its sway in it), and the tide lifts them off the rim and lets them back */
        const float side = fm_clampf((engine_pan_now(EV_DRONE) - 64.0f) * (1.0f / 64.0f), -1.0f, 1.0f) * 0.85f;
        const float tide = engine_tide() * (1.5f + 5.0f * (float)eng_jr.tide[TD_DRONE] * (1.0f / 127.0f));
        for (k = 0; k < ENG_DRONES; k++) {
            float a = ((float)k / (float)ENG_DRONES - 0.25f) * FM_TWO_PI, rr, bx, by;
            float lv = engine_drone_level(k);     /* lit as loud as it is: it rises in and falls away */
            a -= side * fm_sinf(a);               /* (toward angle 0, the right, as far as it is panned; or the left) */
            rr = (float)EC_RS + 10.0f + tide + 2.0f * lv;   /* (out in the corona, clear of the rim) */
            bx = mx + fm_cosf(a) * rr;
            by = (float)EC_CY + fm_sinf(a) * rr * 0.88f;   /* (a little flatter: clear of the header and the text) */
            disc(bx, by, 2.3f, C_DIM);
            if (lv > 0.01f) {
                disc(bx, by, 4.5f + 3.0f * lv, blend(bg, CORONA, (int)(lv * (8.0f + 6.0f * breath))));
                disc(bx, by, 2.0f + 1.4f * lv, blend(bg, PALE, (int)(lv * 14.0f)));
                disc(bx, by, 1.2f + 0.8f * lv, blend(bg, SUN, (int)(lv * 16.0f)));
            }
        }
    }
    ec_orbit();
}

static char *scene_line(char *b, int s)           /* "2/4  A AEOLIAN" */
{
    const scene_t *sc = &eng_jr.scene[s % (eng_jr.nscenes ? eng_jr.nscenes : 1)];
    return put_s(put_s(put_s(put_s(put_i(put_s(put_i(b, s + 1), "/"), eng_jr.nscenes), "  "), jr_root_name(sc->root)), " "),
                 jr_scale_name(sc->scale));
}
static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static void draw_home(void)
{
    const jrun_t *r = engine_jr();
    const looper_t *l = engine_looper_state();
    char b[40], *q;
    draw_corona();
    q = scene_line(b, r->mamt > 0.0f ? r->mbase : r->cur);
    if (r->travelling)                            /* on the way to the next */
        put_i(put_s(q, "  > "), r->dest + 1);
    else if (r->mamt > 0.0f)                      /* MORPH: how far to the next, by hand */
        put_i(put_s(q, "  ~ "), r->mto + 1);
    cv_text(6, 112, &FONT_XS, b, C_HI);
    if (r->mamt > 0.0f) {
        int w = text_w(&FONT_XS, b) + 10;
        cv_rect(w, 117, 40, 2, C_LINE);
        cv_rect(w, 117, (int)(r->mamt * 40.0f), 2, C_AMB);
    }
    if (ui.sleep) {                               /* SLEEP: the minutes left */
        char s[16];
        put_s(put_i(put_s(s, "SLEEP "), (sleep_left_ms() + 59999) / 60000), "M");
        text_r(234, 112, &FONT_XS, s, sleep_left_ms() <= (int)SLEEP_LAST_MS ? C_AMB : C_GRAY);
    } else {
        text_r(234, 112, &FONT_XS, eng_clock.playing ? "PLAYING" : "STOPPED", eng_clock.playing ? C_GRAY : C_DIM);
    }
    {   /* the looper: what it does, its layers (where it is in the loop: its satellite, ec_orbit) */
        int rec = l->state == LS_REC || l->state == LS_DUB;
        uint16_t c = rec ? ((ui.frame >> 4) & 1u ? C_RED : dim(C_RED, 8)) : l->state == LS_PLAY ? C_AMB
                                                                                                  : C_DIM;
        loop_text(b);
        cv_text(6, 126, &FONT_XS, b, c);
    }
    if (engine_frozen())                          /* notes frozen */
        cv_text(150, 126, &FONT_XS, "FROZEN", C_AMB);
    if (any_thrown())                             /* a throw kept (or drifting back) */
        text_r(234, 126, &FONT_XS, "THROW", ui.thr_kept ? C_AMB : C_DIM);
}

/* ----------------------------------------------------------------- lists --- */
#define ROW_H 22
#define ROWS_SHOWN 6
static void list_row(int i, int sel, const char *name, const char *val, uint16_t vc_)
{
    int y = 2 + i * ROW_H;
    if (sel)
        sel_band(y, ROW_H - 2);
    cv_text(10, vc(&FONT_S, y, ROW_H - 2), &FONT_S, name, sel ? C_HI : C_GRAY);
    text_r(230, vc(&FONT_S, y, ROW_H - 2), &FONT_S, val, sel ? C_AMB : vc_);
}
static int list_top(int sel, int n, int shown)
{
    int top = sel < shown ? 0 : sel - shown + 1;
    return top + shown > n ? (n > shown ? n - shown : 0) : top;
}

static void draw_system(void)
{
    int top = list_top(ui.row, NROWS, ROWS_SHOWN), r;
    for (r = top; r < NROWS && r < top + ROWS_SHOWN; r++) {
        char v[24];
        row_text(r, v);
        list_row(r - top, r == ui.row, ROW_N[r], v, C_HI);
    }
    if (ui.row == R_CORES && (!cfg.one_core) != plat_cpu2_on())
        text_c(120, 2 + ROWS_SHOWN * ROW_H, &FONT_XS, "CHANGES AT THE NEXT POWER-ON", C_AMB);
}

/* SHAPE: the voices across the top, the one shown lit (VOX: which of its pages, and its sound); its
 * four knobs as meters (an offset's from the middle); its level along the bottom, 100 marked */
static void draw_shape(void)
{
    const spage_t *pg = &PAGE[ui.vsel % NPG];
    char b[24];
    int v, k, lv = *pg_ptr(ui.vsel, -1);
    for (v = 0; v < NTABS; v++) {                 /* the tabs: the page shown has its own name */
        int cx = 24 + v * 48, sel = v == pg_tab(ui.vsel);
        text_c(cx, 4, &FONT_XS, sel ? (pg->kind == PK_DTIME ? "VOICES" : pg->name) : TAB_N[v], sel ? C_AMB : C_DIM);   /* (DRONE VOICES: its tab's width) */
        if (sel)
            cv_rect(cx - 20, 16, 40, 2, C_AMB);
    }
    if (pg->kind == PK_DTIME) {                   /* DRONE VOICES: a row a voice, how it plays and when it enters;
                                                   * the one the knobs set lit, a bead lit while it sounds */
        for (v = 0; v < ENG_DRONES; v++) {
            const int y = 22 + v * 17, sel = v == ui.dtv % ENG_DRONES;
            if (sel)
                sel_band(y - 1, 16);
            put_i(b, v + 1);
            cv_text(10, y + 2, &FONT_XS, b, sel ? C_HI : C_GRAY);
            cv_rect(24, y + 5, 5, 5, engine_drone_on(v) ? C_AMB : C_LINE);
            cv_text(40, y + 2, &FONT_XS, DPLAYS_SHORT[dt_plays(v) % DPLAYS_N], sel ? C_AMB : C_HI);
            text_r(166, y + 2, &FONT_XS, DENTER_SHORT[dt_enter(v)], sel ? C_AMB : dt_enter(v) ? C_HI : C_GRAY);
            text_r(232, y + 2, &FONT_XS, dt_hold_short(v), sel ? C_AMB : dt_hold(v) ? C_HI : C_GRAY);
        }
        cv_text(40, 108, &FONT_XS, "PLAYS", C_DIM);
        text_r(166, 108, &FONT_XS, "ENTERS", C_DIM);
        text_r(232, 108, &FONT_XS, "HOLDS", C_DIM);
        (void)lv;
        return;
    }
    if (pg->kind == PK_PAN || pg->kind == PK_PAN2) {   /* PAN: the field, left to right, each part where it is
                                                   * now (the tide's sway in it; where it is put, marked). PAN 2:
                                                   * the same, the parts that stay still dimmed */
        for (k = 0; k < 4; k++) {
            int y = 32 + k * 20, at = 80 + eng_jr.pan[pg->f[k]] * 148 / 127, on = eng_jr.sway[pg->f[k]] != 0;
            int now = 80 + (int)(engine_pan_now(pg->f[k]) * 148.0f / 127.0f);
            cv_text(6, y - 5, &FONT_XS, pg->k[k], pg->kind == PK_PAN || on ? C_GRAY : C_DIM);
            cv_rect(80, y, 149, 1, C_LINE);
            cv_rect(154, y - 4, 1, 9, C_DIM);     /* (the middle) */
            if (now != at)
                cv_rect(at, y - 3, 1, 7, C_DIM);
            cv_rect(now - 2, y - 3, 5, 7, pg->kind == PK_PAN || on ? C_AMB : C_DIM);
        }
        cv_text(6, 116, &FONT_XS, pg_algo(ui.vsel), C_GRAY);
        cv_rect(90, 120, 110, 4, C_LINE);
        cv_rect(90, 120, lv * 110 / 127, 4, C_AMB);
        shape_text(ui.vsel, -1, b);
        text_r(232, 116, &FONT_XS, b, C_HI);
        return;
    }
    for (k = 0; k < 4; k++) {
        int cx = 30 + k * 60, x = *pg_ptr(ui.vsel, k), top = 28, h = 66, fill;
        if (pg_steps(ui.vsel, k))
            x = x * 127 / pg_steps(ui.vsel, k);
        fill = x * h / 127;
        cv_rect(cx - 3, top, 6, h, C_LINE);
        if (pg->sgn >> k & 1u) {                  /* from the middle, up or down */
            int mid = top + h - 64 * h / 127;
            cv_rect(cx - 6, mid, 12, 1, C_DIM);
            if (top + h - fill < mid)
                cv_rect(cx - 3, top + h - fill, 6, mid - (top + h - fill), C_AMB);
            else
                cv_rect(cx - 3, mid, 6, top + h - fill - mid + 1, C_AMB);
        } else {
            cv_rect(cx - 3, top + h - fill, 6, fill, C_AMB);
        }
        text_c(cx, 98, &FONT_XS, pg->k[k], C_GRAY);
    }
    if (pg->kind == PK_TIDE) {                    /* TIDES: where the tide is now (ALGO's SHAPE: the knob strip) */
        int x = 90 + (int)((engine_tide() + 1.0f) * 55.0f);
        cv_text(6, 116, &FONT_XS, "THE TIDE", C_GRAY);
        cv_rect(90, 121, 110, 2, C_LINE);
        cv_rect(145, 117, 1, 10, C_DIM);          /* (the middle: the sound as set) */
        cv_rect(x - 2, 119, 5, 6, C_AMB);
        return;
    }
    if (pg->kind == PK_VSOUND || pg->kind == PK_VSING)   /* (the sound of the four these pages shape) */
        put_s(put_s(b, jr_vsound_name(eng_jr.vcur)), " LEVEL");
    else
        put_s(b, "LEVEL");
    cv_text(6, 116, &FONT_XS, b, C_GRAY);
    cv_rect(90, 120, 110, 4, C_LINE);
    cv_rect(90, 120, lv * 110 / 127, 4, C_AMB);
    cv_rect(90 + 100 * 110 / 127, 117, 1, 10, C_DIM);   /* 100: as made */
    shape_text(ui.vsel, -1, b);
    text_r(232, 116, &FONT_XS, b, C_HI);
}

static void draw_scene(void)
{
    const jrun_t *r = engine_jr();
    const scene_t *s = scene_sel();
    char b[40];
    int top, f;
    put_s(put_i(put_s(put_i(put_s(b, "SCENE "), ui.ssel + 1), " OF "), eng_jr.nscenes),
          ui.ssel == r->cur ? "  (PLAYING)" : "");
    cv_text(10, 2, &FONT_XS, b, ui.ssel == r->cur ? C_AMB : C_GRAY);
    top = list_top(ui.srow, NSF, 5);
    for (f = top; f < NSF && f < top + 5; f++) {
        int y = 16 + (f - top) * ROW_H, sel = f == ui.srow;
        sf_text(s, f, b);
        if (sel)
            sel_band(y, ROW_H - 2);
        cv_text(10, vc(&FONT_S, y, ROW_H - 2), &FONT_S, SF_N[f], sel ? C_HI : C_GRAY);
        text_r(230, vc(&FONT_S, y, ROW_H - 2), &FONT_S, b, sel ? C_AMB : C_HI);
    }
}

/* SCENES: a row a scene, the one playing lit, a skipped one dim; the scene picked to bring in shown in its place */
static void draw_scenes(void)
{
    const jrun_t *r = engine_jr();
    const int rows = scn_rows(), top = list_top(ui.ssel, rows, ROWS_SHOWN);
    int i;
    for (i = top; i < rows && i < top + ROWS_SHOWN; i++) {
        const int y = 2 + (i - top) * ROW_H, sel = i == ui.ssel, cy = vc(&FONT_S, y, ROW_H - 2);
        char n[32], v[24];
        uint16_t cn, cv;
        if (sel && ui.bring_on) {
            char w[24];
            bring_text(w);
            put_s(put_s(n, i < eng_jr.nscenes ? "IN: " : "ADD: "), w);
            bring_key(v);
            cn = cv = C_AMB;
        } else {
            scenes_row(i, n, v);
            if (i >= eng_jr.nscenes)
                cn = C_DIM, cv = C_DIM;
            else if (eng_jr.scene[i].skip)
                cn = C_DIM, cv = C_DIM;
            else
                cn = sel ? C_HI : C_GRAY, cv = i == r->cur ? C_AMB : sel ? C_HI : C_GRAY;
        }
        if (sel)
            sel_band(y, ROW_H - 2);
        if (i == r->cur && i < eng_jr.nscenes)
            cv_rect(3, y + 4, 3, ROW_H - 10, C_AMB);   /* (the scene playing) */
        cv_text(10, cy, &FONT_S, n, cn);
        text_r(230, cy, &FONT_S, v, cv);
    }
}

/* FX: the four rows, each its name and its four values (the knob strip names the selected row's) */
static void draw_fx(void)
{
    int row, k;
    for (row = 0; row < NFXROWS; row++) {
        int y = 2 + row * 34, sel = row == ui.fxrow;
        if (sel)
            sel_band(y, 32);
        cv_text(8, y + 2, &FONT_XS, FXROW_N[row], sel ? page_col() : C_GRAY);
        for (k = 0; k < 4; k++) {
            char b[12];
            fx_text(fx_of(row, k), b);
            text_c(30 + k * 60, y + 15, &FONT_S, b, sel ? C_AMB : C_HI);
        }
    }
}

static void draw_journey(void)
{
    int top = list_top(ui.jrow, JROWS, ROWS_SHOWN), r;
    for (r = top; r < JROWS && r < top + ROWS_SHOWN; r++) {
        char n[24];
        int playing;
        jrow_name(r, n);
        playing = r < JR_PRESETS ? same(eng_jr.name, jr_preset_name(r))
                                 : journey_slot_used(r - JR_PRESETS) && same(eng_jr.name, journey_slot_name(r - JR_PRESETS));
        list_row(r - top, r == ui.jrow, n, playing ? "PLAYING" : r < JR_PRESETS ? "PRESET" : "", playing ? C_AMB : C_DIM);
    }
}

/* SOUNDS: the library's eight slots (SEL loads one into the journey playing, gliding; SAVE stores the
 * sound playing) */
static void draw_sounds(void)
{
    int top = list_top(ui.snd_row, SND_SLOTS, ROWS_SHOWN), r;
    for (r = top; r < SND_SLOTS && r < top + ROWS_SHOWN; r++) {
        char n[16];
        int loading = ui.load_t < 1.0f && r == ui.snd_row;
        put_i(put_s(n, "SOUND "), r + 1);
        list_row(r - top, r == ui.snd_row, n, loading ? "COMING IN" : sound_slot_used(r) ? "" : "EMPTY",
                 loading ? C_AMB : C_DIM);
    }
}

/* LOOP: a row a layer: what it sounds with, its notes, anything set on it; the one playing its notes lit */
static void draw_loop(void)
{
    const looper_t *l = engine_looper_state();
    int n = loop_layers(), sel = loop_row(), top = list_top(sel, n, ROWS_SHOWN), r, k;
    if (!n) {
        text_c(120, 44, &FONT_S, l->state == LS_REC ? "RECORDING" : "NO LOOP YET", C_HI);
        text_c(120, 70, &FONT_XS, l->state == LS_REC ? "REC AGAIN: IT LOOPS" : "REC, A FEW NOTES, REC AGAIN", C_GRAY);
        return;
    }
    for (r = top; r < n && r < top + ROWS_SHOWN; r++) {
        char name[16], v[32];
        int on = 0;
        for (k = 0; k < 8; k++)
            on |= l->sounding[r][k] != 0;
        put_i(put_s(name, "LAYER "), r + 1);
        loop_row_text(r, v);
        list_row(r - top, r == sel, name, v, l->lay[r].mute ? C_DIM : on ? C_AMB : C_HI);
    }
    if (l->state == LS_DUB && n < ROWS_SHOWN)
        text_c(120, 2 + n * ROW_H + 4, &FONT_XS, "RECORDING A NEW LAYER", C_RED);
}

/* ------------------------------------------------------------------ BENCH --- */
static bench_t bench;
static uint32_t bench_serial;
static void draw_bench(void)
{
    char b[32];
    int k;
    if (engine_load_testing())                    /* how the second ran: the load test, the cores, the drone's */
        cv_text(6, 1, &FONT_XS, "LOAD TEST", C_AMB);
    else
        put_s(put_s(b, bench.two_cores ? "2 CORES, " : "1 CORE, "), bench.drone_core == DRONE_SPLIT ? "DRONE SPLIT" :
              bench.drone_core == DRONE_CORE2 ? "DRONE 2ND" : "DRONE 1ST"),
        cv_text(6, 1, &FONT_XS, b, C_GRAY);
    text_r(146, 1, &FONT_XS, "AVG %", C_DIM);
    text_r(210, 1, &FONT_XS, "PEAK %", C_DIM);
    cv_rect(6, 13 + ST_CORE1 * 10, 228, 1, C_LINE);  /* the stages above, each core's whole below */
    for (k = 0; k < ST_N; k++) {
        int total = k >= ST_CORE1, y = 12 + k * 10 + (total ? 3 : 0);
        uint16_t c = total ? C_HI : C_GRAY;
        cv_text(10, y, &FONT_XS, engine_stage_name(k), c);
        if (!bench_serial || (k == ST_CORE2 && !bench.two_cores)) {
            text_r(146, y, &FONT_XS, "-", C_DIM);
            text_r(210, y, &FONT_XS, "-", C_DIM);
            continue;
        }
        put_d1(b, bench.avg[k]);
        text_r(146, y, &FONT_XS, b, c);
        put_d1(b, bench.peak[k]);
        text_r(210, y, &FONT_XS, b, bench.peak[k] >= 900 ? C_RED : bench.peak[k] >= 700 ? C_AMB : c);
    }
}

static void draw_main(void)
{
    cv_begin(240, MAIN_H, C_BG);
    if (ui.view != V_HOME)
        hz_paint(MAIN_Y, MAIN_H, 0);
    switch (ui.view) {
    case V_HOME: draw_home(); break;
    case V_SHAPE: draw_shape(); break;
    case V_SCENE: draw_scene(); break;
    case V_SCENES: draw_scenes(); break;
    case V_FX: draw_fx(); break;
    case V_JOURNEY: draw_journey(); break;
    case V_SOUNDS: draw_sounds(); break;
    case V_LOOP: draw_loop(); break;
    case V_SYSTEM: draw_system(); break;
    default: draw_bench(); break;
    }
    cv_commit_rect(1, 0, MAIN_Y);
}

/* ------------------------------------------------------------ knob strip --- */
static void cell(int i, const char *name, const char *val, uint16_t c)
{
    int cx = i * 60 + 30;
    if (i)
        cv_rect(i * 60, 24, 1, 28, C_LINE);
    text_c(cx, 20, &FONT_XS, name, C_GRAY);
    text_c(cx, 38, &FONT_S, val, c);
}
/* a knob as a slice of the corona: its name above, a 270-degree arc open at the bottom filled to its value
 * (an offset: from the top, either way), the value in the middle */
#define ARC_R 16.0f
#define ARC_CY 36
static void cell_arc(int i, const char *name, const char *val, float frac, int from_mid, uint16_t c)
{
    const int cx = i * 60 + 30, x0 = cx - 19, y0 = ARC_CY - 19;
    float lo = 0.0f, hi = fm_clampf(frac, 0.0f, 1.0f);
    int x, y;
    if (from_mid) {                               /* (an offset: from the top, the middle, to the value) */
        lo = fm_minf(0.5f, hi);
        hi = fm_maxf(0.5f, hi);
    }
    if (i)
        cv_rect(i * 60, 24, 1, 28, C_LINE);
    text_c(cx, 2, &FONT_XS, name, C_GRAY);
    for (y = y0; y < y0 + 38; y++)
        for (x = x0; x < x0 + 38; x++) {
            const float dx = (float)x + 0.5f - (float)cx, dy = (float)y + 0.5f - (float)ARC_CY;
            const float d = fm_sqrtf(dx * dx + dy * dy), cov = fm_clampf(1.7f - fm_fabsf(d - ARC_R), 0.0f, 1.0f);
            float a;
            if (cov <= 0.0f)
                continue;
            a = turns(dy, dx) - 0.375f;           /* (0: the bottom left, round over the top to 0.75) */
            if (a < 0.0f)
                a += 1.0f;
            if (a > 0.75f)
                continue;
            a *= 1.0f / 0.75f;
            px_blend(x, y, a >= lo && a <= hi && hi > lo ? c : C_LINE, (uint32_t)(cov * 16.0f + 0.5f));
        }
    text_c(cx, vc(&FONT_XS, ARC_CY - 7, 14), &FONT_XS, val, C_HI);
}
static void hint(const char *l, const char *r)
{
    cv_text(6, 64, &FONT_XS, l, C_DIM);
    if (r)
        text_r(234, 64, &FONT_XS, r, C_DIM);
}
static void draw_knobs(void)
{
    char a[16], b[16], c[16], d[16];
    int k;
    cv_begin(240, KNOB_H, C_BG);
    if (ui.view != V_HOME)
        hz_paint(KNOB_Y, KNOB_H, 1);
    cv_rect(0, 0, 240, 1, C_LINE);
    switch (layer()) {                            /* a hold: its knobs (a key's: on any page but SHAPE) */
    case L_DRONE: {
        int v = lowest_bit(ui.dheld);
        for (k = 0; k < DV_N; k++) {
            dv_text(v, k, a);
            cell(k, DVF_N[k], a, C_AMB);
        }
        put_s(put_s(put_i(put_s(a, "DRONE "), v + 1), ": "), DPLAYS_SHORT[dt_plays(v) % DPLAYS_N]);
        hint(a, "ALGO: HOW IT PLAYS");
        cv_commit(2, 0, KNOB_Y);
        return;
    }
    case L_BLOOM:
        for (k = 0; k < 4; k++) {
            bloom_text(k, a);
            cell(k, BLM_N[k], a, C_AMB);
        }
        hint("BLOOM", eng_jr.bloom_auto ? "ALGO: BY ITSELF" : "ALGO: BY ITSELF?");
        cv_commit(2, 0, KNOB_Y);
        return;
    case L_KICK:
        for (k = 0; k < 4; k++) {
            kick_text(k, a);
            cell(k, KICK_N[k], a, C_AMB);
        }
        put_s(put_s(b, "ALGO: "), KAUTO_N[eng_jr.kick[JR_KK_AUTO] % JR_KA_N]);   /* (b: 16) */
        hint("KICK", b);
        cv_commit(2, 0, KNOB_Y);
        return;
    case L_VSOUND:
        for (k = 0; k < 4; k++) {
            vsh_text(k, a);
            cell(k, VSH_N[k], a, C_AMB);
        }
        put_s(put_s(a, "VOX "), jr_vsound_name(eng_jr.vcur));
        hint(a, JR_SING(&eng_jr, eng_jr.vcur) ? "ALGO: IT SINGS" : "ALGO: SING");
        cv_commit(2, 0, KNOB_Y);
        return;
    case L_SOUND:                                 /* ENV held (a moment, or used): A/B */
        if (plat_ms() - ui.press_t[B_ENV] < 250u && !(ui.used >> B_ENV & 1u))
            break;
        cell(0, "A", sound_ab.have & 1u ? "KEPT" : "-", sound_ab.have & 1u ? C_AMB : C_DIM);
        cv_rect(60, 24, 1, 28, C_LINE);
        cv_rect(180, 24, 1, 28, C_LINE);
        text_c(120, 20, &FONT_XS, "THE SOUND", C_GRAY);
        cv_rect(72, 42, 96, 2, C_LINE);
        if (sound_ab.have == 3u) {
            cv_rect(72 + (int)(ui.ab_now * 92.0f), 39, 4, 8, C_AMB);
            ab_text(a);
            text_c(120, 52, &FONT_XS, a, C_HI);
        }
        text_c(210, 20, &FONT_XS, "B", C_GRAY);
        text_c(210, 38, &FONT_S, sound_ab.have & 2u ? "KEPT" : "-", sound_ab.have & 2u ? C_AMB : C_DIM);
        hint("OCT-: KEEP A   OCT+: KEEP B", "SELECT: A - B");
        cv_commit(2, 0, KNOB_Y);
        return;
    case L_THROW:
    case L_BEND: {
        int th = layer() == L_THROW;
        for (k = 0; k < 4; k++) {
            if (th)
                thr_text(k, a);
            else
                bend_text(k, a);
            cell(k, th ? (k == 1 ? "FEEDBK" : THR_N[k]) : (k == 1 ? "VIB" : BEND_N[k]), a, C_AMB);
        }
        if (th) {                                 /* (ALGO's: WARP; a bend's: PITCH) */
            char p[12];
            warp_text(p);
            put_s(put_s(b, "ALGO: WARP "), p);
        } else {
            char p[12];
            pitch_text(p);
            put_s(put_s(b, "PITCH "), p);
        }
        hint(b, "SAVE: KEEP   LET GO: BACK");
        cv_commit(2, 0, KNOB_Y);
        return;
    }
    default: break;
    }
    switch (ui.view) {
    case V_HOME: {                                /* the page ALGO chose, its name and where it is of the five */
        int x;
        if (cfg.knobs) {                          /* KNOBS: CONTROLLER: each knob its CC and value; the left three below */
            char nm[12], sap[28];
            const int rel = cfg.knobs == KN_REL;
            for (k = 0; k < 4; k++) {             /* (RELATIVE: no value of its own; its last turn, the arc from the top) */
                const int last = ui.ctl_last[CT_K1 + k];
                put_i(put_s(nm, "CC "), CTL_CC[CT_K1 + k]);
                if (rel)
                    put_sgn(a, last);
                else
                    put_i(a, cfg.ctl[CT_K1 + k]);
                cell_arc(k, nm, a, rel ? 0.5f + (float)clamp_i(last, -8, 8) * (0.5f / 8.0f) : (float)cfg.ctl[CT_K1 + k] / 127.0f,
                         rel, C_AMB);
            }
            x = cv_text(6, 64, &FONT_XS, rel ? "CC RELATIVE" : "CC ABSOLUTE", C_AMB);
            if (rel) {
                text_r(234, 64, &FONT_XS, "SEL  ALGO  PRE: TURNS", C_DIM);
                (void)x;
                break;
            }
            put_i(put_s(put_i(put_s(put_i(put_s(sap, "SEL "), cfg.ctl[CT_SELECT]), "  ALGO "), cfg.ctl[CT_ALGO]), "  PRE "),
                  cfg.ctl[CT_PRESET]);
            text_r(234, 64, &FONT_XS, sap, C_DIM);
            (void)x;
            break;
        }
        for (k = 0; k < 4; k++) {
            int mx, v = hk_get(k, &mx);
            hk_text(k, a);
            cell_arc(k, hknob(k)->name, a, mx ? (float)v / (float)mx : 0.0f, hk_signed(k), C_AMB);
        }
        x = cv_text(6, 64, &FONT_XS, "ALGO ", C_DIM);
        x = cv_text(x, 64, &FONT_XS, HP_NAME[cfg.home_page % HP_N], C_AMB) + 6;
        for (k = 0; k < HP_N; k++)
            dot(x + k * 7, 71, 1, k == cfg.home_page ? C_AMB : C_DIM);
        put_sgn(put_s(a, "OCTAVE "), ui.oct);
        text_r(234, 64, &FONT_XS, a, C_DIM);
        break;
    }
    case V_SHAPE:
        for (k = 0; k < 4; k++) {
            const int x = *pg_ptr(ui.vsel, k), st = pg_steps(ui.vsel, k);
            if (PAGE[ui.vsel].kind == PK_PAN)     /* (the cell's width) */
                put_pan(a, x, 1);
            else
                shape_text(ui.vsel, k, a);
            cell_arc(k, PAGE[ui.vsel].k[k], a, st ? (float)x / (float)st : (float)x / 127.0f,
                     PAGE[ui.vsel].kind == PK_PAN || (PAGE[ui.vsel].sgn >> k & 1u), page_col());
        }
        shape_text(ui.vsel, -1, b);
        put_s(put_s(put_s(put_s(c, "ALGO: "), pg_algo(ui.vsel)), " "), b);
        hint("ENV: NEXT PAGE", c);
        break;
    case V_SCENE:
        put_i(put_s(put_i(a, ui.ssel + 1), "/"), eng_jr.nscenes);
        cell(0, "SCENE", a, C_HI);
        sf_text(scene_sel(), ui.srow, b);
        if (text_w(&FONT_S, b) > 110)
            b[8] = 0;
        cv_rect(60, 24, 1, 28, C_LINE);
        text_c(120, 20, &FONT_XS, SF_N[ui.srow], C_GRAY);
        text_c(120, 38, &FONT_S, b, C_AMB);
        cell(3, "SEL", "STORE", C_DIM);
        hint("SELECT: FIELD   KNOBS 2-4: CHANGE", "EDIT: SCENES");
        break;
    case V_SCENES: {                              /* K1 STAYS, K2 MOVE, K3 BRING IN, K4 TRAVELS */
        const int has = ui.ssel < eng_jr.nscenes;
        char w[24];
        if (has)
            stays_text(&eng_jr.scene[ui.ssel], a);
        else
            put_s(a, "-");
        cell(0, "STAYS", a, has ? (eng_jr.scene[ui.ssel].skip ? C_GRAY : C_HI) : C_DIM);
        if (has)
            put_i(put_s(put_i(b, ui.ssel + 1), " OF "), eng_jr.nscenes);
        else
            put_s(b, "-");
        cell(1, "MOVE", b, has ? C_HI : C_DIM);
        if (ui.bring_on)
            bring_text(w);
        else
            put_s(w, "ANY");
        while (text_w(&FONT_S, w) > 56 && w[0] && w[1]) {   /* (the cell's width: the journey's name cut) */
            int i = 0;
            while (w[i])
                i++;
            w[i - 1] = 0;
        }
        cell(2, "BRING IN", w, ui.bring_on ? C_AMB : C_DIM);
        if (eng_jr.travel)
            put_s(put_i(c, JR_TRAVEL_BARS[eng_jr.travel % JR_TRAVEL_N]), " BARS");
        else
            put_s(c, "BY HAND");
        cell(3, "TRAVELS", c, C_HI);
        if (ui.bring_on)
            hint(has ? "SEL: BRING IT IN" : "SEL: ADD IT", "EDIT: SCENE");
        else
            hint(has ? "SEL: ITS SOUND" : "K3: A SCENE MORE", "EDIT: SCENE");
        break;
    }
    case V_FX:
        for (k = 0; k < 4; k++) {
            const int f = fx_of(ui.fxrow, k), mx = engine_fx_max(f);
            fx_text(f, a);
            cell_arc(k, FX_N[f], a, mx ? (float)cfg.fx[f] / (float)mx : 0.0f, 0, page_col());
        }
        hint("SELECT: THE ROW", FXROW_N[ui.fxrow]);
        break;
    case V_JOURNEY:
        cv_text(6, 20, &FONT_XS, "PLAYING", C_GRAY);
        cv_text(6, 34, &FONT_S, eng_jr.name, C_AMB);
        cv_rect(150, 24, 1, 28, C_LINE);
        text_c(195, 20, &FONT_XS, "SOUND (KNOBS)", C_GRAY);
        text_c(195, 38, &FONT_S, cfg.sound_lock ? "LOCKED" : "ITS OWN", cfg.sound_lock ? C_AMB : C_HI);
        hint("SEL: OPEN   LFO: SOUNDS", "SAVE: A USER SLOT");
        break;
    case V_SOUNDS:
        cv_text(6, 20, &FONT_XS, "THE SOUND PLAYING, NOT THE SCENES", C_GRAY);
        cv_text(6, 34, &FONT_S, "INTO OR OUT OF A SLOT", C_HI);
        hint("SEL: LOAD (IT GLIDES)", "SAVE: STORE IT");
        break;
    case V_LOOP:
        if (!loop_layers()) {
            hint("HOME: BACK", 0);
            break;
        }
        for (k = 0; k < 4; k++) {
            loop_knob_text(loop_row(), k + (ui.lpage ? 4 : 0), a);
            cell(k, LK_N[k + (ui.lpage ? 4 : 0)], a, C_HI);
        }
        put_s(b, ui.lpage ? "ENV: LEVEL.." : "ENV: PAN..");
        put_len(put_s(c, "ALGO: "), engine_looper_state()->lay[loop_row()].beats);
        hint(b, c);
        break;
    case V_SYSTEM:
        text_c(120, 30, &FONT_XS, "SELECT: ROW    KNOB OR SEL: CHANGE", C_DIM);
        text_c(120, 46, &FONT_XS, "SAVE: SAVE NOW", C_DIM);
        break;
    default: {
        static uint32_t blk_peak, blk_t;
        if (plat_ms() - blk_t >= 1000u) {         /* the platform's whole half buffer, its worst each second */
            blk_t = plat_ms();
            blk_peak = plat_cpu_peak_pct();
        }
        put_s(put_i(put_s(put_i(a, (int)plat_cpu_pct()), "/"), (int)blk_peak), "");
        cell(0, "LOAD/PEAK", a, blk_peak >= 90u ? C_RED : C_HI);
        put_i(b, (int)plat_xruns());
        cell(1, "XRUNS", b, plat_xruns() ? C_RED : C_HI);
        put_i(c, (int)eng_guard_count);
        cell(2, "GUARD", c, engine_guard_active() ? C_AMB : C_HI);
        put_i(d, (int)eng_out_clips);
        cell(3, "CLIPS", d, eng_out_clips ? C_RED : C_HI);
        {
            uint32_t mhz = plat_cpu_mhz10();
            char *q = put_s(a, "CPU ");
            if (mhz)
                put_s(put_i(q, (int)(mhz / 10u)), " MHZ");
            else
                put_s(q, "? MHZ");
            hint(a, engine_load_testing() ? "SEL: STOP LOAD TEST" : "SEL: LOAD TEST");
        }
        break;
    }
    }
    cv_commit(2, 0, KNOB_Y);
}

/* ------------------------------------------------------------------- lights --- */
static void leds(void)
{
    static const uint8_t VIEW_BTN[NVIEWS] = {B_HOME, B_ENV, B_EDIT, B_FX, B_LFO, B_GLO, B_GLO, B_LFO, 0, B_EDIT};
    const looper_t *l = engine_looper_state();
    uint32_t btn = 1u << VIEW_BTN[ui.view], keys = 0, kdim = 0;
    int i;
    if (eng_clock.playing)
        btn |= 1u << B_SEQ;
    if (l->state == LS_PLAY || l->state == LS_DUB)
        btn |= 1u << B_PLAY;
    if ((l->state == LS_REC || l->state == LS_DUB) && ((ui.frame >> 4) & 1u))
        btn |= 1u << B_REC;                       /* (blinking: recording) */
    if (engine_frozen())
        btn |= 1u << B_ARP;
    if (any_thrown())
        btn |= 1u << B_FX;                        /* (a throw out, held or kept) */
    kdim |= (1u << BLACK_KEY[ENG_DRONES]) | (1u << BLACK_KEY[ENG_DRONES + 1]);   /* PULSE's keys, dim */
    for (i = 0; i < JR_VSOUNDS; i++)              /* VOX's sounds: the one playing lit, the others dim */
        if (i == eng_jr.vcur)
            keys |= 1u << BLACK_KEY[VS_KEY0 + i];
        else
            kdim |= 1u << BLACK_KEY[VS_KEY0 + i];
    for (i = 0; i < ENG_DRONES; i++) {          /* the drone keys: lit while the voice sounds, dim else */
        if (engine_drone_on(i))
            keys |= 1u << BLACK_KEY[i];
        else
            kdim |= 1u << BLACK_KEY[i];
    }
    keys |= ui.keys;
    plat_glow(1);
    plat_keys_dim(kdim);
    plat_play_red(0);
    plat_leds(btn, keys);
}

/* --------------------------------------------------------------- the reader --- */
/* WHERE: the screen, said whole */
static void speak_where(void)
{
    char t[ANN_MAX + 1], *q = t, v[24];
    const jrun_t *r = engine_jr();
    int k;
    q = put_s(put_s(q, VIEW_N[ui.view]), ". ");
    switch (ui.view) {
    case V_HOME:
        q = put_s(q, eng_clock.playing ? "PLAYING. " : "STOPPED. ");
        q = put_s(put_i(put_s(q, "TEMPO "), cfg.bpm_x10 / 10), ". ");
        q = put_s(put_s(q, eng_jr.name), ", SCENE ");
        scene_line(v, r->cur);
        q = put_s(put_s(q, v), ". ");
        loop_text(v);
        q = put_s(put_s(q, v), engine_frozen() ? ". FROZEN. DRONES ON:" : ". DRONES ON:");
        for (k = 0; k < ENG_DRONES; k++)
            if (engine_drone_on(k))
                q = put_i(put_s(q, " "), k + 1);
        break;
    case V_LOOP:
        if (!loop_layers()) {
            q = put_s(q, "NO LOOP YET");
        } else {
            char w[32];
            loop_row_text(loop_row(), w);
            q = put_s(put_s(put_i(put_s(q, "LAYER "), loop_row() + 1), ": "), w);
        }
        break;
    case V_SYSTEM:
        row_text(ui.row, v);
        q = put_s(put_s(put_s(q, ROW_N[ui.row]), " "), v);
        break;
    case V_SHAPE:
        if (PAGE[ui.vsel].kind == PK_VSOUND)
            q = put_s(put_s(q, jr_vsound_name(eng_jr.vcur)), ". ");
        shape_text(ui.vsel, -1, v);
        q = put_s(put_s(put_s(put_s(put_s(q, PAGE[ui.vsel].name), " "), pg_algo(ui.vsel)), " "), v);
        for (k = 0; k < 4; k++) {
            shape_text(ui.vsel, k, v);
            q = put_s(put_s(put_s(put_s(q, ". "), PAGE[ui.vsel].k[k]), " "), v);
        }
        break;
    case V_SCENE:
        sf_text(scene_sel(), ui.srow, v);
        q = put_s(put_s(put_s(put_s(put_i(put_s(q, "SCENE "), ui.ssel + 1), ". "), SF_N[ui.srow]), " "), v);
        break;
    case V_SCENES: {
        char n[32];
        scenes_row(ui.ssel, n, v);
        q = put_s(put_s(put_s(q, n), v[0] ? ", " : ""), v);
        break;
    }
    case V_FX:
        q = put_s(q, FXROW_N[ui.fxrow]);
        for (k = 0; k < 4; k++) {
            fx_text(fx_of(ui.fxrow, k), v);
            q = put_s(put_s(put_s(put_s(q, ". "), FX_N[fx_of(ui.fxrow, k)]), " "), v);
        }
        break;
    case V_JOURNEY:
        jrow_name(ui.jrow, v);
        q = put_s(put_s(put_s(q, v), ". PLAYING "), eng_jr.name);
        break;
    case V_SOUNDS:
        q = put_s(put_i(put_s(q, "SOUND "), ui.snd_row + 1), sound_slot_used(ui.snd_row) ? ". SEL LOADS IT" : ": EMPTY. SAVE STORES THE SOUND");
        break;
    default:
        for (k = ST_DRN1; k < ST_N && q < t + ANN_MAX - 32; k++)
            q = put_s(put_d1(put_s(put_s(put_s(q, engine_stage_name(k)), " PEAK "), ""), bench.peak[k]), ". ");
        break;
    }
    ann_say(t, 0, ANN_NOW);
}

/* ===================================================================== frame === */
void ui_init(void)
{
    int i;
    for (i = 0; i < NKEYS; i++) {
        if (KEY_BLACK[i] >= 0)
            BLACK_KEY[KEY_BLACK[i]] = (uint8_t)i;
        if (KEY_WHITE[i] >= 0)
            WHITE_KEY[KEY_WHITE[i]] = (uint8_t)i;
    }
    ui.view = V_HOME;
    ui.sdest = -1;
    for (i = 0; i < NCC; i++)
        ui.cc_sent[i] = 0xFF;
    ui.dirty = 0;                                 /* (the device starts from nothing; the simulator's reboot too) */
    ui.row = 0;
    ui.sleep = 0;
    ui.lp_edits = engine_looper_state()->edits;
    ui.touch_t = plat_ms();
    ui.ab_goal = ui.ab_now = (float)sound_ab.t * (1.0f / 127.0f);   /* (journey_load_work brought its A/B) */
    ui.sb_last = -1.0f;
    ui.load_t = 1.0f;
    for (i = 0; i < 3; i++)
        blit_hash[i] = 0;
}

void ui_start(void)
{
    journey_slots_load();
    sound_slots_load();
    if (cfg.autoplay && !eng_clock.playing)
        tclock_play(&eng_clock);
}

void ui_frame(void)
{
    static uint32_t ab_t0;
    midi_take();
    input();
    perf_tick();
    midi_send_moves();
    {   /* A/B's and a library sound's glides */
        uint32_t now = plat_ms();
        ab_tick(fm_minf((float)(now - ab_t0) * 0.001f, 0.1f));
        ab_t0 = now;
    }
    sleep_tick();
    if (engine_looper_state()->edits != ui.lp_edits) {   /* the loop changed: it is saved with the rest */
        ui.lp_edits = engine_looper_state()->edits;
        changed_as(D_LOOP);
    }
    for (; ui.stars; ui.stars--)
        ec_star_new();
    autosave();
    bk_tick(plat_ms());
    {
        uint32_t s = engine_bench(&bench);
        if (s)
            bench_serial = s;
    }
    draw_header();
    draw_main();
    draw_knobs();
    leds();
    if (ann_where())
        speak_where();
    ann_tick(plat_ms());
    ui.frame++;
}

void ui_input_only(void) { input(); }
void ui_flush(void)
{
    if (ui.dirty)
        save_now();
}
void ui_say(const char *a, const char *b) { say(a, b); }
