/*
 * Moonbow: an electric guitar with an electronic bow, for Ableton Move, as
 * a Schwung instrument. Inspired by the EBow.
 *
 *   string  -> 24 separate vibrations, one per harmonic. A steel string is
 *              stiff, so each sits a hair sharper than a perfect multiple and
 *              the wave never quite repeats. Losses, stiffness and loudness
 *              were measured from recordings of a Fender (FreePats FSBS, CC0).
 *   hands   -> hammer-ons, pull-offs, slides over frets, vibrato, and a bow
 *              you lean into with pad pressure.
 *   bow   -> feeds energy to each vibration that has fallen below its goal,
 *              and otherwise leaves it to fade as a string does.
 *   pickup  -> neck position, magnetic bend, coil resonance, tone knob.
 *   amp     -> soft, slightly lopsided valve-style drive.
 *   speaker -> 12 inch cab curve. No room: its echoes sit on the old pitch
 *              while a slide moves on, and the two rub together and buzz.
 *
 * Every function here except create/destroy runs on the audio callback:
 * no allocation, no files, no logging.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include "plugin_api_v1.h"

#define FS        44100.0f
#define PI2       6.28318530718f
#define NVOICE    2               /* one singing, one fading out */
#define NM        24              /* vibrations per string */
#define CTRL      16              /* samples between control updates */
#define F_MIN     40.0f
#define F_MAX     2000.0f

typedef struct { float b0, b1, b2, a1, a2, z1, z2; } bq_t;

typedef struct {
    int   active, releasing, waking, age;
    int   note;                   /* MIDI note, or -1 if found by ear */
    float f0;
    float semi, semi_to;          /* where the finger is, and is heading */
    /* the string: each vibration is a point going round a circle */
    int   nm, str;                /* how many fit; which guitar string */
    float re[NM], im[NM], cr[NM], ci[NM];
    float on[NM];                 /* 1 if this one exists on this note */
    float gain[NM];               /* change per sample: bow minus losses */
    float loss[NM];               /* natural fade, nepers per second */
    float P[NM + 1], top;         /* the voice recipe, and its loudest part */
    float shape[NM];              /* how loud the pickup hears it */
    float tapn[NM];               /* how much a finger tap excites it */
    float target;                 /* how loud this note is meant to be */
    float lean, lean0;            /* harmonics amount, blooms in late */
    float swell, rel, rel_coef;
    /* the fretting hand */
    float from, jit, scrape;      /* where the slide began; this fret; rub */
    int   sliding, settle;        /* finger travelling; time on this fret */
    float at_semi, fret;          /* what actually sounds, and last fret */
    float touch, tap, tap_g;      /* string checked by a finger; fret noise */
    uint32_t nz; float lastn;
    float vib, vph;
    float drift, drift_to, dcents; int drift_n;
    /* the bow hand */
    float press, bow, quick;      /* pad pressure; nearness to pickup */
    bq_t  coil, knob;             /* pickup coil; tone knob rolled back */
} voice_t;

typedef struct {
    float grab, swell, harm, pick, release, vibr, rate, bright, glide, voice;   /* knobs */
    int   hold;                   /* 0 while held, 1 until next note */
    float bend, wheel, lean_in;   /* wheel, mod wheel, pad pressure */
    uint32_t rng;
    voice_t v[NVOICE];
    int   cur;
    int   held[16], nheld;
    int   tick;
    bq_t  cab[6];                 /* speaker */
} guitar_t;

static float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }

static inline float bq_run(bq_t *b, float x) {
    float y = b->b0 * x + b->z1;
    b->z1 = b->b1 * x - b->a1 * y + b->z2;
    b->z2 = b->b2 * x - b->a2 * y;
    return y;
}
/* kind: 0 low-pass, 1 high-pass, 2 bell */
static void bq_set(bq_t *b, int kind, float f, float q, float db) {
    float w = PI2 * f / FS, c = cosf(w), al = sinf(w) / (2 * q), a0, A = powf(10, db / 40);
    if (kind == 2) {
        a0 = 1 + al / A;
        b->b0 = (1 + al * A) / a0; b->b1 = -2 * c / a0; b->b2 = (1 - al * A) / a0;
        b->a1 = b->b1; b->a2 = (1 - al / A) / a0; return;
    }
    a0 = 1 + al;
    float k = kind ? (1 + c) : (1 - c);
    b->b0 = b->b2 = k / 2 / a0; b->b1 = (kind ? -k : k) / a0;
    b->a1 = -2 * c / a0; b->a2 = (1 - al) / a0;
}

/* ---- voices ---------------------------------------------------------- */

static void voice_release(voice_t *v, float seconds) {
    if (!v->active) return;
    v->releasing = 1;
    v->rel_coef = expf(-6.9f / (seconds * FS));      /* -60 dB in `seconds` */
}

static float to_semi(float f) { return 69.0f + 12.0f * log2f(f / 440.0f); }
static float to_hz(float n)   { return 440.0f * powf(2.0f, (n - 69.0f) / 12.0f); }

/* low E to high E: open note, and how stiff the string measured */
static const float OPEN[6]  = { 40, 45, 50, 55, 59, 64 };
static const float STIFF[6] = { 1.0e-4f, 8.7e-5f, 6.0e-5f, 3.5e-5f, 2.2e-5f, 1.8e-5f };

/* Set every vibration turning at its own true speed. */
static void voice_tune(voice_t *v, float f) {
    v->f0 = clampf(f, F_MIN, F_MAX);
    float fr = clampf(to_semi(v->f0) - OPEN[v->str], 0, 24);
    float B = STIFF[v->str] * powf(2.0f, fr / 6.0f);     /* shorter is stiffer */
    int n = 0;
    for (; n < NM; n++) {
        float h = n + 1, w = PI2 * v->f0 * h * sqrtf((1 + B * h * h) / (1 + B)) / FS;
        if (w > PI2 * 7500.0f / FS) break;
        v->cr[n] = cosf(w); v->ci[n] = sinf(w);
    }
    /* ones too high to exist on this note are switched off */
    for (int k = 0; k < NM; k++) { v->on[k] = k < n; if (k >= n) v->re[k] = v->im[k] = 0; }
    v->nm = n;
}

/* The slower stuff that follows from which fret we're on. The pickup stays
 * put while the string gets shorter, so every fret has its own colour. */
static void voice_body(voice_t *v) {
    float fr = clampf(to_semi(v->f0) - OPEN[v->str], 0, 24);
    float len = powf(2.0f, -fr / 12.0f), pick = 0.235f / len, hand = 0.10f / len;
    if (pick > 0.5f) pick = 0.5f;
    for (int k = 0; k < NM; k++) {
        float h = k + 1, f = v->f0 * h / 1000.0f;
        v->loss[k] = (1.6f + v->f0 / 90.0f + 3.2f * powf(f, 1.4f)) / 8.686f;
        float notch = fabsf(sinf(3.14159f * h * pick));
        v->shape[k] = (0.22f + 0.78f * notch) * powf(h, -0.35f) / (1.0f + 0.10f * f * f);
        v->tapn[k]  = (0.3f + fabsf(sinf(3.14159f * h * hand))) / (1.0f + 0.25f * f * f);
    }
}

static int pick_string(float semi) {             /* lowest comfortable fret */
    int st = 0;
    while (st < 5 && semi >= OPEN[st + 1]) st++;
    if (st > 0 && semi - OPEN[st] < 1.5f) st--;  /* prefer a fretted note */
    return st;
}

static void voice_start(guitar_t *e, float f, int note, float vel) {
    if (e->v[e->cur].active) voice_release(&e->v[e->cur], 0.12f);
    e->cur ^= 1;
    voice_t *v = &e->v[e->cur];
    memset(v, 0, sizeof *v);
    v->active = 1; v->note = note; v->rel = 1.0f; v->rel_coef = 1.0f;
    v->waking = (int)(0.35f * FS);          /* the bow works harder at first */
    v->semi = v->semi_to = v->at_semi = v->fret = to_semi(f);
    v->touch = 1.0f; v->nz = e->rng + 77;
    v->quick = 1.7f - 1.2f * vel;           /* hit it harder, it speaks sooner */
    /* you hammer the first note onto the fretboard to wake the string */
    v->tap = 1.0f; v->tap_g = 0.12f + 0.2f * vel;
    v->str = pick_string(v->semi);
    voice_tune(v, to_hz(v->semi + e->bend)); voice_body(v);
    bq_set(&v->coil, 0, 3600.0f, 1.5f, 0);
    v->target = 0.05f + 0.13f * vel;
    /* The pick: pull the string aside at one spot and let go. Every
     * vibration starts at once, loudest where the pick was. Turned down, the
     * bow brings the note in from nothing instead. */
    if (e->pick > 0.001f) {
        float a[NM], sum = 1e-9f, dull = 0.9f - 0.6f * vel;
        for (int k = 0; k < v->nm; k++) {
            float h = k + 1, f = v->f0 * h / 1000.0f;
            a[k] = v->shape[k] * (0.25f + fabsf(sinf(3.14159f * h * 0.17f))) * powf(h, -dull) / (1 + 0.04f * f * f);
            sum += a[k] * a[k];
        }
        sum = v->target * 1.414f * 1.8f * e->pick / sqrtf(sum);
        for (int k = 0; k < v->nm; k++) {
            float ang = 1.7f * k * k;       /* scattered, so it isn't one click */
            v->re[k] = a[k] * sum * cosf(ang); v->im[k] = a[k] * sum * sinf(ang);
        }
        v->swell = e->pick;                 /* you hear a pick straight away */
        v->tap_g *= 1.0f + e->pick;
    }
}

/* Hammer-on, pull-off or slide: same string, still ringing, new fret. The
 * swell, the bloom and the caught level all carry on. */
static void voice_slide(voice_t *v, float f, int note) {
    v->note = note;
    v->semi_to = to_semi(f);
    if (v->semi_to < OPEN[v->str]) v->str = pick_string(v->semi_to);
    v->waking = 0;
}

/* The same move, made by fingers. Up to four frets is within a hand's reach,
 * so it's a hammer-on or pull-off: the pitch jumps, the finger checks the
 * string for a moment and leaves a small tap. Further than that, the hand has
 * to travel, so it slides and you hear the frets go by. */
static void voice_finger(voice_t *v, float f, int note, float vel) {
    float to = to_semi(f), far = fabsf(to - v->semi);
    v->sliding = far > 4.5f; v->from = v->semi; v->jit = 1.0f;
    v->settle = 0;
    voice_slide(v, f, note);
    if (!v->sliding) {
        int up = to > v->semi;
        v->semi = to;
        v->touch = up ? 0.55f + 0.3f * vel : 0.75f;
        v->tap = 1.0f; v->tap_g = up ? 0.15f + 0.5f * vel : 0.4f;
    }
}

/* ---- the voice knob ---------------------------------------------------
 * What a player gets by moving the bow along the string, as one sweep. Each
 * stop is a recipe: how loud harmonic k is, in dB under the note itself.
 *   0%   flute     nearly all fundamental
 *   35%  clarinet  odd harmonics; the low even ones all but missing
 *   65%  guitar    what the pickup hears, as measured from the Fender
 *   100% violin    every harmonic, coloured by a wooden body
 */
static float bump(float f, float at, float wide, float db) {
    float x = log2f(f / at) / wide; return db / (1.0f + x * x);
}
static float recipe(int stop, int k, float f, float shape, float bow) {
    float o = 6.0206f * log2f((float)k);                 /* dB for 1/k */
    switch (stop) {
    case 0:  return -2.3f * o;
    case 1:  return -0.85f * o - (k & 1 ? 0.0f : k <= 4 ? 24.0f : k <= 8 ? 14.0f : 6.0f);
    case 2:  return 8.686f * logf(shape) - (0.90f - 0.65f * bow) * o;
    default: return -0.85f * o + bump(f, 290, 0.25f, 4) + bump(f, 500, 0.3f, 4)
                    + bump(f, 1300, 0.4f, -5) + bump(f, 2300, 0.45f, 2);
    }
}
static const float STOP[4]  = { 0.0f, 0.35f, 0.65f, 1.0f };
static const float EDGE[4]  = { 0.8f, 2.0f, 1.5f, 2.3f };  /* how high the bow reaches */
static const float SHINE[4] = { 0.8f, 1.6f, 1.25f, 1.7f }; /* tone knob, in step with it */

/* Every CTRL samples: move the hands, then decide who gets fed. */
static void voice_control(guitar_t *e, voice_t *v) {
    float dt = CTRL / FS;
    float swell_t = v->quick * 0.03f * powf(200.0f, e->swell); /* 30 ms to 6 s */
    v->swell += (1.0f - v->swell) * (1.0f - expf(-2.5f * dt / swell_t));
    /* The bloom comes after the note, not with it: two lags in a row make an
     * S-shaped rise, the way a string gives in to feedback. */
    float lc = 1.0f - expf(-dt / (0.55f + 0.8f * swell_t));
    v->lean0 += (e->harm - v->lean0) * lc;
    v->lean  += (v->lean0 - v->lean) * lc;

    /* --- fretting hand --- */
    {
        float per = 0.018f * powf(6.7f, e->glide);      /* 18 to 120 ms a fret */
        if (v->sliding) {
            /* A hand gets going, hurries through the middle and slows into the
             * note, and no two frets take quite the same time. That unevenness
             * is what makes it frets and not a buzz. */
            float whole = v->semi_to - v->from, p = clampf((v->semi - v->from) / whole, 0, 1);
            float hurry = 0.55f + 0.95f * sinf(3.14159f * clampf(p, 0.02f, 0.98f));
            float step = dt / per * hurry * v->jit, d = v->semi_to - v->semi;
            if (fabsf(d) <= step) { v->semi = v->semi_to; v->sliding = 0; }
            else v->semi += d > 0 ? step : -step;
        }
        float fret = v->semi_to + roundf(v->semi - v->semi_to);
        if (fret != v->fret) {
            if (v->sliding) {               /* the string knocks over a fret */
                e->rng = e->rng * 1664525u + 1013904223u;
                float dice = (e->rng >> 16) / 65536.0f;
                v->jit = 0.75f + 0.5f * dice;
                v->tap = 1.0f; v->tap_g = 0.10f + 0.16f * (1.0f - dice);
                v->touch *= 0.80f + 0.12f * dice;
            }
            v->fret = fret;
        }
        v->at_semi += (fret - v->at_semi) * (1.0f - expf(-dt / 0.005f));
        if (fabsf(fret - v->at_semi) < 0.003f) v->at_semi = fret;
        if (!v->sliding) v->settle++;
    }
    /* skin rubbing along the string: more on the wound low ones */
    float rub = v->sliding ? (v->str < 3 ? 0.050f : 0.022f) : 0.0f;
    v->scrape += (rub - v->scrape) * (1.0f - expf(-dt / 0.02f));
    v->touch += (1.0f - v->touch) * (1.0f - expf(-dt / 0.045f));

    /* the hand holding the string is never perfectly still */
    if (--v->drift_n <= 0) {
        e->rng = e->rng * 1664525u + 1013904223u;
        v->drift_to = ((e->rng >> 16) / 32768.0f - 1.0f) * 2.0f;
        v->drift_n = (int)((0.12f + (e->rng >> 22) / 5000.0f) / dt);
    }
    v->drift  += (v->drift_to - v->drift) * 4.0f * dt;
    v->dcents += (v->drift - v->dcents) * 8.0f * dt;

    /* Vibrato waits until the finger has landed, then grows. It rolls along
     * the string like a classical player's, so it goes both sharp and flat. */
    float vt = v->settle * dt > 0.3f ? clampf(e->vibr + e->wheel, 0, 1.5f) : 0.0f;
    v->vib += (vt - v->vib) * (1.0f - expf(-dt / (vt > v->vib ? 0.45f : 0.05f)));
    v->vph += PI2 * dt * (e->rate + 0.05f * v->drift);
    if (v->vph > PI2) v->vph -= PI2;
    float wob = 0.35f * v->vib * sinf(v->vph) + 0.01f * v->dcents;
    float f_now = to_hz(v->at_semi + e->bend + wob);
    if (fabsf(f_now - v->f0) > v->f0 * 0.00005f) voice_tune(v, f_now);

    /* --- bow hand ---
     * One movement does two things: nearer the pickup is louder AND brighter.
     * Swelling in, leaning on the pad and letting go all move the same hand. */
    if (!v->releasing) v->press += (e->lean_in - v->press) * (1.0f - expf(-dt / 0.06f));
    float bow = v->swell * v->rel * (0.55f + 0.45f * v->press);
    v->bow += (bow - v->bow) * (1.0f - expf(-dt / 0.05f));
    /* tone knob: open for the finger's tap, then rolled back, as the bow
     * people tell you to; pressure opens it again */
    int st = e->voice < STOP[1] ? 0 : e->voice < STOP[2] ? 1 : 2;
    float mixv = clampf((e->voice - STOP[st]) / (STOP[st+1] - STOP[st]), 0, 1);
    float reach = EDGE[st] + mixv * (EDGE[st+1] - EDGE[st]);
    float gloss = SHINE[st] + mixv * (SHINE[st+1] - SHINE[st]);
    float open = clampf(1.0f - v->settle * dt * 3.0f, 0, 1);
    bq_set(&v->knob, 0, clampf(powf(2.0f, 2.4f * (e->bright - 0.5f)), 0.4f, 2.4f) * gloss * (1500.0f + 0.8f * v->f0 + 1100.0f * v->press + 900.0f * open + v->f0 * v->lean), 0.65f, 0);

    /* --- who gets fed ---
     * High ones get less, because a real electronic bow can't reach them; leaning in
     * helps. */
    /* The recipe is heavy on maths and changes slowly: once every 3 ms will do. */
    float *P = v->P, a[NM], sum = 1e-12f;
    if ((v->age & 127) < CTRL) for (int k = 1; k <= v->nm; k++) {
        float f = v->f0 * k;
        P[k] = expf(0.11513f * ((1 - mixv) * recipe(st, k, f, v->shape[k-1], v->bow)
                                   + mixv  * recipe(st + 1, k, f, v->shape[k-1], v->bow)));
        if (k == 1 || P[k] > v->top) v->top = P[k];
    }
    /* Harmonics: the drive moves up to the 2nd vibration and its family, then
     * the 3rd. For a while you hear both, then the new one takes the lead. */
    float h = clampf(v->lean, 0, 1);
    float w2 = h < 0.5f ? h * 2.0f : 2.0f - h * 2.0f;
    float w3 = h < 0.5f ? 0.0f : h * 2.0f - 1.0f;
    float w1 = 1.0f - 0.6f * clampf(h * 2.0f, 0.0f, 1.0f);
    float shine = powf(2.0f, 3.0f * (e->bright - 0.5f));
    float edge = reach * shine * (550.0f + 0.7f * v->f0) * (1.0f + 1.2f * w3) + 600.0f * v->press * v->bow;
    for (int k = 1; k <= v->nm; k++) {
        a[k-1] = w1 * P[k] + (k % 2 ? 0 : w2 * P[k/2]) + (k % 3 ? 0 : w3 * P[k/3]);
        /* One harmonic pokes out in front. It climbs from the 3rd towards the
         * 6th as you lean in, and wanders a little by itself, the way a
         * string's feedback picks a favourite and then changes its mind. */
        float d = k - (2.8f + 2.8f * v->press + 0.35f * v->drift);
        a[k-1] += v->top * 0.55f * h * expf(-d * d * 1.6f);
        /* The bow only feeds the low end. Above the edge, a string's highs are
         * left to die away as they do on a real guitar: holding them up is what
         * buzzes. Leaning in moves the edge up. */
        float q = v->f0 * k / edge; q *= q;
        a[k-1] /= 1.0f + q * q;
        sum += a[k-1] * a[k-1];
    }
    sum = 1.0f / sqrtf(sum);
    float tgt = v->target * 1.414f * e->grab * 1.2f + 1e-6f;

    for (int k = 0; k < v->nm; k++) {
        float have = sqrtf(v->re[k] * v->re[k] + v->im[k] * v->im[k]) + 1e-12f;
        float want = tgt * a[k] * sum;
        if (want < tgt * 0.0005f) want = tgt * 0.0005f;
        /* fade no faster than the Fender did; rise as fast as a bow can push */
        v->gain[k] = clampf(8.0f * logf(want / have), -v->loss[k],
                            v->waking > 0 ? 40.0f : 9.0f) / FS;
        /* a whisper of life, so a new one always has something to grow from */
        if (have < tgt * 0.0004f) v->re[k] += tgt * 0.0005f;
    }
    if ((v->age & 255) < CTRL) voice_body(v);
}

static inline float voice_run(voice_t *v) {
    if (v->waking > 0) v->waking--;
    float tap = 0;
    if (v->tap > 0.001f) {                  /* finger landing on a fret */
        v->nz = v->nz * 1664525u + 1013904223u;
        tap = v->tap * v->tap_g * v->target * 0.10f * ((int32_t)v->nz / 2147483648.0f);
        v->tap *= 0.985f;
    }
    float acc[8] = {0};
    for (int k = 0; k < NM; k += 8)
        for (int j = 0; j < 8; j++) {
            int i = k + j;
            float g = 1.0f + v->gain[i];
            float x = (v->re[i] * v->cr[i] - v->im[i] * v->ci[i]) * g + tap * v->tapn[i] * v->on[i];
            float y = (v->re[i] * v->ci[i] + v->im[i] * v->cr[i]) * g;
            v->re[i] = x; v->im[i] = y; acc[j] += x;
        }
    float x = 0;
    for (int j = 0; j < 8; j++) x += acc[j];
    if (x != x || x > 8 || x < -8) { memset(v->re, 0, sizeof v->re); memset(v->im, 0, sizeof v->im); x = 0; }
    v->age++;

    float t = v->target * 1.414f + 1e-4f, u = x / t, w;
    float amp = v->swell * v->rel * v->touch * (1.0f + 0.6f * v->press);
    /* pickup: the magnet pulls harder as the string comes near, then the coil */
    w = u * (1.0f + 0.03f * clampf(u, -2, 2));
    if (v->scrape > 0.0005f) {
        v->nz = v->nz * 1664525u + 1013904223u;
        float n = (int32_t)v->nz / 2147483648.0f;
        w += v->scrape * (n - v->lastn); v->lastn = n;
    }
    w = bq_run(&v->coil, w);
    /* amp: the harder the string is ringing the more it leans in */
    w = bq_run(&v->knob, w);
    /* Kept clean unless you lean in: a dirty amp makes its own copies of the
     * high harmonics, and those drift against the string's and swirl. */
    float dr = 0.30f + 0.35f * v->press, d = w * amp * dr + 0.06f;
    d = d / sqrtf(1.0f + d * d) - 0.0599f;
    w = d / (0.29f + 0.22f * v->press);
    if (v->releasing) {
        v->rel *= v->rel_coef;
        if (v->rel < 0.0005f) v->active = 0;
    }
    return w * t;
}

/* ---- plugin API -------------------------------------------------------- */

static void *gt_create(const char *dir, const char *cfg) {
    (void)dir; (void)cfg;
    guitar_t *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->grab = 0.8f; e->swell = 0.35f; e->harm = 0.5f; e->pick = 0.0f;
    e->release = 1.5f; e->vibr = 0.3f; e->rate = 5.2f; e->bright = 0.5f; e->voice = 0.65f; e->glide = 0.35f;
    e->rng = 12345;
    /* 12 inch guitar speaker: nothing much below 75 Hz, a thump at 110, a
     * scoop, a bark near 2.8 kHz and a cliff above 5 kHz */
    bq_set(&e->cab[0], 1, 75.0f, 0.8f, 0);
    bq_set(&e->cab[1], 2, 115.0f, 1.0f, 3.0f);
    bq_set(&e->cab[2], 2, 480.0f, 0.8f, -3.0f);
    bq_set(&e->cab[3], 2, 2700.0f, 1.0f, 4.0f);
    bq_set(&e->cab[4], 0, 4900.0f, 0.60f, 0);
    bq_set(&e->cab[5], 0, 4900.0f, 1.30f, 0);
    return e;
}
static void gt_destroy(void *p) { free(p); }

static void gt_render(void *p, int16_t *out, int frames) {
    guitar_t *e = p;
    for (int i = 0; i < frames; i++) {
        if ((++e->tick & (CTRL - 1)) == 0)
            for (int k = 0; k < NVOICE; k++) if (e->v[k].active) voice_control(e, &e->v[k]);
        float o = 0;
        for (int k = 0; k < NVOICE; k++) if (e->v[k].active) o += voice_run(&e->v[k]);
        for (int k = 0; k < 6; k++) o = bq_run(&e->cab[k], o);
        /* soft ceiling above -1.5 dB so nothing can clip hard */
        float a = fabsf(o);
        if (a > 0.84f) { a = 0.84f + 0.16f * tanhf((a - 0.84f) / 0.16f); o = o < 0 ? -a : a; }
        out[2*i] = out[2*i+1] = (int16_t)lrintf(clampf(o, -1.0f, 1.0f) * 32767.0f);
    }
}

static void gt_midi(void *p, const uint8_t *m, int len, int source) {
    guitar_t *e = p;
    if (!e || len < 2) return;
    if (source == MOVE_MIDI_SOURCE_TOUCH) return;
    int st = m[0] & 0xF0, n = m[1] & 0x7F, vel = len > 2 ? m[2] : 0;
    voice_t *v = &e->v[e->cur];
    if (st == 0x90 && vel > 0) {
        for (int i = 0; i < e->nheld; i++) if (e->held[i] == n) {
            memmove(&e->held[i], &e->held[i+1], (e->nheld - i - 1) * sizeof(int)); e->nheld--; break; }
        if (e->nheld == 16) { memmove(e->held, e->held + 1, 15 * sizeof(int)); e->nheld--; }
        e->held[e->nheld++] = n;
        e->lean_in = 0;
        /* Still holding another pad? Then it's a hammer-on. Notes landing
         * together are a chord, not a hammer, so those start fresh. */
        if (e->nheld > 1 && v->active && !v->releasing && v->age > (int)(0.04f * FS))
            voice_finger(v, to_hz(n), n, vel / 127.0f);
        else
            voice_start(e, to_hz(n), n, vel / 127.0f);
    } else if (st == 0x80 || st == 0x90) {
        for (int i = 0; i < e->nheld; i++) if (e->held[i] == n) {
            memmove(&e->held[i], &e->held[i+1], (e->nheld - i - 1) * sizeof(int)); e->nheld--; break; }
        if (v->active && v->note == n && !v->releasing) {
            if (e->nheld > 0) {             /* pull-off, back to the held pad */
                int back = e->held[e->nheld - 1];
                voice_finger(v, to_hz(back), back, 0.6f);
            } else if (!e->hold) voice_release(v, e->release);
        }
    } else if ((st == 0xA0 && n == v->note) || st == 0xD0) {   /* leaning on the pad */
        e->lean_in = (st == 0xA0 ? vel : n) / 127.0f;
    } else if (st == 0xB0 && n == 1) {
        e->wheel = vel / 127.0f;
    } else if (st == 0xE0 && len > 2) {     /* bend, from a wheel or strip */
        e->bend = (((m[2] & 0x7F) << 7 | n) - 8192) / 8192.0f * 2.0f;
    } else if (st == 0xB0 && (n == 120 || n == 123)) {
        e->nheld = 0;
        for (int k = 0; k < NVOICE; k++) voice_release(&e->v[k], 0.1f);
    }
}

static const char *const HOLD[2] = { "While Held", "Until Next Note" };

static void set_one(guitar_t *e, const char *key, const char *val) {
    float v = (float)atof(val);
    if (v != v) return;
    if      (!strcmp(key, "grab"))      e->grab  = clampf(v, 0, 1);
    else if (!strcmp(key, "swell"))     e->swell = clampf(v, 0, 1);
    else if (!strcmp(key, "harmonics")) e->harm  = clampf(v, 0, 1);
    else if (!strcmp(key, "release"))   e->release = clampf(v, 0.1f, 10);
    else if (!strcmp(key, "pick"))      e->pick   = clampf(v, 0, 1);
    else if (!strcmp(key, "tone"))      e->bright = clampf(v, 0, 1);
    else if (!strcmp(key, "voice"))     e->voice  = clampf(v, 0, 1);
    else if (!strcmp(key, "vib_rate"))  e->rate   = clampf(v, 1, 9);
    else if (!strcmp(key, "vibrato"))   e->vibr   = clampf(v, 0, 1);
    else if (!strcmp(key, "glide"))     e->glide  = clampf(v, 0, 1);
    else if (!strcmp(key, "hold")) {
        int h = !strcmp(val, HOLD[1]) || !strcmp(val, "1");
        if (e->hold && !h && e->nheld == 0) voice_release(&e->v[e->cur], e->release);
        e->hold = h;
    }
}
static void gt_set(void *p, const char *key, const char *val) {
    if (!p || !key || !val) return;
    if (strcmp(key, "state")) { set_one(p, key, val); return; }
    static const char *const K[] = { "grab", "swell", "harmonics", "release", "glide", "vibrato", "pick", "tone", "vib_rate", "voice", "hold" };
    for (int i = 0; i < 11; i++) {
        char pat[24]; snprintf(pat, sizeof pat, "\"%s\":", K[i]);
        const char *s = strstr(val, pat);
        if (s) { s += strlen(pat); while (*s == ' ') s++; char one[2] = { *s, 0 };
                 set_one(p, K[i], i == 10 ? one : s); }
    }
}
static int gt_get(void *p, const char *key, char *buf, int n) {
    guitar_t *e = p;
    if (!e || !key || !buf || n < 1) return -1;
    if (!strcmp(key, "grab"))      return snprintf(buf, n, "%.3f", e->grab);
    if (!strcmp(key, "swell"))     return snprintf(buf, n, "%.3f", e->swell);
    if (!strcmp(key, "harmonics")) return snprintf(buf, n, "%.3f", e->harm);
    if (!strcmp(key, "release"))   return snprintf(buf, n, "%.2f", e->release);
    if (!strcmp(key, "pick"))      return snprintf(buf, n, "%.3f", e->pick);
    if (!strcmp(key, "tone"))      return snprintf(buf, n, "%.3f", e->bright);
    if (!strcmp(key, "voice"))     return snprintf(buf, n, "%.3f", e->voice);
    if (!strcmp(key, "vib_rate"))  return snprintf(buf, n, "%.2f", e->rate);
    if (!strcmp(key, "vibrato"))   return snprintf(buf, n, "%.3f", e->vibr);
    if (!strcmp(key, "glide"))     return snprintf(buf, n, "%.3f", e->glide);
    if (!strcmp(key, "hold"))      return snprintf(buf, n, "%s", HOLD[e->hold]);
    if (!strcmp(key, "name"))      return snprintf(buf, n, "Moonbow");
    if (!strcmp(key, "state"))
        return snprintf(buf, n, "{\"grab\":%.4f,\"swell\":%.4f,\"harmonics\":%.4f,"
            "\"pick\":%.4f,\"release\":%.3f,\"vibrato\":%.4f,\"tone\":%.4f,"
            "\"glide\":%.4f,\"vib_rate\":%.3f,\"voice\":%.4f,\"hold\":%d}", e->grab, e->swell, e->harm, e->pick,
            e->release, e->vibr, e->bright, e->glide, e->rate, e->voice, e->hold);
    return -1;
}

static int gt_error(void *p, char *b, int n) { (void)p; (void)b; (void)n; return 0; }

static plugin_api_v2_t api = {
    .api_version = 2,
    .create_instance = gt_create, .destroy_instance = gt_destroy,
    .on_midi = gt_midi, .set_param = gt_set, .get_param = gt_get,
    .get_error = gt_error, .render_block = gt_render,
};
plugin_api_v2_t *move_plugin_init_v2(const host_api_v1_t *host) { (void)host; return &api; }
