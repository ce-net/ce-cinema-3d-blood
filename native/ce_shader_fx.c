/*
 * CE cinema v1.5. BGRA8. Separate input and output, caller-owned workspace.
 * Build each library with gcc -O3 -march=native -shared -fPIC ... -lm.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static inline float limit(float x, float lo, float hi) {
    return x < lo ? lo : (x > hi ? hi : x);
}
static inline float ease(float x) {
    x = limit(x, 0.f, 1.f);
    return x*x*(3.f - 2.f*x);
}

static inline uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static inline float randf(uint32_t *s) {
    return (float)(xorshift32(s) & 0xFFFFFF) / 16777216.0f;
}

static inline uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline int image_ok(const uint8_t *p, int w, int h, float t) {
    return p && w > 0 && h > 0 && w <= 65536 && h <= 65536 &&
           (size_t)w <= SIZE_MAX/16/(size_t)h && isfinite(t) && fabsf(t) <= 86400.f;
}

static inline float beat_flash(float t) {
    float beats = t*(128.f/60.f);
    float decay = 1.f - (beats - floorf(beats));
    decay *= decay;
    return decay*decay*decay;
}

/* Smooth plasma varies slowly. Sample it on a lattice and interpolate,
 * keeping the perspective floor, blueprint reticle and beam pixel sharp. */
static void plasma_row(float *dst, int cols, int y, int w, int h, float t) {
    float v = (float)y/h - .5f;
    float wave = .28f*cosf(v*4.6f - t*.72f);
    for (int j = 0; j < cols; ++j) {
        float u = (float)(16*j)/w - .5f;
        float r2 = u*u + v*v;
        float field = .5f + wave*sinf(u*5.2f + t*.95f)
                    + .22f*sinf(u*6.82f - v*9.02f + t*1.45f);
        float ring = .5f + .5f*sinf(18.f*sqrtf(r2) - 4.8f*t);
        dst[j] = field*(.067f + .064f*ring)*(1.f - .88f*r2);
    }
}

void fx_render_shader_bg(
    uint8_t *bgra, int w, int h, float t,
    uint8_t acc_r, uint8_t acc_g, uint8_t acc_b,
    float intensity
) {
    if (!image_ok(bgra,w,h,t) || !isfinite(intensity)) return;
    intensity = limit(intensity, 0.f, 4.f);
    const int cols = (w + 15)/16 + 1;
    float field[2 * (65536/16+1)];
    float *a = field, *b = field + cols;
    plasma_row(a, cols, 0, w, h, t);
    uint8_t palette[2][256][4];
    for (int line = 0; line < 2; ++line) {
        for (int i = 0; i < 256; ++i) {
            float gain = i/255.f;
            palette[line][i][0] = clamp_u8(11 + 9*line + (int)(acc_b*gain));
            palette[line][i][1] = clamp_u8(8 + 8*line + (int)(acc_g*gain));
            palette[line][i][2] = clamp_u8(7 + 8*line + (int)(acc_r*gain));
            palette[line][i][3] = 255;
        }
    }

    float horizon = .54f*h;
    float scan = t*.292f - floorf(t*.292f);
    float hit = beat_flash(t);
    for (int y = 0; y < h; ++y) {
        if (!(y & 7)) plasma_row(b, cols, y+8, w, h, t);
        float fy = (y & 7)*.125f;
        float beam = .205f*expf(-fabsf((float)y/h - scan)*99.f);
        float haze = (.083f + .045f*hit)*expf(-fabsf(y-horizon)*21.f/h);
        float z = y > horizon ? (y - horizon)/(.46f*h) : 0.f;
        float row = 1.6f/(z + .06f) - t*2.2f;
        float line = fabsf(row - floorf(row+.5f));
        float cross = (.097f + .048f*hit)*z*(1.f-ease((line-.018f)*28.f));
        /* Unsigned overflow wraps each floor cell. A constant screen-space
         * pen width keeps distant rays from filling in at the horizon. */
        float dx = 2.2f/((z+.10f)*w);
        uint32_t step = (uint32_t)(limit(dx,0.f,.49f)*4294967296.f);
        uint32_t ray = 0u - step*(uint32_t)(w/2);
        uint32_t half_width = (uint32_t)(limit(dx*1.12f,0.f,.06f)*4294967296.f);
        float col = (.081f+.04f*hit)*z;
        int line_y = y%48 == 0;
        uint8_t *dest = bgra + (size_t)y*w*4;
        float p = a[0] + (b[0]-a[0])*fy;
        for (int j = 1, x = 0; j < cols; ++j) {
            float q = a[j] + (b[j]-a[j])*fy;
            float delta = (q-p)*(.0625f*255.f)*intensity;
            float value = (p+beam+haze)*255.f*intensity;
            int stop = j*16 < w ? j*16 : w;
            for (; x < stop; ++x, ray += step, value += delta) {
                float grid = (ray + half_width < 2u*half_width && col > cross) ? col : cross;
                int index = clamp_u8((int)(value + grid*255.f + .5f));
                memcpy(dest + 4*x, palette[line_y || x%48 == 0][index], 4);
            }
            p = q;
        }
        if ((y & 7) == 7) { float *tmp = a; a = b; b = tmp; }
    }
}

/* Small GCC/Clang vectors operate on BGRA lanes. A pair is exactly two
 * pixels. memcpy permits unaligned caller buffers and odd strides. */
typedef uint8_t Bytes __attribute__((vector_size(8)));
typedef uint16_t Glow __attribute__((vector_size(8)));
typedef uint16_t Pair __attribute__((vector_size(16)));

static inline Pair join_pixels(Glow a, Glow b) {
    return (Pair){a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]};
}

static inline Pair pair_at(const uint8_t *row, int x, int w) {
    Bytes raw;
    if ((unsigned)x < (unsigned)(w-1)) {
        memcpy(&raw, row + x*4, 8);
    } else {
        const uint8_t *edge = row + (x < 0 ? 0 : (w-1)*4);
        memcpy(&raw, edge, 4);
        memcpy((uint8_t *)&raw + 4, edge, 4);
    }
    return __builtin_convertvector(raw, Pair);
}

static inline int higher(int a, int b) { return a > b ? a : b; }

static inline Glow bright_cell(const uint8_t *p, const uint8_t *q, int dx, int strength) {
    int b = higher(higher(p[0], p[dx]), higher(q[0], q[dx]));
    int g = higher(higher(p[1], p[dx+1]), higher(q[1], q[dx+1]));
    int r = higher(higher(p[2], p[dx+2]), higher(q[2], q[dx+2]));
    /* Peak RGB keeps single-pixel red and blue wires lit. */
    int hot = higher(b, higher(g,r)) - 63;
    if (hot <= 0) return (Glow){0};
    int gain = hot*strength/192;
    int blue = 4*b + p[0] + p[dx] + q[0] + q[dx];
    int green = 4*g + p[1] + p[dx+1] + q[1] + q[dx+1];
    int red = 4*r + p[2] + p[dx+2] + q[2] + q[dx+2];
    return (Glow){blue*gain >> 11, green*gain >> 11, red*gain >> 11, 0};
}

/* Half-resolution, full-coverage bright pass. Nine dark guard cells per
 * edge keep both separable kernels branch free, including tiny frames. */
static void phosphor(Glow *light, Glow *row, const uint8_t *src,
                     int w, int h, int stride, float amount) {
    const int bw = (w+1)/2, bh = (h+1)/2;
    int gain = (int)limit(420.f*amount, 0.f, 256.f);
    /* Each vertical result can overwrite the oldest row of its kernel.
     * Offset the horizontal image by two rows to leave room for that write. */
    Glow *blur = light + 2*stride;
    for (int y = 0; y < bh; ++y) {
        const uint8_t *p = src + (size_t)(2*y)*w*4;
        const uint8_t *q = 2*y+1 < h ? p + w*4 : p;
        for (int x = 0; x < bw; ++x) {
            int dx = 2*x+1 < w ? 4 : 0;
            row[x] = bright_cell(p+8*x, q+8*x, dx, gain);
        }
        Glow *out = blur + (size_t)y*stride;
        for (int x = 0; x < bw; ++x) {
            Glow *v = row+x;
            /* Wide amber/cyan trails under a concentrated horizontal core. */
            out[x] = (8*v[0] + 5*(v[-1]+v[1]) + 4*(v[-2]+v[2]) +
                      2*(v[-4]+v[4]) + v[-9]+v[9] + 16) >> 5;
        }
    }
    for (int y = 0; y < bh; ++y) {
        Glow *out = light + (size_t)y*stride;
        Glow *v = blur + (size_t)y*stride;
        for (int x = 0; x < bw; ++x)
            out[x] = (8*v[x] + 3*(v[x-stride] + v[x+stride]) +
                      v[x-2*stride] + v[x+2*stride] + 8) >> 4;
    }
    memset(light + (size_t)bh*stride, 0, (size_t)bw*sizeof(Glow));
}

typedef struct { int shift; float split, flash; } ScanRow;

static void tracking(ScanRow *rows, int w, int h, float t, float cut, float beat) {
    float beats = t*(128.f/60.f);
    float phase = beats - floorf(beats);
    float impulse = cut + .22f*beat;
    /* Slice positions latch on a beat. The edit input can fire off the grid. */
    uint32_t seed = (uint32_t)(int)floorf(beats)*747796405u + 2891336453u;
    float head = .947f + .012f*sinf(t*3.1f);
    float sweep = phase*1.35f - .12f;
    for (int y = 0; y < h; ++y) {
        float v = (y+.5f)/h;
        float tail = ease((v-head)*20.f);
        float warp = .76f*sinf(9.4f*v + t*2.6f) + .42f*sinf(24.f*v - t*3.6f);
        warp += tail*(8.f + cut*21.f)*sinf((v-head)*108.f + t*8.6f);
        warp += impulse*3.1f*sinf(v*31.f + t*12.f);
        float line = fabsf(v-sweep);
        rows[y].shift = (int)roundf(warp*(w/1280.f));
        rows[y].split = tail*5.f;
        rows[y].flash = cut*(.39f*expf(-line*28.f) + .61f*expf(-line*280.f));
    }
    int bands = 4 + (int)(12.f*cut);
    for (int j = 0; j < bands; ++j) {
        int start = (int)(randf(&seed)*h);
        int height = 1 + (int)((.001f + .010f*randf(&seed))*h);
        float move = (j&1 ? -1.f : 1.f)*impulse*(.012f + .056f*randf(&seed))*w;
        for (int y = start; y < start+height && y < h; ++y) {
            float ribbon = 1.f - .39f*(y-start)/height;
            rows[y].shift += (int)roundf(move*ribbon);
            rows[y].split += impulse*10.f*ribbon;
            rows[y].flash += impulse*.21f;
        }
    }
}

/* Reconstruct two halo samples at pixel centers. Vertical interpolation
 * is shared for the row, so thin type doesn't reveal the half-size grid. */
static inline Pair halo_pair(const Glow *line, int sx, int w) {
    int x = sx < 0 ? 0 : (sx/2 >= w ? w-1 : sx/2);
    Glow mid = 3*line[x] + 2;
    if (sx & 1)
        return join_pixels((mid + line[x+1]) >> 2, (line[x] + 3*line[x+1] + 2) >> 2);
    return join_pixels((mid + line[x-1]) >> 2, (mid + line[x+1]) >> 2);
}

static inline Pair grille(int gain, int depth, int phase) {
    int dim = gain - depth;
    int bright = gain + 2*depth;
    int b = phase == 0 ? bright : dim;
    int g = phase == 1 ? bright : dim;
    int r = phase == 2 ? bright : dim;
    return (Pair){b,g,r,0,r,b,g,0};
}

static inline Bytes finish_pair(Pair signal, Pair gain, Pair grain, Bytes inverse) {
    /* Q6 panel gain, then signed grain biased by eight and a saturating pack. */
    Pair v = ((signal*gain + 32) >> 6) + grain;
    v = (v - 8) & (Pair)(v > 8);
    v |= (Pair)(v > 255);
    Bytes result = __builtin_convertvector(v, Bytes);
    return (result ^ inverse) | (Bytes){0,0,0,255,0,0,0,255};
}

size_t fx_workspace_bytes(int w, int h) {
    if (w < 1 || h < 1 || w > 32768 || h > 32768) return 0;
    return (size_t)((w+1)/2+18)*((h+1)/2+6)*sizeof(Glow) + (size_t)h*sizeof(ScanRow);
}

int fx_post_glitch_shader(
    const uint8_t *src, uint8_t *bgra, void *workspace, size_t capacity,
    int w, int h, float t,
    float chroma_px, float glitch_strength, float bloom_strength,
    int invert_flash
) {
    size_t required = fx_workspace_bytes(w,h);
    if (!src || src == bgra || !workspace || (uintptr_t)workspace % _Alignof(Glow) ||
        !required || capacity < required ||
        !image_ok(bgra,w,h,t) || !isfinite(chroma_px) ||
        !isfinite(glitch_strength) || !isfinite(bloom_strength)) return -1;
    size_t halo_bytes = required - (size_t)h*sizeof(ScanRow);
    ScanRow *rows = (ScanRow *)((uint8_t *)workspace + halo_bytes);

    float cut = invert_flash ? 1.f : limit(glitch_strength, 0.f, 1.f);
    float beat = beat_flash(t);
    tracking(rows, w, h, t, cut, beat);
    int bw = (w+1)/2, bh = (h+1)/2, stride = bw+18;
    Glow *storage = workspace, *light = NULL, *line = NULL;
    if (bloom_strength > 0.f) {
        /* One scratch row, one top guard, then the image and four kernel rows. */
        memset(storage, 0, halo_bytes);
        line = storage + 9;
        light = storage + 2*stride + 9;
        phosphor(light, line, src, w, h, stride,
                 bloom_strength*(1.f + .18f*beat + .32f*cut));
    }

    /* A fresh grain strip per frame, with independent row starts. The
     * difference of two uniforms puts more of the texture near black. */
    uint32_t rng = (uint32_t)(int)floorf(t*120.f)*2654435761u + 1337u;
    Pair grain[1024];
    float amplitude = 4.6f + 2.4f*cut;
    for (int i = 0; i < 1024; ++i) {
        float u = randf(&rng);
        int a = (int)(8.5f + amplitude*(u-randf(&rng)));
        u = randf(&rng);
        int b = (int)(8.5f + amplitude*(u-randf(&rng)));
        grain[i] = (Pair){a,a,a,0,b,b,b,0};
    }
    Bytes inverse = invert_flash ? (Bytes){255,255,255,0,255,255,255,0} : (Bytes){0};
    const Pair blue_mask = {65535,0,0,0,65535,0,0,0};
    float chroma = limit(fabsf(chroma_px),0.f,32.f) + 1.65f + 1.35f*beat + 13.f*cut;
    float inv_w = 2.f/w, inv_h = 2.f/h;
    for (int y = 0; y < h; ++y) {
        int shift = rows[y].shift;
        float flash = rows[y].flash;
        int offset = (int)(xorshift32(&rng) & 1023u);
        float vy = (y+.5f)*inv_h - 1.f;
        float drift = sinf(.048f*y - t*8.1f);
        float scan = (y%3 == 2 ? .82f : 1.067f) + .018f*drift;
        scan += .31f*flash + (randf(&rng)-.5f)*.034f;
        int depth = drift > .42f ? 3 : 2;
        const uint8_t *row = src + (size_t)y*w*4;
        uint8_t *dst = bgra + (size_t)y*w*4;
        if (line) {
            const Glow *mid = light + (size_t)(y/2)*stride;
            const Glow *adj = mid + ((y&1) ? stride : -stride);
            for (int x = 0; x < bw; ++x)
                line[x] = (3*mid[x] + adj[x] + 2) >> 2;
        }
        /* Chroma follows a radial vector, including vertical separation.
         * A strong in-register core keeps text edges intact even at a cut.
         * Recompute geometry once per short span, then process pixel pairs. */
        for (int start = 0; start < w; start += 24) {
            int stop = start+24 < w ? start+24 : w;
            float vx = .5f*(start + stop)*inv_w - 1.f;
            float radius2 = .5f*(vx*vx + vy*vy);
            float strength = chroma*(.21f+.92f*radius2);
            int dx = (int)roundf((vx*strength + rows[y].split)*(w/1280.f));
            int dy = (int)roundf(vy*strength*(h/1280.f));
            int yb = y + dy, yr = y - dy;
            yb = yb < 0 ? 0 : (yb < h ? yb : h-1);
            yr = yr < 0 ? 0 : (yr < h ? yr : h-1);
            const uint8_t *blue = src + (size_t)yb*w*4;
            const uint8_t *red = src + (size_t)yr*w*4;
            int split = (int)limit(23.f + 19.f*radius2 + 23.f*cut + rows[y].split, 0, 68);
            Pair weight = {split,0,split,0,split,0,split,0};
            float vignette = 1.f - .17f*radius2 - .35f*radius2*radius2;
            /* Feather a dark matte behind the type even during a close-up. */
            float matte = w>h ? ease((-.06f-vx)*6.f) : ease((fabsf(vy+.08f)-.36f)*8.f);
            vignette *= 1.f-.60f*matte;
            int panel = (int)limit(64.f*scan*vignette + .5f, 20.f, 89.f);
            Pair mask[3] = {grille(panel,depth,0),grille(panel,depth,2),grille(panel,depth,1)};
            for (int x = start; x < stop; x += 2) {
                int sx = x + shift;
                Pair core = pair_at(row, sx, w);
                Pair signal = core;
                if (dx || dy) {
                    Pair fringe = (pair_at(blue,sx+dx,w) & blue_mask) |
                                  (pair_at(red,sx-dx,w) & ~blue_mask);
                    signal = (core*(128-weight) + fringe*weight + 64) >> 7;
                }
                if (shift > 3 || shift < -3) {
                    /* Phosphor persistence holds a readable copy through tears. */
                    Pair anchor = (pair_at(row,x,w)*5) >> 3;
                    Pair keep = (Pair)(anchor > signal);
                    signal = (signal & ~keep) | (anchor & keep);
                }
                if (line) signal += halo_pair(line, sx, bw);
                Bytes out = finish_pair(signal, mask[(x/2)%3], grain[(offset+x/2)&1023], inverse);
                if (x+1 < w) memcpy(dst+4*x, &out, 8);
                else memcpy(dst+4*x, &out, 4);
            }
        }
        /* Brief retrace light also reads in the negative space. */
        if (flash > .04f) {
            int pulse = (int)(limit(flash,0.f,1.f)*39.f);
            for (int x = 0; x < w; ++x) {
                dst[4*x] = clamp_u8(dst[4*x] + pulse);
                dst[4*x+1] = clamp_u8(dst[4*x+1] + pulse);
                dst[4*x+2] = clamp_u8(dst[4*x+2] + pulse/2);
            }
        }
    }

    /* Needle-thin oxide dropouts. Add light without painting over strokes. */
    if (cut > .12f) {
        static const int tint[3][3] = {{47,23,142},{110,101,28},{18,73,137}};
        int count = 2 + (int)(cut*13.f);
        for (int i = 0; i < count; ++i) {
            int y = (int)(randf(&rng)*h), x = (int)(randf(&rng)*w*.88f);
            int len = 1 + (int)((.026f+.29f*randf(&rng))*w);
            const int *ink = tint[i%3];
            uint8_t *p = bgra + (size_t)y*w*4;
            for (int j = 0; j < len && x+j < w; ++j)
                for (int c = 0; c < 3; ++c) {
                    uint8_t *v = p + 4*(x+j) + c;
                    *v = clamp_u8(*v + (int)(ink[c]*cut*(1.f-(float)j/len)));
                }
        }
    }
    return 0;
}

/* Straight RGBA type over opaque BGRA. Blend only the small cached ink plates
 * after the CRT pass, so a tracking error never shifts a line of type. */
void fx_overlay(uint8_t *frame, int w, int h, const uint8_t *src,
                int x, int y, int width, int height) {
    if (!frame || !src || x < 0 || y < 0 || width < 1 || height < 1 ||
        w < width || h < height || w > 32768 || h > 32768 ||
        x > w-width || y > h-height) return;
    for (int j=0; j<height; j++) {
        uint8_t *dst = frame + ((size_t)(y+j)*w+x)*4;
        for (int i=0; i<width; ++i, src+=4, dst+=4) {
            unsigned a=src[3];
            if (a == 0) continue;
            for (int c=0; c<3; c++)
                dst[c]=(src[2-c]*a + dst[c]*(255-a) + 127)/255;
        }
    }
}
