/*
 * CE-Net Cinema 3D Addon: Procedural Ambience, Rain, Water, Wind & Mechanical Foley
 * License: MIT
 *
 * 48 kHz stereo float DSP synthesizer designed to blend seamlessly with the
 * v1.5 D-minor darksynth score (`libce_sci_fi_audio.so`).
 *
 * Design guarantees:
 *  - ZERO high-pitch audio whine: every noise/foley voice is shaped through
 *    cascaded warm low-pass filters (cutoff <= 3.8 kHz) plus a gentle master
 *    4.0 kHz warm air roll-off and 28 Hz sub-DC blocker.
 *  - Shared dark hall acoustic space: uses the exact 8-line prime Hadamard FDN
 *    reverb topology (1399..4649 samples) with warm feedback damping so rain,
 *    water, wind, and mechanical foley sit in the same space as the music.
 *  - Harmonic safety: cyber-city wind / turbine drone is tuned subtly in
 *    D minor (D2 73.42 Hz, A2 110.00 Hz, D3 146.83 Hz, F3 174.61 Hz).
 *  - Strictly zero NaNs/Infs and denormal-safe feedback paths.
 *
 * Build on Linux worker:
 *   gcc -O3 -march=native -shared -fPIC ce_ambience_fx.c -lm -o libce_ambience_fx.so
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AMB_SR 48000
#define AMB_TAU 6.2831853071795864769f
#define AMB_MAX_CUTS 256

typedef struct {
    float l, r;
} AmbStereo;

typedef struct {
    float z1, z2;
} Lp2;

typedef struct {
    float b0, b1, b2, b3, b4, b5, b6;
} PinkState;

typedef struct {
    int active;
    float age;
    float dur;
    float freq;
    float phase;
    float pan;
    float amp;
} DropVoice;

/* Exact prime lengths matching v1.5 darksynth hall space (29.1 .. 96.9 ms) */
static const int amb_hall_len[8] = {1399, 1789, 2137, 2557, 3011, 3529, 4093, 4649};

typedef struct {
    float line[8][4649];
    float damp[8];
    float loss[8];
    int pos[8];
} AmbHall;

static inline float amb_clamp(float x, float lo, float hi) {
    if (!isfinite(x)) return 0.f;
    return x < lo ? lo : (x > hi ? hi : x);
}

static inline float amb_quiet(float x) {
    return fabsf(x) < 1.e-20f ? 0.f : x;
}

static inline float amb_rand_signed(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0u) x = 0x6d2b79f5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return (float)(x >> 8) * (1.f / 8388608.f) - 1.f;
}

static inline float amb_rand_u01(uint32_t *state) {
    return 0.5f * (amb_rand_signed(state) + 1.f);
}

static inline float lp_alpha(float hz) {
    hz = amb_clamp(hz, 15.f, 6000.f);
    float w = AMB_TAU * hz / (float)AMB_SR;
    return w / (1.f + w);
}

static inline float lp1_step(float *z, float x, float a) {
    *z = amb_quiet(*z + a * (x - *z));
    return *z;
}

static inline float lp2_step(Lp2 *f, float x, float hz) {
    float a = lp_alpha(hz);
    f->z1 = amb_quiet(f->z1 + a * (x - f->z1));
    f->z2 = amb_quiet(f->z2 + a * (f->z1 - f->z2));
    return f->z2;
}

/* Paul Kellet 7-pole pink noise approximation */
static inline float pink_step(PinkState *p, float white) {
    p->b0 = 0.99886f * p->b0 + white * 0.0555179f;
    p->b1 = 0.99332f * p->b1 + white * 0.0750759f;
    p->b2 = 0.96900f * p->b2 + white * 0.1538520f;
    p->b3 = 0.86650f * p->b3 + white * 0.3104856f;
    p->b4 = 0.55000f * p->b4 + white * 0.5329522f;
    p->b5 = -0.7616f * p->b5 - white * 0.0168980f;
    float out = p->b0 + p->b1 + p->b2 + p->b3 + p->b4 + p->b5 + p->b6 + white * 0.5362f;
    p->b6 = white * 0.115926f;
    return out * 0.11f;
}

static void amb_hall_init(AmbHall *h, float rt60_sec) {
    memset(h, 0, sizeof(*h));
    rt60_sec = amb_clamp(rt60_sec, 0.6f, 5.5f);
    for (int i = 0; i < 8; ++i) {
        float delay_s = (float)amb_hall_len[i] / (float)AMB_SR;
        h->loss[i] = powf(0.001f, delay_s / rt60_sec);
    }
}

/* Normalized 8x8 Walsh-Hadamard FDN step with dark warm damping (< 3.2 kHz) */
static inline AmbStereo amb_hall_step(AmbHall *h, AmbStereo in) {
    float x[8];
    const float damp_k = lp_alpha(2600.f);
    for (int i = 0; i < 8; ++i) {
        int idx = h->pos[i];
        float tapped = h->line[i][idx];
        h->damp[i] = amb_quiet(h->damp[i] + damp_k * (tapped - h->damp[i]));
        x[i] = h->damp[i] * h->loss[i];
    }

    /* Fast 3-stage Walsh-Hadamard transform (normalized by 1/sqrt(8)) */
    float a[8], b[8];
    for (int i = 0; i < 8; i += 2) {
        a[i]     = x[i] + x[i + 1];
        a[i + 1] = x[i] - x[i + 1];
    }
    for (int i = 0; i < 8; i += 4) {
        b[i]     = a[i] + a[i + 2];
        b[i + 1] = a[i + 1] + a[i + 3];
        b[i + 2] = a[i] - a[i + 2];
        b[i + 3] = a[i + 1] - a[i + 3];
    }
    const float inv_sqrt8 = 0.35355339059f;
    float y[8];
    for (int i = 0; i < 4; ++i) {
        y[i]     = (b[i] + b[i + 4]) * inv_sqrt8;
        y[i + 4] = (b[i] - b[i + 4]) * inv_sqrt8;
    }

    /* Inject stereo input asymmetrically across all 8 lines */
    const float in_l = in.l * 0.42f;
    const float in_r = in.r * 0.42f;
    for (int i = 0; i < 8; ++i) {
        float feed = y[i] + ((i & 1) ? in_r : in_l) * ((i & 2) ? -1.f : 1.f);
        h->line[i][h->pos[i]] = amb_quiet(feed);
        if (++h->pos[i] >= amb_hall_len[i]) h->pos[i] = 0;
    }

    float out_l = (x[0] + x[2] - x[4] + x[6]) * 0.46f;
    float out_r = (x[1] - x[3] + x[5] + x[7]) * 0.46f;
    return (AmbStereo){out_l, out_r};
}

static void write_u16_le(FILE *fp, uint16_t v) {
    uint8_t b[2] = {(uint8_t)(v & 0xffu), (uint8_t)((v >> 8) & 0xffu)};
    fwrite(b, 1, 2, fp);
}

static void write_u32_le(FILE *fp, uint32_t v) {
    uint8_t b[4] = {
        (uint8_t)(v & 0xffu),
        (uint8_t)((v >> 8) & 0xffu),
        (uint8_t)((v >> 16) & 0xffu),
        (uint8_t)((v >> 24) & 0xffu)
    };
    fwrite(b, 1, 4, fp);
}

/*
 * Render stereo float32 interleaved buffer [L0, R0, L1, R1, ...].
 * Returns 0 on success, non-zero on invalid arguments.
 */
int amb_render_buffer(
    float *out_lr,
    int total_frames,
    float rain_level,
    float water_level,
    float wind_level,
    float gear_level,
    float rocket_level,
    float reverb_wet,
    const float *cut_times,
    int num_cuts,
    uint32_t seed
) {
    if (!out_lr || total_frames <= 0) return -1;
    if (num_cuts < 0) num_cuts = 0;
    if (num_cuts > AMB_MAX_CUTS) num_cuts = AMB_MAX_CUTS;

    float cuts[AMB_MAX_CUTS];
    for (int i = 0; i < num_cuts; ++i) {
        cuts[i] = (cut_times && isfinite(cut_times[i])) ? cut_times[i] : -10.f;
    }

    rain_level   = amb_clamp(rain_level,   0.f, 2.f);
    water_level  = amb_clamp(water_level,  0.f, 2.f);
    wind_level   = amb_clamp(wind_level,   0.f, 2.f);
    gear_level   = amb_clamp(gear_level,   0.f, 2.f);
    rocket_level = amb_clamp(rocket_level, 0.f, 2.f);
    reverb_wet   = amb_clamp(reverb_wet,   0.f, 1.f);

    uint32_t rng_l = seed ? (seed ^ 0x9e3779b9u) : 0x243f6a88u;
    uint32_t rng_r = seed ? (seed ^ 0x7f4a7c15u) : 0x85a308d3u;
    uint32_t rng_e = seed ? (seed ^ 0xc6ef3720u) : 0x13198a2eu;

    PinkState pink_l = {0}, pink_r = {0};
    float brown_l = 0.f, brown_r = 0.f;
    Lp2 rain_lp_l = {0}, rain_lp_r = {0};
    Lp2 water_lp_l = {0}, water_lp_r = {0};
    Lp2 water_sub_l = {0}, water_sub_r = {0};
    Lp2 wind_lp_l = {0}, wind_lp_r = {0};
    Lp2 rocket_lp_l = {0}, rocket_lp_r = {0};
    Lp2 foley_lp_l = {0}, foley_lp_r = {0};
    Lp2 master_lp_l = {0}, master_lp_r = {0};
    float dc_l = 0.f, dc_r = 0.f;
    const float dc_a = lp_alpha(28.f);

    /* Raindrop voice pool (stochastic soft water/puddle impacts) */
    DropVoice drops[12];
    memset(drops, 0, sizeof(drops));

    /* D-minor subtle turbine/wind phases */
    float ph_d2 = 0.f, ph_a2 = 0.f, ph_d3 = 0.f, ph_f3 = 0.f, ph_sub = 0.f;

    /* Mechanical gear ratchet state */
    float gear_phase = 0.f;
    float gear_env = 0.f;
    float gear_osc = 0.f;
    float gear_freq = 1280.f;
    float gear_pan = 0.f;

    /* Shared v1.5 dark hall reverb */
    AmbHall *hall = (AmbHall *)calloc(1, sizeof(AmbHall));
    if (!hall) return -2;
    amb_hall_init(hall, 2.35f);

    const float inv_sr = 1.f / (float)AMB_SR;
    const float fade_in_s = 0.025f;
    const float fade_out_s = 0.060f;
    const float dur_s = (float)total_frames * inv_sr;

    for (int i = 0; i < total_frames; ++i) {
        float t = (float)i * inv_sr;

        float wl = amb_rand_signed(&rng_l);
        float wr = amb_rand_signed(&rng_r);
        float pl = pink_step(&pink_l, wl);
        float pr = pink_step(&pink_r, wr);

        brown_l = amb_clamp(brown_l * 0.985f + wl * 0.065f, -1.f, 1.f);
        brown_r = amb_clamp(brown_r * 0.985f + wr * 0.065f, -1.f, 1.f);

        float dry_l = 0.f, dry_r = 0.f;
        float send_l = 0.f, send_r = 0.f;

        /* 1. Falling Rain Bed: warm low-pass pink/brown bed + soft stochastic drops */
        if (rain_level > 0.001f) {
            float gust = 0.86f + 0.14f * sinf(AMB_TAU * 0.17f * t + 0.5f)
                               + 0.08f * sinf(AMB_TAU * 0.43f * t + 1.9f);
            float r_cut_l = 2700.f + 550.f * sinf(AMB_TAU * 0.13f * t);
            float r_cut_r = 2850.f + 550.f * cosf(AMB_TAU * 0.11f * t);
            float rl = lp2_step(&rain_lp_l, 0.72f * pl + 0.42f * brown_l, r_cut_l) * gust;
            float rr = lp2_step(&rain_lp_r, 0.72f * pr + 0.42f * brown_r, r_cut_r) * gust;

            /* Spawn ~18 soft raindrop impacts/sec across stereo field */
            if (amb_rand_u01(&rng_e) < (18.f * inv_sr * amb_clamp(rain_level, 0.3f, 1.5f))) {
                for (int v = 0; v < 12; ++v) {
                    if (!drops[v].active) {
                        drops[v].active = 1;
                        drops[v].age = 0.f;
                        drops[v].dur = 0.018f + 0.028f * amb_rand_u01(&rng_e);
                        drops[v].freq = 480.f + 1050.f * amb_rand_u01(&rng_e);
                        drops[v].phase = 0.f;
                        drops[v].pan = -0.82f + 1.64f * amb_rand_u01(&rng_e);
                        drops[v].amp = 0.045f + 0.065f * amb_rand_u01(&rng_e);
                        break;
                    }
                }
            }

            float dl = 0.f, dr = 0.f;
            for (int v = 0; v < 12; ++v) {
                if (!drops[v].active) continue;
                drops[v].age += inv_sr;
                if (drops[v].age >= drops[v].dur) {
                    drops[v].active = 0;
                    continue;
                }
                float u = drops[v].age / drops[v].dur;
                float env = expf(-u * 6.5f) * sinf(u * 3.14159265f);
                /* Subtle upward bubble pitch glide typical of water puddle droplets */
                float inst_hz = drops[v].freq * (1.f + 0.32f * u);
                drops[v].phase += inst_hz * inv_sr;
                if (drops[v].phase >= 1.f) drops[v].phase -= 1.f;
                float sig = sinf(AMB_TAU * drops[v].phase) * env * drops[v].amp;
                float pl_g = 0.5f * (1.f - drops[v].pan);
                float pr_g = 0.5f * (1.f + drops[v].pan);
                dl += sig * pl_g;
                dr += sig * pr_g;
            }

            float gain = 0.42f * rain_level;
            dry_l += (rl + dl) * gain;
            dry_r += (rr + dr) * gain;
            send_l += (rl * 0.45f + dl * 0.85f) * gain;
            send_r += (rr * 0.45f + dr * 0.85f) * gain;
        }

        /* 2. Water & Wet-Street Puddle / Ocean Swell */
        if (water_level > 0.001f) {
            float swell_l = 0.55f + 0.45f * sinf(AMB_TAU * 0.14f * t + 0.2f);
            float swell_r = 0.55f + 0.45f * sinf(AMB_TAU * 0.16f * t + 1.4f);
            float cut_wl = 240.f + 460.f * swell_l * swell_l;
            float cut_wr = 240.f + 460.f * swell_r * swell_r;
            float surf_l = lp2_step(&water_lp_l, 0.55f * pl + 0.65f * brown_l, cut_wl) * swell_l;
            float surf_r = lp2_step(&water_lp_r, 0.55f * pr + 0.65f * brown_r, cut_wr) * swell_r;
            float sub_l = lp2_step(&water_sub_l, brown_l, 88.f) * (0.7f + 0.3f * swell_l);
            float sub_r = lp2_step(&water_sub_r, brown_r, 88.f) * (0.7f + 0.3f * swell_r);
            float gain = 0.48f * water_level;
            dry_l += (surf_l * 0.72f + sub_l * 0.45f) * gain;
            dry_r += (surf_r * 0.72f + sub_r * 0.45f) * gain;
            send_l += surf_l * 0.55f * gain;
            send_r += surf_r * 0.55f * gain;
        }

        /* 3. Atmospheric Cyber-City Wind / D-Minor Turbine Drone */
        if (wind_level > 0.001f) {
            float w_mod = 0.5f + 0.5f * sinf(AMB_TAU * 0.09f * t + 0.7f);
            float wind_cut = 320.f + 980.f * w_mod;
            float wl_n = lp2_step(&wind_lp_l, pl * 0.65f + brown_l * 0.5f, wind_cut);
            float wr_n = lp2_step(&wind_lp_r, pr * 0.65f + brown_r * 0.5f, wind_cut * 1.07f);

            /* Subtle D-minor harmonic turbine bed (D2, A2, D3, F3) */
            ph_d2 += 73.416f * inv_sr;  if (ph_d2 >= 1.f) ph_d2 -= 1.f;
            ph_a2 += 110.000f * inv_sr; if (ph_a2 >= 1.f) ph_a2 -= 1.f;
            ph_d3 += 146.832f * inv_sr; if (ph_d3 >= 1.f) ph_d3 -= 1.f;
            ph_f3 += 174.614f * inv_sr; if (ph_f3 >= 1.f) ph_f3 -= 1.f;

            float drone_l = 0.28f * sinf(AMB_TAU * ph_d2)
                          + 0.14f * sinf(AMB_TAU * ph_a2 + 0.4f)
                          + 0.08f * sinf(AMB_TAU * ph_d3 + 0.3f * sinf(AMB_TAU * 0.21f * t));
            float drone_r = 0.28f * sinf(AMB_TAU * ph_d2 + 0.18f)
                          + 0.14f * sinf(AMB_TAU * ph_a2 - 0.3f)
                          + 0.07f * sinf(AMB_TAU * ph_f3 + 0.4f * cosf(AMB_TAU * 0.19f * t));

            float gain = 0.30f * wind_level;
            dry_l += (wl_n * 0.58f + drone_l * (0.42f + 0.25f * w_mod)) * gain;
            dry_r += (wr_n * 0.58f + drone_r * (0.42f + 0.25f * w_mod)) * gain;
            send_l += (wl_n * 0.65f + drone_l * 0.5f) * gain;
            send_r += (wr_n * 0.65f + drone_r * 0.5f) * gain;
        }

        /* 4. Deep Rocket Rumble (warm sub-bass turbulent thrust) */
        if (rocket_level > 0.001f) {
            ph_sub += 36.708f * inv_sr; /* D1 sub harmonic */
            if (ph_sub >= 1.f) ph_sub -= 1.f;
            float flutter = 0.78f + 0.22f * sinf(AMB_TAU * 7.5f * t + 1.1f * sinf(AMB_TAU * 1.3f * t));
            float rk_l = lp2_step(&rocket_lp_l, brown_l * 1.35f + 0.35f * pl, 175.f) * flutter;
            float rk_r = lp2_step(&rocket_lp_r, brown_r * 1.35f + 0.35f * pr, 185.f) * flutter;
            float sub_d1 = 0.22f * sinf(AMB_TAU * ph_sub) * flutter;
            float gain = 0.52f * rocket_level;
            dry_l += (rk_l + sub_d1) * gain;
            dry_r += (rk_r + sub_d1) * gain;
            send_l += rk_l * 0.30f * gain;
            send_r += rk_r * 0.30f * gain;
        }

        /* 5. Mechanical Gear Clicks (warm pawl/ratchet mechanism) */
        if (gear_level > 0.001f) {
            /* 136 BPM synced 8th-note mechanical cadence (~4.533 Hz) */
            float rate = 4.5333f;
            gear_phase += rate * inv_sr;
            if (gear_phase >= 1.f) {
                gear_phase -= 1.f;
                gear_env = 1.f;
                gear_freq = 920.f + 680.f * amb_rand_u01(&rng_e);
                gear_pan = -0.35f + 0.70f * amb_rand_u01(&rng_e);
            }
            if (gear_env > 0.0005f) {
                gear_osc += gear_freq * inv_sr;
                if (gear_osc >= 1.f) gear_osc -= 1.f;
                float click = (0.72f * sinf(AMB_TAU * gear_osc) + 0.28f * pl) * gear_env * gear_env;
                gear_env *= 0.9942f; /* ~12 ms crisp mechanical tick */
                float g = 0.26f * gear_level;
                float gl = click * g * 0.5f * (1.f - gear_pan);
                float gr = click * g * 0.5f * (1.f + gear_pan);
                dry_l += gl;
                dry_r += gr;
                send_l += gl * 0.75f;
                send_r += gr * 0.75f;
            }
        }

        /* 6. Cut-Synced Whip-Pan Whooshes, Sub-Thumps & Hydraulic Hisses */
        if (num_cuts > 0) {
            float fl_in_l = 0.f, fl_in_r = 0.f;
            float whoosh_cut = 1600.f;
            float thump = 0.f;

            for (int c = 0; c < num_cuts; ++c) {
                float dt = t - cuts[c];
                /* Pre-cut whip-pan whoosh [-0.28s .. +0.18s] */
                if (dt >= -0.28f && dt <= 0.18f) {
                    float u = (dt + 0.28f) / 0.46f;
                    float env = sinf(u * 3.14159265f);
                    env *= env;
                    whoosh_cut = 240.f + 2450.f * env;
                    float pan = (c & 1) ? (1.f - 2.f * u) : (2.f * u - 1.f);
                    float w_sig_l = (0.65f * pl + 0.45f * brown_l) * env * 0.55f * (0.65f - 0.35f * pan);
                    float w_sig_r = (0.65f * pr + 0.45f * brown_r) * env * 0.55f * (0.65f + 0.35f * pan);
                    fl_in_l += w_sig_l;
                    fl_in_r += w_sig_r;
                }
                /* Impact sub-thump right at cut [0.00s .. +0.14s] */
                if (dt >= 0.f && dt <= 0.14f) {
                    float u = dt / 0.14f;
                    float env = expf(-u * 6.0f);
                    float f_hz = 92.f * expf(-u * 1.15f) + 38.f;
                    thump += sinf(AMB_TAU * f_hz * dt) * env * 0.28f;
                }
                /* Hydraulic pressure hiss right after alternating cuts [+0.02s .. +0.26s] */
                if ((c & 1) == 0 && dt >= 0.02f && dt <= 0.26f) {
                    float u = (dt - 0.02f) / 0.24f;
                    float env = expf(-u * 4.2f) * (1.f - expf(-u * 40.f));
                    fl_in_l += pl * env * 0.24f;
                    fl_in_r += pr * env * 0.24f;
                }
            }

            float f_out_l = lp2_step(&foley_lp_l, fl_in_l, whoosh_cut);
            float f_out_r = lp2_step(&foley_lp_r, fl_in_r, whoosh_cut);
            dry_l += f_out_l + thump;
            dry_r += f_out_r + thump;
            send_l += f_out_l * 0.85f;
            send_r += f_out_r * 0.85f;
        }

        /* Shared dark hall reverb return */
        AmbStereo wet = amb_hall_step(hall, (AmbStereo){send_l, send_r});

        float mix_l = dry_l + wet.l * reverb_wet;
        float mix_r = dry_r + wet.r * reverb_wet;

        /* Master warm 4.0 kHz anti-whine roll-off + 28 Hz DC blocker */
        mix_l = lp2_step(&master_lp_l, mix_l, 3900.f);
        mix_r = lp2_step(&master_lp_r, mix_r, 3900.f);
        mix_l -= lp1_step(&dc_l, mix_l, dc_a);
        mix_r -= lp1_step(&dc_r, mix_r, dc_a);

        /* Smooth edge fades */
        float edge = 1.f;
        if (t < fade_in_s) edge = t / fade_in_s;
        if (t > dur_s - fade_out_s) {
            float rem = (dur_s - t) / fade_out_s;
            if (rem < edge) edge = rem;
        }
        edge = amb_clamp(edge, 0.f, 1.f);

        /* Gentle tape soft clip */
        mix_l = tanhf(mix_l * 1.15f) * 0.90f * edge;
        mix_r = tanhf(mix_r * 1.15f) * 0.90f * edge;

        out_lr[2 * i]     = amb_clamp(mix_l, -0.98f, 0.98f);
        out_lr[2 * i + 1] = amb_clamp(mix_r, -0.98f, 0.98f);
    }

    free(hall);
    return 0;
}

/*
 * Render 48 kHz 16-bit PCM stereo WAV file directly to disk.
 * Returns 0 on success.
 */
int amb_render_wav(
    const char *wav_path,
    float duration_s,
    float rain_level,
    float water_level,
    float wind_level,
    float gear_level,
    float rocket_level,
    float reverb_wet,
    const float *cut_times,
    int num_cuts,
    uint32_t seed
) {
    if (!wav_path || !isfinite(duration_s) || duration_s <= 0.05f || duration_s > 600.f) {
        return -1;
    }

    int total_frames = (int)lrintf(duration_s * (float)AMB_SR);
    if (total_frames <= 0) return -1;

    float *buf = (float *)calloc((size_t)total_frames * 2u, sizeof(float));
    if (!buf) return -2;

    int rc = amb_render_buffer(
        buf, total_frames,
        rain_level, water_level, wind_level, gear_level, rocket_level,
        reverb_wet, cut_times, num_cuts, seed
    );
    if (rc != 0) {
        free(buf);
        return rc;
    }

    FILE *fp = fopen(wav_path, "wb");
    if (!fp) {
        free(buf);
        return -3;
    }

    uint32_t data_bytes = (uint32_t)total_frames * 4u; /* stereo * 16-bit */
    fwrite("RIFF", 1, 4, fp);
    write_u32_le(fp, 36u + data_bytes);
    fwrite("WAVE", 1, 4, fp);
    fwrite("fmt ", 1, 4, fp);
    write_u32_le(fp, 16u);
    write_u16_le(fp, 1u);               /* PCM */
    write_u16_le(fp, 2u);               /* stereo */
    write_u32_le(fp, (uint32_t)AMB_SR); /* 48000 Hz */
    write_u32_le(fp, (uint32_t)AMB_SR * 4u);
    write_u16_le(fp, 4u);               /* block align */
    write_u16_le(fp, 16u);              /* bits per sample */
    fwrite("data", 1, 4, fp);
    write_u32_le(fp, data_bytes);

    int16_t chunk[2048];
    int pos = 0;
    while (pos < total_frames) {
        int n = total_frames - pos;
        if (n > 1024) n = 1024;
        for (int k = 0; k < n; ++k) {
            float l = amb_clamp(buf[2 * (pos + k)], -1.f, 1.f);
            float r = amb_clamp(buf[2 * (pos + k) + 1], -1.f, 1.f);
            chunk[2 * k]     = (int16_t)lrintf(l * 32767.f);
            chunk[2 * k + 1] = (int16_t)lrintf(r * 32767.f);
        }
        fwrite(chunk, sizeof(int16_t), (size_t)(n * 2), fp);
        pos += n;
    }

    fclose(fp);
    free(buf);
    return 0;
}
