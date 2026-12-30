/*
 * CE cinema v1.5 | D minor | 48 kHz stereo
 * One sample clock drives the score, transport, kick key and space returns.
 * The shader's legacy SFX entry point embeds this same mixer in cue-only mode.
 */
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

#define SR 48000
#define TAU 6.2831853071795864769f
#define BLOCK 2048

typedef struct { float l, r; } Stereo;

static inline float limit(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static inline float ease(float x) {
    x = limit(x, 0.f, 1.f);
    return x*x*(3.f - 2.f*x);
}

static inline float noise(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return (float)(x >> 8) * (1.f / 8388608.f) - 1.f;
}

/* Keep silent effects and feedback tails out of the CPU's subnormal path. */
static inline float quiet(float x) {
    return fabsf(x) < 1.e-20f ? 0.f : x;
}

static inline float lp(float *z, float x, float k) {
    *z = quiet(*z + k*(x - *z));
    return *z;
}

static inline float advance(float *phase, float hz) {
    *phase += hz * (1.f / SR);
    if (*phase >= 1.f) *phase -= 1.f;
    return *phase;
}

/* PolyBLEP across the saw reset, before any nonlinear stages. */
static inline float saw(float *phase, float hz) {
    float p = advance(phase, hz), dp = hz * (1.f / SR);
    float v = 1.f - 2.f*p;
    if (p < dp) {
        float a = p/dp - 1.f;
        v -= a*a;
    } else if (p > 1.f - dp) {
        float a = (p - 1.f)/dp + 1.f;
        v += a*a;
    }
    return v;
}

/* Asymmetric valve, parallel reflected fold and a soft tape ceiling.
 * The wet fold stays below the fundamental even on hard downbeats. */
static inline float drive(float x, float grit) {
    float hot = x * (1.45f + 1.65f*grit);
    float tube = tanhf(hot * (hot >= 0.f ? 1.15f : .91f));
    float fold = limit(hot, -2.6f, 2.6f);
    fold = 2.f*limit(fold, -1.f, 1.f) - fold;
    return tanhf(1.29f*tube + .39f*grit*fold);
}

/* Trapezoidal four-stage ladder. Each pole contributes G*x + (1-G)*z.
 * Solve the feedback loop at the current sample, with DC gain compensation.
 * All nonlinear drive is upstream. Resonance stays well below self-oscillation. */
typedef struct { float z[4], dc; } Ladder;

static inline float ladder(Ladder *f, float x, float hz, float resonance) {
    float g = tanf((.5f*TAU / SR)*hz);
    float G = g/(1.f + g), G2 = G*G;
    float memory = (1.f - G)*(f->z[3] + G*(f->z[2] + G*(f->z[1] + G*f->z[0])));
    x = ((1.f + resonance)*x - resonance*memory)/(1.f + resonance*G2*G2);
    for (int j = 0; j < 4; ++j) {
        float v = (x - f->z[j])*G;
        x = f->z[j] + v;
        f->z[j] = quiet(x + v);
    }
    return x - lp(&f->dc, x, .00157f);  /* remove valve bias at 12 Hz */
}

/* Fractional, oppositely clocked BBD taps. Keep a solid mono image in dry. */
typedef struct { float buf[1024], input; unsigned pos; } Chorus;

static inline float bbd_tap(const Chorus *c, float delay) {
    unsigned n = (unsigned)delay;
    unsigned a = (c->pos - n) & 1023u;
    return c->buf[a] + (delay - n)*(c->buf[(a-1u) & 1023u] - c->buf[a]);
}

static inline Stereo chorus(Chorus *c, float v, float lfo, float amount) {
    c->buf[c->pos] = lp(&c->input, v, .255f);
    float l = bbd_tap(c, 573.f + 116.f*lfo);
    float r = bbd_tap(c, 623.f - 116.f*lfo);
    c->pos = (c->pos + 1u) & 1023u;
    float mid = (1.f - .58f*amount)*v;
    return (Stereo){mid + amount*l, mid + amount*r};
}

/* Prime lengths, 29.1 to 96.9 ms. A length-dependent loss gives every
 * path the same low-frequency RT60. The normalized Hadamard adds no gain. */
static const int hall_length[8] = {1399, 1789, 2137, 2557, 3011, 3529, 4093, 4649};
typedef struct {
    float line[8][4649], damp[8], loss[8];
    int pos[8];
} Hall;

static inline Stereo hall_step(Hall *hall, Stereo in) {
    float x[8];
    for (int k = 0; k < 8; ++k) {
        float read = hall->line[k][hall->pos[k]];
        x[k] = lp(&hall->damp[k], read, .23033f); /* 2 kHz on every pass */
    }
    for (int span = 1; span < 8; span *= 2) {
        for (int base = 0; base < 8; base += 2*span) {
            for (int j = base; j < base + span; ++j) {
                float a = x[j], b = x[j+span];
                x[j] = a + b;
                x[j+span] = a - b;
            }
        }
    }
    const float norm = .35355339f;
    for (int k = 0; k < 8; ++k) {
        float send = (k & 1) ? in.r : in.l;
        if (k == 2 || k == 5 || k == 6) send = -send;
        hall->line[k][hall->pos[k]] = .5f*send + norm*hall->loss[k]*x[k];
        if (++hall->pos[k] == hall_length[k]) hall->pos[k] = 0;
    }
    return (Stereo){x[3]*norm, x[6]*norm};
}

/* Short plate diffusion with a separate snare gate. Its tail can close
 * without ever truncating the long hall or the ping-pong repeats. */
typedef struct { float z[887]; int p; } Diffuser;

static inline float diffuse(Diffuser *d, float x, int length) {
    float read = d->z[d->p];
    float y = read - .66f*x;
    d->z[d->p] = quiet(x + .66f*y);
    if (++d->p == length) d->p = 0;
    return y;
}

typedef struct {
    Hall hall;
    Diffuser plate[2][4];
    float tape[2][SR + 64], low[2], hp[2];
    int pos, delay[2];
} Room;

static void room_setup(Room *room, float beat) {
    for (int k = 0; k < 8; ++k)
        room->hall.loss[k] = powf(.001f, hall_length[k]/(4.85f*SR));
    room->delay[0] = (int)lroundf(.75f*beat*SR);
    room->delay[1] = (int)lroundf(beat*SR);
}

static inline Stereo space(Room *room, Stereo send, float snare, float gate, float drift) {
    const int size = SR + 64;
    static const int taps[2][4] = {{149, 283, 491, 809}, {181, 337, 523, 887}};
    float plate[2], tape[2];
    send.l -= lp(&room->hp[0], send.l, .01365f);
    send.r -= lp(&room->hp[1], send.r, .01365f);
    for (int c = 0; c < 2; ++c) {
        float p = snare;
        for (int j = 0; j < 4; ++j)
            p = diffuse(&room->plate[c][j], p, taps[c][j]);
        plate[c] = p*gate;
        float offset = room->delay[c] + (c ? -drift : drift);
        int n = (int)offset, at = room->pos - n;
        if (at < 0) at += size;
        float *buf = room->tape[c];
        float delayed = buf[at] + (offset - n)*(buf[at ? at-1 : size-1] - buf[at]);
        tape[c] = lp(&room->low[c], delayed, .184f);
    }
    room->tape[0][room->pos] = tanhf(send.l + .43f*tape[1]);
    room->tape[1][room->pos] = tanhf(send.r + .43f*tape[0]);
    if (++room->pos == size) room->pos = 0;
    send.l += .34f*tape[0] + .23f*plate[0];
    send.r += .34f*tape[1] + .23f*plate[1];
    Stereo hall = hall_step(&room->hall, send);
    return (Stereo){.77f*hall.l + .49f*tape[0] + .86f*plate[0],
                    .77f*hall.r + .49f*tape[1] + .86f*plate[1]};
}

/* Cues use sample indices. Sort once so overlapping, unsorted cuts work
 * without scanning every event per sample or allocating whole-film stems. */
enum CueType { BOOM, GLITCH, CIPHER, REVERSE, TOM };
typedef struct {
    int start, length;
    enum CueType kind;
    float hz, pan;
    uint32_t seed;
} Cue;

typedef struct {
    Cue *data;
    size_t count, first;
} Cues;

static int cue_order(const void *a, const void *b) {
    const Cue *x = a, *y = b;
    return x->start - y->start;
}

static int valid_times(const float *times, int count, float duration) {
    if (count < 0 || (count && !times)) return 0;
    for (int i = 0; i < count; ++i)
        if (!(times[i] >= 0.f && times[i] <= duration)) return 0;
    return 1;
}

static void add_cue(Cues *q, float start, float length, enum CueType type,
                    float hz, float pan) {
    uint32_t seed = 0x9E3779B9u * (uint32_t)(q->count + 1);
    q->data[q->count++] = (Cue){(int)lroundf(start*SR), (int)lroundf(length*SR),
                                type, hz, pan, seed};
}

static inline Stereo cues_at(Cues *q, int i, float *sweep) {
    Stereo sum = {0};
    while (q->first < q->count) {
        Cue *e = &q->data[q->first];
        if (e->start + e->length > i) break;
        ++q->first;
    }
    for (size_t k = q->first; k < q->count; ++k) {
        Cue *e = &q->data[k];
        int j = i - e->start;
        if (j < 0) break;
        if (j >= e->length) continue;
        float t = j*(1.f/SR), p = (float)j/e->length;
        float a = TAU*e->hz*t, n = noise(&e->seed), v;
        switch (e->kind) {
        case BOOM: {
            /* The fundamental stays on D1 under a falling drum skin. */
            float skin = sinf(2.f*a + 4.5f*(1.f - expf(-36.f*t)));
            v = (.73f*sinf(a) + .36f*skin*expf(-7.f*t)
                 + .51f*n*expf(-52.f*t))*expf(-4.9f*t);
            *sweep += .8f*expf(-9.f*t);
            break;
        }
        case TOM:
            v = (.43f*sinf(a + 3.1f*(1.f - expf(-31.f*t)))
                 + .16f*n*expf(-66.f*t))*expf(-15.f*t);
            *sweep += .26f*(1.f-p);
            break;
        case GLITCH: {
            /* Four held tape splices in a dotted sixteenth, all on one root. */
            float held = TAU*e->hz*(float)(j - j%23)/SR;
            float chop = ((int)(p*8.f) & 1) ? .13f : 1.f;
            v = (.27f*sinf(held) + .13f*sinf(2.f*held) + .31f*n)*chop*(1.f-p);
            *sweep += chop*(1.f-p);
            break;
        }
        case CIPHER:
            v = (.095f*sinf(a) + .052f*sinf(3.f*a) + .11f*n)*expf(-67.f*t);
            *sweep += .42f*(1.f-p);
            break;
        default: {
            /* The tape opens onto a fixed D2/A1 dyad right at the edit. */
            float rise = p*p*p;
            v = (.21f*sinf(a) + .12f*sinf(TAU*55.f*t) + .63f*n)*rise;
            *sweep += rise;
            break;
        }
        }
        float attack = e->kind == CIPHER ? .0008f : .0025f;
        v *= ease(t/attack)*ease((e->length-j)/(.009f*SR));
        sum.l += v*(1.f - e->pan);
        sum.r += v*(1.f + e->pan);
    }
    return sum;
}

/* Sub, pair of detuned bass saws, four pairs of strings, three bows.
 * Only the upper bass hits the BBD, leaving the bottom octave centered. */
typedef struct {
    float sub, bass[2], pad[4][2], lead[3], sub_hz, lead_hz;
    float bow, vowel, duck, snare_low, hat_low, fx_sweep, articulation;
    uint32_t rng;
    Ladder growl, strings, brass, effects[2], drums;
    Chorus bass_bbd, pad_bbd, lead_bbd;
} Band;

typedef struct {
    float beat, bass, fx, grit, wet;
    int cue_only;
} Mix;

typedef struct { Stereo dry, send; float snare, gate, duck, drift; } Frame;

/* Dm - Bbmaj7 - Cadd9 - A7. The low common tones carry across the edits. */
static const float roots[4] = {36.71f, 29.14f, 32.70f, 55.f};
static const float upper[4] = {73.42f, 58.27f, 65.41f, 110.f};
static const float chord[4][4] = {
    {73.42f, 110.f, 146.83f, 174.61f},
    {87.31f, 116.54f, 146.83f, 220.f},
    {98.f, 130.81f, 146.83f, 164.81f},
    {82.41f, 110.f, 138.59f, 196.f}
};

/* A held D, a short lift to F and a long A. Answer with a falling third,
 * leave a breath, then lean back into D through the dominant. Each number
 * is one eighth, tied repetitions never restart the bow or oscillator. */
static const float motif[32] = {
    146.83f,146.83f,146.83f,174.61f, 220.f,220.f,220.f,164.81f,
    146.83f,146.83f,146.83f,174.61f, 220.f,220.f,174.61f,0.f,
    196.f,196.f,196.f,164.81f, 261.63f,261.63f,196.f,196.f,
    220.f,220.f,220.f,164.81f, 164.81f,0.f,277.18f,277.18f
};

static inline float kick_at(float t, float grit) {
    /* Integrate the bend analytically. The tail lands on F1. */
    float phase = TAU*(43.65f*t + (92.f/43.f)*(1.f-expf(-43.f*t)));
    float attack = ease(t/.0018f);
    return tanhf((1.85f+.52f*grit)*sinf(phase))*attack*expf(-10.2f*t);
}

static inline Frame music(Band *b, const Mix *m, Stereo fx, float sweep,
                          float t, float left, double clock, float beat, int end_beat) {
    int beat_no = (int)clock;
    float phase = (float)(clock - beat_no);
    float elapsed = phase*beat;
    int final = beat_no >= end_beat;
    int bar = final ? 0 : (beat_no >> 2) & 3;
    float at_end = final ? (float)(clock - end_beat)*beat : 0.f;
    float arc = .5f - .5f*cosf((TAU/16.f)*((beat_no & 15) + phase));
    float wow = sinf(TAU*.49f*t), flutter = sinf(TAU*5.73f*t);
    float speed = 1.f + .00194f*wow + .00059f*flutter;
    float lfo = sinf(TAU*.63f*t + .31f*wow);
    float pulse = sinf(TAU*.37f*t + 1.2f);
    float noise_sample = noise(&b->rng);
    float release = ease((left-.095f)/.46f);
    float fade = ease(t/.071f)*release;
    float drum_time = final ? at_end : elapsed;
    float kick_gain = m->cue_only ? 0.f : m->beat;
    float kick = kick_at(drum_time, m->grit)*.53f*kick_gain;
    if (!final) kick *= ease((beat - elapsed)/.014f);
    float key = limit(kick_gain,0.f,1.f)*expf(-drum_time/.118f);
    float duck = lp(&b->duck, key, .012f);
    float pump = 1.f - .83f*duck;

    /* Backbeat skin at D3. Three short noise flams and an offbeat swish
     * replace the bright metallic cymbal layer. */
    float snare = 0.f, gate = 0.f;
    if ((beat_no & 1) && !final) {
        float body = sinf(TAU*146.83f*elapsed + 5.2f*(1.f-expf(-34.f*elapsed)));
        float hit = elapsed < .033f ? .63f + expf(-250.f*fmodf(elapsed,.011f)) : .7f;
        float hiss = noise_sample - lp(&b->snare_low, noise_sample, .057f);
        snare = .52f*body*expf(-22.f*elapsed) + 1.6f*hit*hiss*expf(-11.f*elapsed);
        snare *= ease(elapsed/.0012f)*ease((.235f-elapsed)/.05f);
        gate = ease((.64f-phase)/.135f);
    }
    float swish = noise_sample - lp(&b->hat_low, noise_sample, .135f);
    if (phase >= .5f && !final) {
        float u = (phase - .5f)*beat;
        swish *= .32f*ease(u/.0015f)*expf(-32.f*u);
    } else swish = 0.f;
    float drums = .37f*kick_gain*ladder(&b->drums, drive(snare + swish, m->grit),
                                         2340.f, .62f);

    /* A syncopated sixteenth envelope on a held root. No re-trigger clicks. */
    static const float accent[16] = {
        .69f,.45f,1.f,.31f, .58f,.91f,.74f,.17f,
        .7f,.36f,.96f,.86f, .63f,.93f,.58f,.29f
    };
    float sub_hz = lp(&b->sub_hz, roots[bar], .0048f);
    float sub = sinf(TAU*advance(&b->sub, sub_hz));
    float bass_hz = upper[bar]*speed;
    float saw_a = saw(&b->bass[0], bass_hz*.997f);
    float saw_b = saw(&b->bass[1], bass_hz*1.003f);
    float pos = phase*4.f;
    int step = (int)pos;
    float u = pos - step;
    float pluck = accent[(beat_no & 3)*4 + (step & 3)]*ease(u/.043f)*expf(-2.8f*u);
    if (final) pluck = ease(at_end/.004f)*expf(-6.f*at_end);
    pluck = lp(&b->articulation, pluck, .019f);
    float cutoff = 180.f + 670.f*limit(.79f*pluck + .15f*arc + .16f*duck, 0.f, 1.f);
    float grit = ladder(&b->growl, drive(.68f*saw_a + .32f*saw_b,m->grit), cutoff, 1.57f);
    Stereo bass = chorus(&b->bass_bbd, grit, pulse, .19f);
    float bass_gain = fade*pump*m->bass;
    float sub_gain = (.208f + .065f*pluck)*bass_gain;
    float grit_gain = (.135f + .12f*pluck)*bass_gain;
    if (m->cue_only) {
        sub_gain = .106f*fade*(.73f-.27f*cosf(TAU*phase));
        grit_gain = .055f*fade;
    }
    bass.l *= grit_gain;
    bass.r *= grit_gain;

    float strings = 0.f;
    for (int k = 0; k < 4; ++k) {
        float f = chord[bar][k]*speed;
        float a = saw(&b->pad[k][0], f*(.9947f + .0005f*k));
        float d = saw(&b->pad[k][1], f*(1.004f + .0006f*k));
        strings += .143f*a + .117f*d;
    }
    float pad = ladder(&b->strings, drive(strings, m->grit), 450.f + 950.f*arc, 1.06f);
    Stereo pad_pair = chorus(&b->pad_bbd, pad, lfo, .48f);
    float pad_gain = (m->cue_only ? 0.f : .218f)*m->fx*fade*(1.f-.72f*duck);
    pad_pair.l *= pad_gain;
    pad_pair.r *= pad_gain;

    int eighth = (beat_no & 15)*2 + (phase >= .5f);
    float note = final ? 146.83f : motif[eighth];
    float bow = lp(&b->bow, note ? 1.f : 0.f, note ? .00038f : .00051f);
    if (note) lp(&b->lead_hz, note, .00148f);
    float vibrato = .0043f*bow*sinf(TAU*4.32f*t + .36f*pulse);
    float f = b->lead_hz*speed*(1.f+vibrato);
    float core = saw(&b->lead[0], f);
    float low = saw(&b->lead[1], f*.994f);
    float high = saw(&b->lead[2], f*1.0053f);
    float bowed = .46f*core + .19f*low + .19f*high + .29f*sinf(TAU*b->lead[0]);
    float breath = .5f - .5f*cosf((TAU/4.f)*((beat_no & 3) + phase));
    float vowel = lp(&b->vowel, bow*(.67f*breath + .33f*arc), .00043f);
    float brass = ladder(&b->brass, drive(bowed, m->grit), 600.f + 1250.f*vowel, 1.21f);
    Stereo lead = chorus(&b->lead_bbd, brass, -pulse, .32f);
    float lead_gain = (m->cue_only ? 0.f : .194f)*m->fx*bow*fade*
                      (.76f + .24f*breath)*(1.f-.51f*duck);
    lead.l *= lead_gain;
    lead.r *= lead_gain;

    float open = lp(&b->fx_sweep, limit(sweep,0.f,1.f), .004f);
    float fx_cut = 1200.f + 1200.f*open;
    fx.l = .305f*m->fx*ladder(&b->effects[0], drive(fx.l,m->grit), fx_cut, .92f);
    fx.r = .305f*m->fx*ladder(&b->effects[1], drive(fx.r,m->grit), fx_cut, .92f);

    float center = kick + drums + sub*sub_gain;
    float room_mid = .24f*kick + .78f*drums + .13f*sub*sub_gain;
    Frame frame;
    frame.dry.l = center + bass.l + pad_pair.l + lead.l + fx.l;
    frame.dry.r = center + bass.r + pad_pair.r + lead.r + fx.r;
    frame.send.l = room_mid + .48f*bass.l + .86f*pad_pair.l + .82f*lead.l + .93f*fx.l;
    frame.send.r = room_mid + .48f*bass.r + .86f*pad_pair.r + .82f*lead.r + .93f*fx.r;
    frame.snare = drums*gate;
    frame.gate = gate;
    frame.duck = duck;
    frame.drift = 12.f*wow + 1.38f*flutter;
    return frame;
}

/* Valve/DC cleanup, tape saturation and two damped poles at 3.2 kHz.
 * The parallel one-pole blend shelves the remaining top down another 4 dB. */
typedef struct { float dc, a, b, shelf; } Tape;

static inline float master(Tape *s, float x) {
    x -= lp(&s->dc, x, .00104f);
    x = tanhf(1.34f*x);
    x = lp(&s->a, x, .3422f);
    x = lp(&s->b, x, .3422f);
    return .63f*x + .37f*lp(&s->shelf, x, .3422f);
}

static void write_u32_le(FILE *f, uint32_t v) {
    uint8_t b[4] = { v & 0xFF, (v >> 8) & 0xFF, (v >> 16) & 0xFF, (v >> 24) & 0xFF };
    fwrite(b, 1, 4, f);
}

static void write_u16_le(FILE *f, uint16_t v) {
    uint8_t b[2] = { v & 0xFF, (v >> 8) & 0xFF };
    fwrite(b, 1, 2, f);
}

static int render_mix(
    const char *out_wav, float duration_s, float bpm, Mix mix,
    const float *impact_times, int n_impacts,
    const float *glitch_times, int n_glitches,
    const float *tick_times, int n_ticks,
    const float *whoosh_times, int n_whooshes
) {
    if (!out_wav || !(duration_s > 0.f && duration_s <= 3600.f) ||
        !(bpm >= 60.f && bpm <= 200.f) || !isfinite(mix.beat) ||
        !isfinite(mix.bass) || !isfinite(mix.fx) || !isfinite(mix.grit) ||
        !isfinite(mix.wet) ||
        !valid_times(impact_times, n_impacts, duration_s) ||
        !valid_times(glitch_times, n_glitches, duration_s) ||
        !valid_times(tick_times, n_ticks, duration_s) ||
        !valid_times(whoosh_times, n_whooshes, duration_s)) return -1;

    int frames = (int)lround((double)duration_s*SR);
    if (frames < 1) return -1;
    mix.beat = limit(mix.beat, 0.f, 3.f);
    mix.bass = limit(mix.bass, 0.f, 3.f);
    mix.fx = limit(mix.fx, 0.f, 3.f);
    mix.grit = limit(mix.grit, 0.f, 1.f);
    mix.wet = limit(mix.wet, 0.f, 1.f);
    float beat = 60.f/bpm;
    double rate = (double)bpm/(60.0*SR);
    /* Both film lengths end on a tonic, with a little room left for decay. */
    int end_beat = (int)floor((duration_s - .75)*bpm/60.);
    if (end_beat < 1) end_beat = 1;

    uint64_t count = 4ull*n_impacts + n_glitches + n_ticks + n_whooshes;
    if (count > SIZE_MAX/sizeof(Cue)) return -2;
    Cues cues = {0};
    if (count) {
        cues.data = calloc((size_t)count, sizeof(Cue));
        if (!cues.data) return -2;
    }
    const float toms[3] = {87.31f, 73.42f, 55.f};
    const float tones[4] = {73.42f, 55.f, 87.31f, 73.42f};
    for (int k = 0; k < n_impacts; ++k) {
        float cut = impact_times[k];
        if (cut > .8f*beat) {
            for (int j = 0; j < 3; ++j)
                add_cue(&cues, cut - .25f*(3-j)*beat, .23f, TOM, toms[j], .38f*(j-1));
        }
        add_cue(&cues, cut, .84f, BOOM, 36.71f, 0.f);
    }
    for (int k = 0; k < n_glitches; ++k)
        add_cue(&cues, glitch_times[k], .375f*beat, GLITCH, tones[k&3], k&1 ? .4f : -.4f);
    for (int k = 0; k < n_ticks; ++k)
        add_cue(&cues, tick_times[k], .065f, CIPHER, tones[k&3], .095f*((k%7)-3));
    for (int k = 0; k < n_whooshes; ++k)
        add_cue(&cues, whoosh_times[k] - 1.25f*beat, 1.25f*beat + .009f, REVERSE, 73.42f, 0.f);
    if (cues.count > 1) qsort(cues.data, cues.count, sizeof(Cue), cue_order);

    Room *room = calloc(1, sizeof(Room));
    if (!room) { free(cues.data); return -2; }
    room_setup(room, beat);
    FILE *f = fopen(out_wav, "wb");
    if (!f) { free(room); free(cues.data); return -3; }
    uint32_t bytes = (uint32_t)frames * 4u;
    fwrite("RIFF", 1, 4, f); write_u32_le(f, 36 + bytes);
    fwrite("WAVEfmt ", 1, 8, f); write_u32_le(f, 16);
    write_u16_le(f, 1); write_u16_le(f, 2); write_u32_le(f, SR);
    write_u32_le(f, SR*4); write_u16_le(f, 4); write_u16_le(f, 16);
    fwrite("data", 1, 4, f); write_u32_le(f, bytes);

    Band band = {.sub_hz = 36.71f, .lead_hz = 146.83f, .rng = 0xce151326u};
    Tape left = {0}, right = {0};
    uint8_t pcm[BLOCK*4];
    int rc = 0;
    for (int i = 0; i < frames; ++i) {
        float t = (float)i/SR, remaining = (float)(frames-1-i)/SR;
        float sweep = 0.f;
        Stereo fx = cues_at(&cues, i, &sweep);
        Frame s = music(&band, &mix, fx, sweep, t, remaining, i*rate, beat, end_beat);
        Stereo wet = space(room, s.send, s.snare, s.gate, s.drift);
        float return_gain = mix.wet*(1.f - .79f*s.duck);
        float l = master(&left, s.dry.l + return_gain*wet.l);
        float r = master(&right, s.dry.r + return_gain*wet.r);
        if (!isfinite(l) || !isfinite(r)) { rc = -5; break; }
        float edge = 31600.f*ease(remaining/.237f)*ease(t/.002f);
        uint16_t a = (uint16_t)(int16_t)(l*edge);
        uint16_t b = (uint16_t)(int16_t)(r*edge);
        int n = i % BLOCK;
        pcm[4*n] = (uint8_t)a; pcm[4*n + 1] = (uint8_t)(a >> 8);
        pcm[4*n + 2] = (uint8_t)b; pcm[4*n + 3] = (uint8_t)(b >> 8);
        if (n == BLOCK-1 || i == frames-1) {
            size_t len = (size_t)n+1;
            if (fwrite(pcm, 4, len, f) != len) { rc = -4; break; }
        }
    }
    if (ferror(f)) rc = -4;
    if (fclose(f)) rc = -4;
    free(cues.data);
    free(room);
    return rc;
}

#ifndef CE_EMBED_SFX
int rack_render_scifi_wav(
    const char *out_wav,
    float duration_s,
    float bpm,
    float beat_drive,
    float bass_drive,
    float fx_drive,
    float crunch_amt,
    float reverb_mix,
    const float *impact_times, int n_impacts,
    const float *glitch_times, int n_glitches,
    const float *tick_times, int n_ticks,
    const float *whoosh_times, int n_whooshes
) {
    Mix mix = {beat_drive, bass_drive, fx_drive, crunch_amt, reverb_mix, 0};
    return render_mix(out_wav, duration_s, bpm, mix, impact_times, n_impacts,
                      glitch_times, n_glitches, tick_times, n_ticks, whoosh_times, n_whooshes);
}
#endif
