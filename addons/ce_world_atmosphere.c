/*
 * CE-Net Cinema 3D Addon: Full 3D Modelled City Atmosphere, Water Reflections,
 * Perspective Rain & Ripples, Lively 3D Background Crowds/Drones & Motion Cuts.
 * License: MIT
 *
 * Operates directly on tightly packed Cairo ARGB32 framebuffers (`uint32_t *argb`,
 * 0xAARRGGBB on little-endian) matching `ce_cinema_3d_raster.c` ABI.
 *
 * Build on Linux worker:
 *   gcc -O3 -march=native -shared -fPIC ce_world_atmosphere.c -lm -o libce_world_atmosphere.so
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define ATMO_TAU 6.2831853071795864769f

static inline float a_clamp(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}

static inline int a_clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline uint32_t hash_u32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static inline float hash_f01(uint32_t x) {
    return (float)(hash_u32(x) & 0x00ffffffu) * (1.f / 16777215.f);
}

static inline void unpack_rgb(uint32_t c, float *r, float *g, float *b) {
    *r = (float)((c >> 16) & 255u);
    *g = (float)((c >> 8) & 255u);
    *b = (float)(c & 255u);
}

static inline uint32_t pack_rgb(float r, float g, float b) {
    uint32_t ir = (uint32_t)a_clamp(r + 0.5f, 0.f, 255.f);
    uint32_t ig = (uint32_t)a_clamp(g + 0.5f, 0.f, 255.f);
    uint32_t ib = (uint32_t)a_clamp(b + 0.5f, 0.f, 255.f);
    return 0xff000000u | (ir << 16) | (ig << 8) | ib;
}

static inline void blend_px(uint32_t *argb, int w, int h, int x, int y,
                            float sr, float sg, float sb, float alpha) {
    if (x < 0 || x >= w || y < 0 || y >= h || alpha <= 0.001f) return;
    alpha = a_clamp(alpha, 0.f, 1.f);
    uint32_t *p = &argb[(size_t)y * (size_t)w + (size_t)x];
    float dr, dg, db;
    unpack_rgb(*p, &dr, &dg, &db);
    float inv = 1.f - alpha;
    *p = pack_rgb(dr * inv + sr * alpha, dg * inv + sg * alpha, db * inv + sb * alpha);
}

static inline void add_px(uint32_t *argb, int w, int h, int x, int y,
                          float sr, float sg, float sb, float alpha) {
    if (x < 0 || x >= w || y < 0 || y >= h || alpha <= 0.001f) return;
    uint32_t *p = &argb[(size_t)y * (size_t)w + (size_t)x];
    float dr, dg, db;
    unpack_rgb(*p, &dr, &dg, &db);
    *p = pack_rgb(dr + sr * alpha, dg + sg * alpha, db + sb * alpha);
}

static void fill_rect_alpha(uint32_t *argb, int w, int h,
                            int x0, int y0, int x1, int y1,
                            float r, float g, float b, float alpha) {
    x0 = a_clampi(x0, 0, w);
    x1 = a_clampi(x1, 0, w);
    y0 = a_clampi(y0, 0, h);
    y1 = a_clampi(y1, 0, h);
    if (x0 >= x1 || y0 >= y1 || alpha <= 0.001f) return;
    if (alpha >= 0.999f) {
        uint32_t col = pack_rgb(r, g, b);
        for (int y = y0; y < y1; ++y) {
            uint32_t *row = &argb[(size_t)y * (size_t)w];
            for (int x = x0; x < x1; ++x) row[x] = col;
        }
        return;
    }
    float inv = 1.f - alpha;
    float ar = r * alpha, ag = g * alpha, ab = b * alpha;
    for (int y = y0; y < y1; ++y) {
        uint32_t *row = &argb[(size_t)y * (size_t)w];
        for (int x = x0; x < x1; ++x) {
            uint32_t d = row[x];
            float dr = (float)((d >> 16) & 255u);
            float dg = (float)((d >> 8) & 255u);
            float db = (float)(d & 255u);
            row[x] = pack_rgb(dr * inv + ar, dg * inv + ag, db * inv + ab);
        }
    }
}

static void draw_glow_disc(uint32_t *argb, int w, int h,
                           float cx, float cy, float radius,
                           float r, float g, float b, float strength) {
    int x0 = a_clampi((int)floorf(cx - radius), 0, w - 1);
    int x1 = a_clampi((int)ceilf(cx + radius), 0, w - 1);
    int y0 = a_clampi((int)floorf(cy - radius), 0, h - 1);
    int y1 = a_clampi((int)ceilf(cy + radius), 0, h - 1);
    float inv_r2 = 1.f / (radius * radius + 1.e-4f);
    for (int y = y0; y <= y1; ++y) {
        float dy = (float)y - cy;
        for (int x = x0; x <= x1; ++x) {
            float dx = (float)x - cx;
            float d2 = (dx * dx + dy * dy) * inv_r2;
            if (d2 >= 1.f) continue;
            float k = (1.f - d2);
            add_px(argb, w, h, x, y, r, g, b, k * k * strength);
        }
    }
}

static void draw_line_add(uint32_t *argb, int w, int h,
                          float x0, float y0, float x1, float y1,
                          float r, float g, float b, float alpha, int thick) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    float dist = hypotf(dx, dy);
    int steps = (int)ceilf(dist);
    if (steps < 1) steps = 1;
    if (steps > 4096) steps = 4096;
    for (int i = 0; i <= steps; ++i) {
        float u = (float)i / (float)steps;
        int ix = (int)lrintf(x0 + dx * u);
        int iy = (int)lrintf(y0 + dy * u);
        float taper = 0.25f + 0.75f * u;
        if (thick <= 1) {
            add_px(argb, w, h, ix, iy, r, g, b, alpha * taper);
        } else {
            int rad = thick / 2;
            for (int oy = -rad; oy <= rad; ++oy) {
                for (int ox = -rad; ox <= rad; ++ox) {
                    float fall = (ox == 0 && oy == 0) ? 1.f : 0.48f;
                    add_px(argb, w, h, ix + ox, iy + oy, r, g, b, alpha * taper * fall);
                }
            }
        }
    }
}

static void draw_line_blend(uint32_t *argb, int w, int h,
                            float x0, float y0, float x1, float y1,
                            float r, float g, float b, float alpha, int thick) {
    float dx = x1 - x0;
    float dy = y1 - y0;
    int steps = (int)ceilf(hypotf(dx, dy));
    if (steps < 1) steps = 1;
    if (steps > 2048) steps = 2048;
    int rad = thick > 1 ? thick / 2 : 0;
    for (int i = 0; i <= steps; ++i) {
        float u = (float)i / (float)steps;
        int ix = (int)lrintf(x0 + dx * u);
        int iy = (int)lrintf(y0 + dy * u);
        for (int oy = -rad; oy <= rad; ++oy) {
            for (int ox = -rad; ox <= rad; ++ox) {
                blend_px(argb, w, h, ix + ox, iy + oy, r, g, b, alpha);
            }
        }
    }
}

/*
 * 1. Full 3D Parallax Layered City Skyline with Lit Windows, Roof Beacons,
 *    Skybridges, Volumetric Neon Light Shafts & Atmospheric Depth Fog.
 */
void atmo_draw_3d_city_skyline(
    uint32_t *argb,
    int w,
    int h,
    float t,
    float cam_yaw,
    uint32_t accent_rgb,
    float fog_density
) {
    if (!argb || w < 16 || h < 16) return;
    fog_density = a_clamp(fog_density, 0.f, 1.f);

    float ar, ag, ab;
    unpack_rgb(accent_rgb, &ar, &ag, &ab);
    /* Secondary warm amber complement for architectural window contrast */
    float wr_c = 255.f, wg_c = 178.f, wb_c = 76.f;

    int horizon_y = (int)(h * 0.62f);

    /* Base dark atmospheric night sky gradient + horizon haze */
    for (int y = 0; y < h; ++y) {
        float v = (float)y / (float)h;
        float horiz_glow = expf(-fabsf(v - 0.60f) * 7.5f);
        float sr = 6.f + 14.f * v + (ar * 0.14f + 16.f) * horiz_glow * (0.45f + 0.55f * fog_density);
        float sg = 10.f + 18.f * v + (ag * 0.15f + 22.f) * horiz_glow * (0.45f + 0.55f * fog_density);
        float sb = 20.f + 28.f * v + (ab * 0.18f + 34.f) * horiz_glow * (0.45f + 0.55f * fog_density);
        uint32_t col = pack_rgb(sr, sg, sb);
        uint32_t *row = &argb[(size_t)y * (size_t)w];
        for (int x = 0; x < w; ++x) row[x] = col;
    }

    /* Volumetric diagonal neon light shafts rising behind city layers */
    for (int s = 0; s < 5; ++s) {
        float base_x = (0.12f + 0.19f * (float)s) * (float)w + sinf(t * (0.28f + 0.07f * s) + cam_yaw * 1.4f + (float)s) * (w * 0.06f);
        float tilt = -0.22f + 0.11f * (float)s + 0.06f * sinf(t * 0.35f + (float)s * 1.7f);
        float half_w = (float)w * (0.025f + 0.014f * (float)(s & 1));
        float cr = (s & 1) ? wr_c : ar;
        float cg = (s & 1) ? wg_c : ag;
        float cb = (s & 1) ? wb_c : ab;
        for (int y = 0; y < horizon_y; ++y) {
            float vy = 1.f - (float)y / (float)horizon_y;
            float cx = base_x + tilt * (float)(horizon_y - y);
            float bw = half_w * (0.65f + 0.95f * vy);
            float vert_fade = (1.f - vy * 0.85f) * (0.06f + 0.08f * fog_density);
            int x0 = a_clampi((int)(cx - bw), 0, w - 1);
            int x1 = a_clampi((int)(cx + bw), 0, w - 1);
            for (int x = x0; x <= x1; ++x) {
                float u = 1.f - fabsf((float)x - cx) / (bw + 1.f);
                add_px(argb, w, h, x, y, cr, cg, cb, u * u * vert_fade);
            }
        }
    }

    /* 3 parallax 3D depth layers: 0=far mega-towers, 1=mid city, 2=near foreground skyline */
    const int layer_counts[3] = {26, 20, 14};
    const float parallax[3]   = {0.18f, 0.42f, 0.78f};
    const float base_fog[3]   = {0.64f, 0.34f, 0.11f};

    for (int layer = 0; layer < 3; ++layer) {
        int count = layer_counts[layer];
        float span = (float)w * 1.55f;
        float shift = fmodf(cam_yaw * 240.f * parallax[layer] + t * 4.5f * parallax[layer], span);
        if (shift < 0.f) shift += span;

        float fog_k = a_clamp(base_fog[layer] * (0.55f + 0.65f * fog_density), 0.f, 0.88f);
        float fog_r = 16.f + ar * 0.16f;
        float fog_g = 26.f + ag * 0.18f;
        float fog_b = 44.f + ab * 0.22f;

        int prev_cx = -9999, prev_top = horizon_y;

        for (int i = 0; i < count; ++i) {
            uint32_t seed = (uint32_t)(layer * 997 + i * 131 + 17);
            float u_pos = ((float)i + 0.15f + 0.55f * hash_f01(seed + 1u)) / (float)count;
            float bx_f = u_pos * span - shift;
            if (bx_f < -span * 0.2f) bx_f += span;
            if (bx_f > (float)w + span * 0.2f) bx_f -= span;

            float bw_f = (float)w * (layer == 0 ? (0.032f + 0.040f * hash_f01(seed + 2u))
                                   : layer == 1 ? (0.042f + 0.052f * hash_f01(seed + 2u))
                                                : (0.055f + 0.068f * hash_f01(seed + 2u)));
            float bh_f = (float)h * (layer == 0 ? (0.14f + 0.34f * hash_f01(seed + 3u))
                                   : layer == 1 ? (0.12f + 0.30f * hash_f01(seed + 3u))
                                                : (0.09f + 0.25f * hash_f01(seed + 3u)));

            int x0 = (int)bx_f;
            int bw = (int)bw_f;
            int top_y = horizon_y - (int)bh_f;
            int bot_y = horizon_y + (int)((float)h * (0.02f * (float)layer));

            if (x0 + bw + 40 < 0 || x0 - 40 >= w) {
                prev_cx = -9999;
                continue;
            }

            /* 3D perspective side-face bevel width based on screen offset from center */
            float screen_offset = ((bx_f + bw_f * 0.5f) - (float)w * 0.5f) / ((float)w * 0.5f);
            int side_w = (int)a_clamp(fabsf(screen_offset) * bw_f * 0.34f + (float)(3 + layer * 2), 3.f, 36.f);

            /* Front face base color blended with atmospheric depth fog */
            float br = (11.f + 9.f * (float)layer) * (1.f - fog_k) + fog_r * fog_k;
            float bg = (17.f + 12.f * (float)layer) * (1.f - fog_k) + fog_g * fog_k;
            float bb = (29.f + 16.f * (float)layer) * (1.f - fog_k) + fog_b * fog_k;

            /* Side face darker/cooler for solid 3D box volume */
            float sr = br * 0.66f + ar * 0.03f;
            float sg = bg * 0.68f + ag * 0.04f;
            float sb = bb * 0.74f + ab * 0.06f;

            fill_rect_alpha(argb, w, h, x0, top_y, x0 + bw, bot_y, br, bg, bb, 1.f);
            if (screen_offset >= 0.f) {
                fill_rect_alpha(argb, w, h, x0 - side_w, top_y + 4, x0, bot_y, sr, sg, sb, 1.f);
            } else {
                fill_rect_alpha(argb, w, h, x0 + bw, top_y + 4, x0 + bw + side_w, bot_y, sr, sg, sb, 1.f);
            }

            /* Stepped architectural crown / roof mechanical penthouse */
            if (hash_f01(seed + 4u) > 0.42f && bw > 24) {
                int cw = bw / 2;
                int ch = 10 + (int)(20.f * hash_f01(seed + 5u));
                int cx0 = x0 + (bw - cw) / 2;
                fill_rect_alpha(argb, w, h, cx0, top_y - ch, cx0 + cw, top_y, br * 0.92f, bg * 0.95f, bb * 1.02f, 1.f);
                /* Antenna spire + pulsing aviation beacon */
                if (hash_f01(seed + 6u) > 0.45f) {
                    int sx = cx0 + cw / 2;
                    int sh = 14 + (int)(28.f * hash_f01(seed + 7u));
                    fill_rect_alpha(argb, w, h, sx, top_y - ch - sh, sx + 2, top_y - ch,
                                    br + 24.f, bg + 30.f, bb + 40.f, 0.85f);
                    float pulse = 0.35f + 0.65f * powf(0.5f + 0.5f * sinf(t * 2.8f + (float)i * 1.3f), 3.f);
                    float br_c = (i % 3 == 0) ? ar : 255.f;
                    float bg_c = (i % 3 == 0) ? ag : 72.f;
                    float bb_c = (i % 3 == 0) ? ab : 64.f;
                    draw_glow_disc(argb, w, h, (float)sx + 0.5f, (float)(top_y - ch - sh),
                                   4.f + 4.f * pulse, br_c, bg_c, bb_c, 0.72f * pulse * (1.f - fog_k * 0.5f));
                }
            }

            /* Crisp rooftop neon cornice trim on select towers */
            if (hash_f01(seed + 8u) > 0.52f) {
                float tr = (i & 1) ? ar : wr_c;
                float tg = (i & 1) ? ag : wg_c;
                float tb = (i & 1) ? ab : wb_c;
                fill_rect_alpha(argb, w, h, x0 + 2, top_y + 2, x0 + bw - 2, top_y + 4,
                                tr, tg, tb, 0.68f * (1.f - fog_k * 0.6f));
            }

            /* Lit pulsing window grid on front face */
            int win_step_x = (layer == 0) ? 7 : (layer == 1 ? 9 : 12);
            int win_step_y = (layer == 0) ? 8 : (layer == 1 ? 11 : 14);
            int win_w = (layer == 0) ? 3 : (layer == 1 ? 4 : 6);
            int win_h = (layer == 0) ? 3 : (layer == 1 ? 4 : 5);
            for (int wy = top_y + 10; wy < bot_y - 10; wy += win_step_y) {
                uint32_t row_h = hash_u32(seed ^ (uint32_t)(wy * 31));
                int is_strip = (row_h & 7u) == 0u;
                for (int wx = x0 + 5; wx < x0 + bw - win_w - 4; wx += win_step_x) {
                    uint32_t wh = hash_u32(seed ^ (uint32_t)(wx * 17 + wy * 53));
                    float prob = is_strip ? 0.78f : 0.34f;
                    if (hash_f01(wh) > prob) continue;
                    float flicker = 0.78f + 0.22f * sinf(t * (0.7f + 1.8f * hash_f01(wh + 3u)) + (float)(wh & 63u));
                    float wr, wg, wb;
                    uint32_t palette = wh % 5u;
                    if (palette == 0u || palette == 1u) {
                        wr = ar; wg = ag; wb = ab;
                    } else if (palette == 2u) {
                        wr = wr_c; wg = wg_c; wb = wb_c;
                    } else {
                        wr = 198.f; wg = 228.f; wb = 248.f;
                    }
                    float a = (0.35f + 0.48f * flicker) * (1.f - fog_k * 0.68f);
                    fill_rect_alpha(argb, w, h, wx, wy, wx + win_w, wy + win_h, wr, wg, wb, a);
                }
            }

            /* Elevated skybridge connecting adjacent mid/near towers with moving light pod */
            int cur_cx = x0 + bw / 2;
            if (layer >= 1 && prev_cx > -500 && (cur_cx - prev_cx) > 35 && (cur_cx - prev_cx) < (int)(w * 0.24f)) {
                if (hash_f01(seed + 11u) > 0.52f) {
                    int bridge_y = (top_y > prev_top ? top_y : prev_top) + 26 + (int)(36.f * hash_f01(seed + 12u));
                    if (bridge_y < horizon_y - 24) {
                        fill_rect_alpha(argb, w, h, prev_cx, bridge_y, cur_cx, bridge_y + 5,
                                        br * 0.85f, bg * 0.88f, bb * 0.94f, 0.92f);
                        fill_rect_alpha(argb, w, h, prev_cx, bridge_y + 1, cur_cx, bridge_y + 2,
                                        ar, ag, ab, 0.45f * (1.f - fog_k));
                        float pod_u = fmodf(t * (0.28f + 0.14f * (float)layer) + hash_f01(seed + 13u), 1.f);
                        float pod_x = (float)prev_cx + pod_u * (float)(cur_cx - prev_cx);
                        draw_glow_disc(argb, w, h, pod_x, (float)bridge_y + 2.f, 5.f,
                                       wr_c, wg_c, wb_c, 0.72f * (1.f - fog_k * 0.5f));
                    }
                }
            }
            prev_cx = cur_cx;
            prev_top = top_y;
        }

        /* Layer-separating low-lying neon mist band near skyline base */
        int mist_top = horizon_y - (int)(h * (0.075f - 0.015f * (float)layer));
        for (int y = mist_top; y < horizon_y + 6 && y < h; ++y) {
            if (y < 0) continue;
            float u = (float)(y - mist_top) / (float)(horizon_y + 6 - mist_top + 1);
            float ma = u * u * (0.22f + 0.24f * fog_density);
            uint32_t *row = &argb[(size_t)y * (size_t)w];
            float inv = 1.f - ma;
            for (int x = 0; x < w; ++x) {
                float dr, dg, db;
                unpack_rgb(row[x], &dr, &dg, &db);
                row[x] = pack_rgb(dr * inv + fog_r * ma, dg * inv + fog_g * ma, db * inv + fog_b * ma);
            }
        }
    }
}

/*
 * 2. Animated 3D Perspective Rippling Water Plane with Neon Skyline Reflections
 *    & Moving Specular Wave Crests.
 */
void atmo_draw_water_surface(
    uint32_t *argb,
    int w,
    int h,
    float t,
    float horizon_ratio,
    float wave_amp,
    uint32_t base_rgb,
    uint32_t spec_rgb
) {
    if (!argb || w < 16 || h < 16) return;
    horizon_ratio = a_clamp(horizon_ratio, 0.25f, 0.90f);
    wave_amp = a_clamp(wave_amp, 0.f, 4.f);

    int hy = (int)((float)h * horizon_ratio);
    int water_h = h - hy;
    if (water_h <= 2) return;

    float br, bg, bb, sr, sg, sb;
    unpack_rgb(base_rgb, &br, &bg, &bb);
    unpack_rgb(spec_rgb, &sr, &sg, &sb);

    /* Snapshot sky/city above horizon for safe distorted mirror sampling */
    size_t sky_px = (size_t)hy * (size_t)w;
    uint32_t *sky_copy = (uint32_t *)malloc(sky_px * sizeof(uint32_t));
    if (!sky_copy) return;
    memcpy(sky_copy, argb, sky_px * sizeof(uint32_t));

    for (int y = hy; y < h; ++y) {
        float v = (float)(y - hy) / (float)water_h; /* 0 at horizon .. 1 at bottom */
        float z = 1.f / (v + 0.065f);              /* perspective depth */
        float fresnel = 0.52f + 0.34f * (1.f - v);
        uint32_t *dst = &argb[(size_t)y * (size_t)w];

        /* Row-level wave phase terms */
        float w1_p = z * 1.45f - t * 3.1f;
        float w2_p = z * 2.80f + t * 2.2f;

        for (int x = 0; x < w; ++x) {
            float nx = ((float)x - (float)w * 0.5f) / ((float)w * 0.5f);
            float wave = sinf(w1_p + nx * 6.5f) * 0.55f
                       + sinf(w2_p - nx * 13.0f + sinf(t * 1.1f + nx * 3.f)) * 0.30f
                       + cosf(z * 5.2f - t * 4.4f + nx * 21.f) * 0.15f;

            float disp_x = wave * wave_amp * (3.f + 16.f * v);
            float disp_y = wave * wave_amp * (2.f + 8.f * v);

            int sx = a_clampi((int)lrintf((float)x + disp_x), 0, w - 1);
            int sy = a_clampi((int)lrintf((float)hy - (float)(y - hy) * 1.18f + disp_y), 0, hy - 1);

            float rr, rg, rb;
            unpack_rgb(sky_copy[(size_t)sy * (size_t)w + (size_t)sx], &rr, &rg, &rb);

            /* Darken deep water and mix Fresnel reflection */
            float depth_tint = 0.52f + 0.48f * (1.f - v);
            float cr = br * (1.f - fresnel * 0.72f) * depth_tint + rr * fresnel * 0.78f;
            float cg = bg * (1.f - fresnel * 0.72f) * depth_tint + rg * fresnel * 0.80f;
            float cb = bb * (1.f - fresnel * 0.72f) * depth_tint + rb * fresnel * 0.86f;

            /* Moving specular wave crests */
            float crest = a_clamp(wave * 0.9f - 0.58f, 0.f, 1.f);
            float glint = crest * crest * (0.28f + 0.62f * v) * (0.55f + 0.45f * wave_amp);
            cr += sr * glint;
            cg += sg * glint;
            cb += sb * glint;

            dst[x] = pack_rgb(cr, cg, cb);
        }
    }

    /* Crisp glowing horizon water-edge seam */
    fill_rect_alpha(argb, w, h, 0, hy - 1, w, hy + 2, sr, sg, sb, 0.24f);
    free(sky_copy);
}

/*
 * 3. 3D Perspective Depth-Layered Rain Streaks + Expanding Elliptical Puddle Ripples.
 */
void atmo_draw_rain_and_ripples(
    uint32_t *argb,
    int w,
    int h,
    float t,
    float intensity,
    float wind_x,
    float water_y_ratio,
    uint32_t tint_rgb
) {
    if (!argb || w < 16 || h < 16 || intensity <= 0.001f) return;
    intensity = a_clamp(intensity, 0.f, 2.f);
    water_y_ratio = a_clamp(water_y_ratio, 0.30f, 0.95f);

    float tr, tg, tb;
    unpack_rgb(tint_rgb, &tr, &tg, &tb);
    int water_y = (int)((float)h * water_y_ratio);

    /* Subtle wet mist shimmer over lower wet street / water surface */
    for (int y = water_y; y < h; ++y) {
        float v = (float)(y - water_y) / (float)(h - water_y + 1);
        float sheen = 0.045f * intensity * (0.4f + 0.6f * sinf((float)y * 0.35f - t * 6.f));
        if (sheen <= 0.f) continue;
        uint32_t *row = &argb[(size_t)y * (size_t)w];
        for (int x = 0; x < w; ++x) {
            float dr, dg, db;
            unpack_rgb(row[x], &dr, &dg, &db);
            row[x] = pack_rgb(dr + tr * sheen * v, dg + tg * sheen * v, db + tb * sheen * v);
        }
    }

    /* 3 perspective depth bands of falling rain: far subtle -> near fast bright */
    const int base_drops[3] = {260, 170, 85};
    const float speeds[3]   = {520.f, 940.f, 1520.f};
    const float lengths[3]  = {14.f, 26.f, 44.f};
    const float alphas[3]   = {0.16f, 0.28f, 0.44f};
    const int thicks[3]     = {1, 1, 2};

    for (int band = 0; band < 3; ++band) {
        int n = (int)((float)base_drops[band] * intensity);
        float spd = speeds[band] * ((float)h / 720.f);
        float len = lengths[band] * ((float)h / 720.f);
        float slant = wind_x * len * 0.45f;

        for (int i = 0; i < n; ++i) {
            uint32_t s = (uint32_t)(band * 4099 + i * 73 + 911);
            float sx0 = hash_f01(s + 1u) * (float)(w + 200) - 100.f;
            float sy0 = hash_f01(s + 2u) * (float)(h + 120);
            float spd_j = spd * (0.82f + 0.36f * hash_f01(s + 3u));

            float x = fmodf(sx0 + t * spd_j * wind_x * 0.38f, (float)(w + 200));
            if (x < 0.f) x += (float)(w + 200);
            x -= 100.f;
            float y = fmodf(sy0 + t * spd_j, (float)(h + 120)) - 60.f;

            draw_line_add(argb, w, h, x - slant, y - len, x, y,
                          tr, tg, tb, alphas[band] * a_clamp(intensity, 0.4f, 1.3f), thicks[band]);
        }
    }

    /* Expanding concentric perspective-foreshortened puddle ripples */
    int num_ripples = (int)(36.f * intensity);
    if (num_ripples > 80) num_ripples = 80;
    for (int i = 0; i < num_ripples; ++i) {
        uint32_t s = (uint32_t)(i * 293 + 5011);
        float period = 0.75f + 0.70f * hash_f01(s + 1u);
        float phase = fmodf(t + hash_f01(s + 2u) * period, period);
        float u = phase / period; /* 0..1 expansion */

        float depth = hash_f01(s + 3u); /* 0=near horizon, 1=foreground */
        float cy = (float)water_y + (0.04f + 0.92f * depth * depth) * (float)(h - water_y);
        float cx = (0.04f + 0.92f * hash_f01(s + 4u)) * (float)w;

        float max_rx = (10.f + 38.f * depth) * ((float)w / 1280.f);
        float rx = (2.f + u * max_rx);
        float ry = rx * (0.16f + 0.14f * depth);
        float fade = (1.f - u) * (1.f - u) * 0.58f * a_clamp(intensity, 0.5f, 1.4f);

        int segs = 28 + (int)(20.f * depth);
        for (int k = 0; k < segs; ++k) {
            float ang = ATMO_TAU * (float)k / (float)segs;
            int px = (int)lrintf(cx + cosf(ang) * rx);
            int py = (int)lrintf(cy + sinf(ang) * ry);
            add_px(argb, w, h, px, py, tr, tg, tb, fade);
            /* Secondary trailing inner ring */
            if (u > 0.22f) {
                int px2 = (int)lrintf(cx + cosf(ang) * rx * 0.62f);
                int py2 = (int)lrintf(cy + sinf(ang) * ry * 0.62f);
                add_px(argb, w, h, px2, py2, tr, tg, tb, fade * 0.45f);
            }
        }
        /* Tiny vertical crown splash right at raindrop impact */
        if (u < 0.16f) {
            float sp_h = (1.f - u / 0.16f) * (5.f + 9.f * depth);
            draw_line_add(argb, w, h, cx, cy, cx - 2.f, cy - sp_h, tr, tg, tb, 0.65f, 1);
            draw_line_add(argb, w, h, cx, cy, cx + 2.f, cy - sp_h * 0.85f, tr, tg, tb, 0.55f, 1);
        }
    }
}

/*
 * 4. Lively Animated 3D-Projected Background Characters (Walking Stride +
 *    Glowing Visors + Wet Reflections) and Orbiting Micro-Drones with Trails.
 */
void atmo_draw_bg_crowd_and_drones(
    uint32_t *argb,
    int w,
    int h,
    float t,
    int count,
    float street_y_ratio,
    uint32_t accent_rgb
) {
    if (!argb || w < 16 || h < 16 || count <= 0) return;
    if (count > 96) count = 96;
    street_y_ratio = a_clamp(street_y_ratio, 0.45f, 0.94f);

    float ar, ag, ab;
    unpack_rgb(accent_rgb, &ar, &ag, &ab);
    float wr = 255.f, wg = 180.f, wb = 76.f;
    float street_y = (float)h * street_y_ratio;

    /* Subtle dark promenade ledge / street curb so walking crowd is grounded */
    fill_rect_alpha(argb, w, h, 0, (int)street_y - 3, w, (int)street_y + 4, 14.f, 22.f, 34.f, 0.62f);
    fill_rect_alpha(argb, w, h, 0, (int)street_y - 1, w, (int)street_y + 1, ar, ag, ab, 0.25f);

    /* Walkers sorted back-to-front by deterministic depth lane */
    for (int i = 0; i < count; ++i) {
        uint32_t s = (uint32_t)(i * 613 + 77);
        float depth = (float)i / (float)(count > 1 ? count - 1 : 1); /* 0=far .. 1=near */
        float dir = (i & 1) ? 1.f : -1.f;
        float speed = (22.f + 54.f * depth) * (0.75f + 0.5f * hash_f01(s + 1u));
        float span = (float)w + 180.f;
        float x = fmodf(hash_f01(s + 2u) * span + dir * t * speed, span);
        if (x < 0.f) x += span;
        x -= 90.f;

        float foot_y = street_y + (depth - 0.35f) * ((float)h * 0.08f);
        float fig_h = ((float)h * 0.048f) * (0.65f + 0.85f * depth);
        float stride_ph = t * (4.6f + 2.4f * depth) + hash_f01(s + 3u) * ATMO_TAU;
        float swing = sinf(stride_ph);
        float bob = fabsf(cosf(stride_ph)) * fig_h * 0.035f;

        float hip_y = foot_y - fig_h * 0.46f - bob;
        float sh_y  = foot_y - fig_h * 0.80f - bob;
        float hd_y  = foot_y - fig_h * 0.92f - bob;
        int thick = (depth > 0.6f) ? 3 : 2;

        float shade = 14.f + 16.f * depth;
        float alpha = 0.72f + 0.25f * depth;

        /* Wet puddle reflection smear directly below feet */
        fill_rect_alpha(argb, w, h,
                        (int)(x - fig_h * 0.14f), (int)foot_y + 1,
                        (int)(x + fig_h * 0.14f), (int)(foot_y + fig_h * 0.45f),
                        10.f, 16.f, 26.f, 0.28f * depth);

        /* Swinging legs */
        float leg_dx = swing * fig_h * 0.22f * dir;
        draw_line_blend(argb, w, h, x, hip_y, x + leg_dx, foot_y, shade, shade + 6.f, shade + 14.f, alpha, thick);
        draw_line_blend(argb, w, h, x, hip_y, x - leg_dx, foot_y, shade * 0.8f, shade + 2.f, shade + 10.f, alpha, thick);

        /* Torso / cyberpunk trenchcoat silhouette */
        int tw = (int)a_clamp(fig_h * 0.13f, 2.f, 12.f);
        fill_rect_alpha(argb, w, h, (int)x - tw, (int)sh_y, (int)x + tw, (int)hip_y + 2,
                        shade, shade + 8.f, shade + 18.f, alpha);

        /* Swinging arms */
        float arm_dx = -swing * fig_h * 0.17f * dir;
        draw_line_blend(argb, w, h, x, sh_y + 2.f, x + arm_dx, hip_y + 2.f,
                        shade + 4.f, shade + 10.f, shade + 20.f, alpha * 0.9f, thick > 2 ? 2 : 1);

        /* Head + glowing cyber visor facing walk direction */
        int hr = (int)a_clamp(fig_h * 0.085f, 2.f, 8.f);
        fill_rect_alpha(argb, w, h, (int)x - hr, (int)hd_y - hr, (int)x + hr, (int)hd_y + hr,
                        shade + 4.f, shade + 10.f, shade + 20.f, alpha);
        float vr = (i % 3 == 0) ? wr : ar;
        float vg = (i % 3 == 0) ? wg : ag;
        float vb = (i % 3 == 0) ? wb : ab;
        float vx = x + dir * (float)hr * 0.65f;
        draw_glow_disc(argb, w, h, vx, hd_y, 2.2f + 2.0f * depth, vr, vg, vb, 0.78f);

        /* Glowing neon umbrella canopy on ~25% of rainy-night pedestrians */
        if ((i % 4) == 0 && depth > 0.35f) {
            float umb_r = fig_h * 0.28f;
            float umb_y = hd_y - fig_h * 0.15f;
            draw_line_blend(argb, w, h, x - umb_r, umb_y + 4.f, x + umb_r, umb_y + 4.f,
                            vr * 0.45f, vg * 0.45f, vb * 0.45f, 0.75f, 2);
            draw_line_add(argb, w, h, x - umb_r, umb_y + 3.f, x + umb_r, umb_y + 3.f,
                          vr, vg, vb, 0.42f, 1);
        }
    }

    /* Orbiting micro-drones weaving above the skyline with smooth light trails */
    int num_drones = 4 + (count / 6);
    if (num_drones > 14) num_drones = 14;
    for (int d = 0; d < num_drones; ++d) {
        uint32_t s = (uint32_t)(d * 1009 + 333);
        float freq_x = 0.24f + 0.18f * hash_f01(s + 1u);
        float freq_y = 0.41f + 0.25f * hash_f01(s + 2u);
        float ph_x = hash_f01(s + 3u) * ATMO_TAU;
        float ph_y = hash_f01(s + 4u) * ATMO_TAU;
        float base_y = (0.18f + 0.38f * hash_f01(s + 5u)) * (float)h;
        float amp_y = (0.04f + 0.06f * hash_f01(s + 6u)) * (float)h;

        float dr_c = (d & 1) ? wr : ar;
        float dg_c = (d & 1) ? wg : ag;
        float db_c = (d & 1) ? wb : ab;

        /* Curved fading trail from t - 0.35s .. t */
        float prev_x = 0.f, prev_y = 0.f;
        const int trail_steps = 14;
        for (int k = 0; k <= trail_steps; ++k) {
            float u = (float)k / (float)trail_steps;
            float tk = t - (1.f - u) * 0.35f;
            float px = (0.5f + 0.44f * sinf(tk * freq_x + ph_x)) * (float)w;
            float py = base_y + amp_y * sinf(tk * freq_y + ph_y);
            if (k > 0) {
                draw_line_add(argb, w, h, prev_x, prev_y, px, py,
                              dr_c, dg_c, db_c, 0.38f * u * u, 2);
            }
            prev_x = px;
            prev_y = py;
        }

        /* Drone chassis & pulsing core beacon */
        fill_rect_alpha(argb, w, h, (int)prev_x - 4, (int)prev_y - 2,
                        (int)prev_x + 4, (int)prev_y + 2, 22.f, 32.f, 44.f, 0.95f);
        draw_glow_disc(argb, w, h, prev_x, prev_y, 7.5f, dr_c, dg_c, db_c, 0.85f);
    }
}

/*
 * 5. High-Velocity Motion Animation Cuts:
 *    mode 0 = whip_pan_blur
 *    mode 1 = shutter_iris_wipe
 *    mode 2 = vertical_glitch_slice
 *    mode 3 = radial_speed_lines
 */
void atmo_apply_motion_cut(
    uint32_t *argb,
    int w,
    int h,
    float cut_progress,
    int mode
) {
    if (!argb || w < 16 || h < 16) return;
    cut_progress = a_clamp(cut_progress, 0.f, 1.f);
    if (cut_progress <= 0.001f || cut_progress >= 0.999f) return;

    /* Bell-curve intensity peaking smoothly at cut midpoint */
    float env = sinf(cut_progress * 3.14159265f);
    env = env * env;

    size_t npx = (size_t)w * (size_t)h;
    uint32_t *src = (uint32_t *)malloc(npx * sizeof(uint32_t));
    if (!src) return;
    memcpy(src, argb, npx * sizeof(uint32_t));

    if (mode == 0) {
        /* 0: Whip-Pan Horizontal Directional Motion Blur + RGB Fringe */
        int radius = (int)(12.f + 46.f * env);
        const int taps = 9;
        for (int y = 0; y < h; ++y) {
            const uint32_t *srow = &src[(size_t)y * (size_t)w];
            uint32_t *drow = &argb[(size_t)y * (size_t)w];
            for (int x = 0; x < w; ++x) {
                float ar = 0.f, ag = 0.f, ab = 0.f;
                for (int k = 0; k < taps; ++k) {
                    float u = ((float)k / (float)(taps - 1)) - 0.5f;
                    int ox = (int)lrintf(u * 2.f * (float)radius);
                    int xr = a_clampi(x + ox + (int)(5.f * env), 0, w - 1);
                    int xg = a_clampi(x + ox, 0, w - 1);
                    int xb = a_clampi(x + ox - (int)(5.f * env), 0, w - 1);
                    ar += (float)((srow[xr] >> 16) & 255u);
                    ag += (float)((srow[xg] >> 8) & 255u);
                    ab += (float)(srow[xb] & 255u);
                }
                float inv = 1.f / (float)taps;
                drow[x] = pack_rgb(ar * inv, ag * inv, ab * inv);
            }
        }
    } else if (mode == 1) {
        /* 1: Mechanical Diagonal Shutter-Iris Wipe with Neon Laser Leading Edge */
        float sweep = cut_progress * ((float)w + (float)h * 0.45f);
        float band_w = (float)w * 0.14f * env + 8.f;
        for (int y = 0; y < h; ++y) {
            uint32_t *drow = &argb[(size_t)y * (size_t)w];
            for (int x = 0; x < w; ++x) {
                float d = fabsf(((float)x + (float)y * 0.38f) - sweep);
                if (d < band_w) {
                    float u = 1.f - d / band_w;
                    float edge = expf(-fabsf(d - band_w * 0.85f) * 0.35f);
                    float r, g, b;
                    unpack_rgb(drow[x], &r, &g, &b);
                    float dark = 1.f - 0.85f * u * env;
                    drow[x] = pack_rgb(r * dark + 84.f * edge, g * dark + 230.f * edge, b * dark + 255.f * edge);
                }
            }
        }
    } else if (mode == 2) {
        /* 2: Vertical/Horizontal Kinetic Glitch Slices + RGB Split */
        int slice_h = a_clampi(h / 28, 8, 48);
        int max_shift = (int)((float)w * 0.085f * env);
        int rgb_off = (int)(10.f * env);
        for (int y = 0; y < h; ++y) {
            int band = y / slice_h;
            uint32_t sh = hash_u32((uint32_t)(band * 197 + (int)(cut_progress * 19.f) * 53));
            int dx = (int)((hash_f01(sh) * 2.f - 1.f) * (float)max_shift);
            if ((sh & 3u) == 0u) dx = 0;
            const uint32_t *srow = &src[(size_t)y * (size_t)w];
            uint32_t *drow = &argb[(size_t)y * (size_t)w];
            for (int x = 0; x < w; ++x) {
                int xr = a_clampi(x + dx + rgb_off, 0, w - 1);
                int xg = a_clampi(x + dx, 0, w - 1);
                int xb = a_clampi(x + dx - rgb_off, 0, w - 1);
                float r = (float)((srow[xr] >> 16) & 255u);
                float g = (float)((srow[xg] >> 8) & 255u);
                float b = (float)(srow[xb] & 255u);
                drow[x] = pack_rgb(r, g, b);
            }
        }
    } else {
        /* 3: Radial Zoom Blur + High-Velocity Kinetic Speed Lines */
        float cx = (float)w * 0.5f;
        float cy = (float)h * 0.5f;
        const int taps = 5;
        float zoom = 0.09f * env;
        for (int y = 0; y < h; ++y) {
            uint32_t *drow = &argb[(size_t)y * (size_t)w];
            float dy = (float)y - cy;
            for (int x = 0; x < w; ++x) {
                float dx = (float)x - cx;
                float ar = 0.f, ag = 0.f, ab = 0.f;
                for (int k = 0; k < taps; ++k) {
                    float scale = 1.f - zoom * ((float)k / (float)(taps - 1));
                    int sx = a_clampi((int)lrintf(cx + dx * scale), 0, w - 1);
                    int sy = a_clampi((int)lrintf(cy + dy * scale), 0, h - 1);
                    uint32_t p = src[(size_t)sy * (size_t)w + (size_t)sx];
                    ar += (float)((p >> 16) & 255u);
                    ag += (float)((p >> 8) & 255u);
                    ab += (float)(p & 255u);
                }
                float inv = 1.f / (float)taps;
                drow[x] = pack_rgb(ar * inv, ag * inv, ab * inv);
            }
        }
        /* Radiating speed lines around optical perimeter */
        float r_in = hypotf(cx, cy) * (0.28f + 0.14f * (1.f - env));
        float r_out = hypotf(cx, cy) * 1.05f;
        for (int i = 0; i < 42; ++i) {
            float ang = ATMO_TAU * ((float)i / 42.f) + cut_progress * 0.25f;
            float jitter = 0.85f + 0.30f * hash_f01((uint32_t)(i * 89 + 7));
            float x0 = cx + cosf(ang) * r_in * jitter;
            float y0 = cy + sinf(ang) * r_in * jitter;
            float x1 = cx + cosf(ang) * r_out;
            float y1 = cy + sinf(ang) * r_out;
            draw_line_add(argb, w, h, x0, y0, x1, y1,
                          84.f, 230.f, 255.f, 0.55f * env, 2);
        }
    }

    free(src);
}
