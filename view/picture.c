// SPDX-License-Identifier: AGPL-3.0-or-later
#include "picture.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

/* Cubic interpolation (Catmull-Rom) with weights in 1/128. The two outer taps are never positive:
 * stored as magnitudes and subtracted with saturation, everything stays in 16 bits. */
typedef struct { uint8_t w[4]; } taps_t;

static taps_t cubic(double t) {
    double w[4] = { 0.5 * t * (1 - t) * (1 - t), 1 - 2.5 * t * t + 1.5 * t * t * t,
                    0.5 * t * (1 + 4 * t - 3 * t * t), 0.5 * t * t * (1 - t) };
    taps_t k;
    for (int i = 0; i < 4; i++) k.w[i] = (uint8_t)lround(w[i] * 128);
    int sum = k.w[1] + k.w[2] - k.w[0] - k.w[3];        /* flat areas must stay exact */
    k.w[t < 0.5 ? 1 : 2] = (uint8_t)(k.w[t < 0.5 ? 1 : 2] + 128 - sum);
    return k;
}

static inline __attribute__((unused)) uint8_t tap4(int a, int b, int c, int d, const uint8_t *w) {
    int v = (b * w[1] + c * w[2] - a * w[0] - d * w[3] + 64) >> 7;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Across: 16 output pixels at a time come from 16 neighbouring input pixels (11 at 4/9). */
#define GROUP 16
/* Each table is an array of its own: LD1 of four registers, and the LDP the compiler makes of neighbouring Q loads,
 * are slow on in-order cores (llvm-mca's A55 model: 8 and 6 cycles against 4 for single loads) */
/* 640 to 1440 is 4 to 9, so after ROUND groups all is the same again, ROUND_IN input pixels on; the colour's 320 to 720 too.
 * Tables for the whole line would take half of the cores' 32 KB of first cache. */
#define ROUND 9
#define ROUND_IN (ROUND * GROUP * 4 / 9)
_Static_assert(PIC_W * 4 == FIELD_W * 9 && PIC_W / 2 % (ROUND * GROUP) == 0, "ROUND");
typedef struct { int16_t base[ROUND]; uint8_t idx[4][ROUND][GROUP], w[4][ROUND][GROUP]; } group_t;
static group_t g_across;

#define PAD 16          /* edge pixels repeated on both sides of a line */

static void build_groups(group_t *g) {
    for (int i = 0; i < ROUND; i++)
        for (int k = 0; k < GROUP; k++) {
            double x = (i * GROUP + k + 0.5) * 4 / 9 - 0.5;
            int x0 = (int)floor(x);
            if (!k) g->base[i] = (int16_t)(x0 - 1);
            taps_t t = cubic(x - x0);
            for (int j = 0; j < 4; j++) {
                g->idx[j][i][k] = (uint8_t)(x0 - 1 + j - g->base[i]);
                g->w[j][i][k] = t.w[j];
            }
        }
}

/* The loops over a row are built once for each width, as a constant */
static int g_width = PIC_W, g_height = PIC_H;
#define PER_WIDTH static inline __attribute__((always_inline))
#define ONE_WIDTH static __attribute__((noinline))

/* 16:9 is three pixels for one: the one itself, and one a third of the way to each neighbour */
_Static_assert(PIC_WIDE == 3 * FIELD_W && FIELD_W / 2 % 16 == 0, "across3");
/* Native 2x is two pixels for one: exact horizontal pixel doubling */
_Static_assert(PIC_2X_W == 2 * FIELD_W && FIELD_W / 2 % 16 == 0, "across2");
static taps_t g_third[2];               /* a third before the pixel, a third after it */

void picture_init(int width, int height) {
    g_width = width;
    g_height = height;
    g_third[0] = cubic(2 / 3.0);
    g_third[1] = cubic(1 / 3.0);
    build_groups(&g_across);
}

static void pad(uint8_t *line, const uint8_t *src, int in) {
    memset(line, src[0], PAD);
    memcpy(line + PAD, src, (size_t)in);
    memset(line + PAD + in, src[in - 1], PAD);
}

#ifdef __ARM_NEON
/* The compiler pairs loads of neighbouring 16 bytes into an LDP of two Q registers, which costs 6 cycles on these cores
 * against 1 each for two single loads (llvm-mca's A55 model); a pointer it cannot see through keeps them apart */
static inline const uint8_t *hide(const uint8_t *p) { __asm__("" : "+r"(p)); return p; }
static inline uint8x16_t filter16w(uint8x16_t a, uint8x16_t b, uint8x16_t c, uint8x16_t d, uint8x16_t w0, uint8x16_t w1, uint8x16_t w2, uint8x16_t w3) {
    uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(b), vget_low_u8(w1)), vget_low_u8(c), vget_low_u8(w2));
    uint16x8_t hi = vmlal_high_u8(vmull_high_u8(b, w1), c, w2);
    lo = vqsubq_u16(lo, vmlal_u8(vmull_u8(vget_low_u8(a), vget_low_u8(w0)), vget_low_u8(d), vget_low_u8(w3)));
    hi = vqsubq_u16(hi, vmlal_high_u8(vmull_high_u8(a, w0), d, w3));
    return vqrshrn_high_n_u16(vqrshrn_n_u16(lo, 7), hi, 7);
}
#endif

/* Two lines through the same tables (luma two lines, or a line's Cb and Cr): their eight table loads are shared, and the
 * second line's filter fills the first one's multiply latency, on which these in-order cores otherwise wait
 * (llvm-mca's A55 model: 41 cycles a group for one line alone, 27 a line for two) */
static void across2(const uint8_t *src0, const uint8_t *src1, int in, uint8_t *dst0, uint8_t *dst1, const group_t *g) {
    uint8_t line0[FIELD_W + 2 * PAD], line1[FIELD_W + 2 * PAD];
    pad(line0, src0, in);
    pad(line1, src1, in);
    for (int from = PAD; from < PAD + in; from += ROUND_IN, dst0 += ROUND * GROUP, dst1 += ROUND * GROUP) for (int i = 0; i < ROUND; i++) {
        const uint8_t *s0 = line0 + from + g->base[i], *s1 = line1 + from + g->base[i];
#ifdef __ARM_NEON
        const uint8x16_t v0 = vld1q_u8(s0), v1 = vld1q_u8(s1);
        const uint8x16_t i0 = vld1q_u8(g->idx[0][i]), i1 = vld1q_u8(g->idx[1][i]), i2 = vld1q_u8(g->idx[2][i]), i3 = vld1q_u8(g->idx[3][i]);
        const uint8x16_t w0 = vld1q_u8(g->w[0][i]), w1 = vld1q_u8(g->w[1][i]), w2 = vld1q_u8(g->w[2][i]), w3 = vld1q_u8(g->w[3][i]);
        vst1q_u8(dst0 + i * GROUP, filter16w(vqtbl1q_u8(v0, i0), vqtbl1q_u8(v0, i1), vqtbl1q_u8(v0, i2), vqtbl1q_u8(v0, i3), w0, w1, w2, w3));
        vst1q_u8(dst1 + i * GROUP, filter16w(vqtbl1q_u8(v1, i0), vqtbl1q_u8(v1, i1), vqtbl1q_u8(v1, i2), vqtbl1q_u8(v1, i3), w0, w1, w2, w3));
#else
        for (int k = 0; k < GROUP; k++) {
            const uint8_t w[4] = { g->w[0][i][k], g->w[1][i][k], g->w[2][i][k], g->w[3][i][k] };
            dst0[i * GROUP + k] = tap4(s0[g->idx[0][i][k]], s0[g->idx[1][i][k]], s0[g->idx[2][i][k]], s0[g->idx[3][i][k]], w);
            dst1[i * GROUP + k] = tap4(s1[g->idx[0][i][k]], s1[g->idx[1][i][k]], s1[g->idx[2][i][k]], s1[g->idx[3][i][k]], w);
        }
#endif
    }
}

/* One line, where there is no second one to go with it */
static void across(const uint8_t *src, int in, uint8_t *dst, const group_t *g) {
    uint8_t line[FIELD_W + 2 * PAD];
    pad(line, src, in);
    for (int from = PAD; from < PAD + in; from += ROUND_IN, dst += ROUND * GROUP) for (int i = 0; i < ROUND; i++) {
        const uint8_t *s = line + from + g->base[i];
#ifdef __ARM_NEON
        const uint8x16_t v = vld1q_u8(s);
        vst1q_u8(dst + i * GROUP, filter16w(vqtbl1q_u8(v, vld1q_u8(g->idx[0][i])), vqtbl1q_u8(v, vld1q_u8(g->idx[1][i])), vqtbl1q_u8(v, vld1q_u8(g->idx[2][i])),
                                            vqtbl1q_u8(v, vld1q_u8(g->idx[3][i])), vld1q_u8(g->w[0][i]), vld1q_u8(g->w[1][i]), vld1q_u8(g->w[2][i]), vld1q_u8(g->w[3][i])));
#else
        for (int k = 0; k < GROUP; k++) {
            const uint8_t w[4] = { g->w[0][i][k], g->w[1][i][k], g->w[2][i][k], g->w[3][i][k] };
            dst[i * GROUP + k] = tap4(s[g->idx[0][i][k]], s[g->idx[1][i][k]], s[g->idx[2][i][k]], s[g->idx[3][i][k]], w);
        }
#endif
    }
}

#ifdef __ARM_NEON
typedef struct { uint8x16_t w[4]; } vtaps_t;
static inline vtaps_t vtaps(taps_t t) {
    return (vtaps_t){ { vdupq_n_u8(t.w[0]), vdupq_n_u8(t.w[1]), vdupq_n_u8(t.w[2]), vdupq_n_u8(t.w[3]) } };
}
static inline uint8x8_t filter8(uint8x8_t a, uint8x8_t b, uint8x8_t c, uint8x8_t d, const vtaps_t *t) {
    uint16x8_t lo = vmlal_u8(vmull_u8(b, vget_low_u8(t->w[1])), c, vget_low_u8(t->w[2]));
    lo = vqsubq_u16(lo, vmlal_u8(vmull_u8(a, vget_low_u8(t->w[0])), d, vget_low_u8(t->w[3])));
    return vqrshrn_n_u16(lo, 7);
}
static inline uint8x16_t filter16(uint8x16_t a, uint8x16_t b, uint8x16_t c, uint8x16_t d, const vtaps_t *t) {
    uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(b), vget_low_u8(t->w[1])), vget_low_u8(c), vget_low_u8(t->w[2]));
    uint16x8_t hi = vmlal_high_u8(vmull_high_u8(b, t->w[1]), c, t->w[2]);
    lo = vqsubq_u16(lo, vmlal_u8(vmull_u8(vget_low_u8(a), vget_low_u8(t->w[0])), vget_low_u8(d), vget_low_u8(t->w[3])));
    hi = vqsubq_u16(hi, vmlal_high_u8(vmull_high_u8(a, t->w[0]), d, t->w[3]));
    return vqrshrn_high_n_u16(vqrshrn_n_u16(lo, 7), hi, 7);
}
/* The same with the outer taps added: soft() */
static inline uint8x16_t soft16(uint8x16_t a, uint8x16_t b, uint8x16_t c, uint8x16_t d, const vtaps_t *t) {
    const uint16x8_t lo = vmlal_u8(vmlal_u8(vmull_u8(vget_low_u8(b), vget_low_u8(t->w[1])), vget_low_u8(c), vget_low_u8(t->w[2])), vget_low_u8(a), vget_low_u8(t->w[0]));
    const uint16x8_t hi = vmlal_high_u8(vmlal_high_u8(vmull_high_u8(b, t->w[1]), c, t->w[2]), a, t->w[0]);
    return vrshrn_high_n_u16(vrshrn_n_u16(vmlal_u8(lo, vget_low_u8(d), vget_low_u8(t->w[3])), 7), vmlal_high_u8(hi, d, t->w[3]), 7);
}
#endif

/* The same filter as across() to three times the width, without its tables */
static void across3(const uint8_t *src, int in, uint8_t *dst) {
    uint8_t line[FIELD_W + 2 * PAD];
    const uint8_t *p = line + PAD;
    pad(line, src, in);
#ifdef __ARM_NEON
    const vtaps_t before = vtaps(g_third[0]), after = vtaps(g_third[1]);
    uint8x16_t last = vld1q_u8(p - 16), now = vld1q_u8(p);
    for (int x = 0; x < in; x += 16) {
        const uint8x16_t next = vld1q_u8(p + x + 16);
        const uint8x16_t a = vextq_u8(last, now, 14), b = vextq_u8(last, now, 15), d = vextq_u8(now, next, 1), e = vextq_u8(now, next, 2);
        const uint8x16x3_t o = { { filter16(a, b, now, d, &before), now, filter16(b, now, d, e, &after) } };
        vst3q_u8(dst + 3 * x, o);
        last = now; now = next;
    }
#else
    for (int x = 0; x < in; x++) {
        const uint8_t *q = p + x;
        dst[3 * x] = tap4(q[-2], q[-1], q[0], q[1], g_third[0].w);
        dst[3 * x + 1] = q[0];
        dst[3 * x + 2] = tap4(q[-1], q[0], q[1], q[2], g_third[1].w);
    }
#endif
}

#define OSD_WHITE 225                   /* the text is brighter than nearly all of a camera's picture, */
#define OSD_BLACK 80                    /* and has a black edge in the same line */
#define OSD_SURE  16

PER_WIDTH void find_text(scaler_t *s, int l, int width) {
    const uint8_t *p = s->across[l % RING];
    uint8_t *text = s->text[l];
    unsigned n = 0;
    int b = 0;
#ifdef __ARM_NEON
    /* pairwise max/min/sum trees keep the blocks apart and the results in vectors: per-block reductions and
     * moves to general registers cost ~40 cycles a block on an A55 */
    for (; b + 8 <= width / OSD_BLOCK; b += 8, p += 8 * OSD_BLOCK) {
        uint8x16_t x[8];
        const uint8_t *odd = hide(p + OSD_BLOCK);       /* no LDP (hide()) */
        for (int i = 0; i < 8; i++) x[i] = vld1q_u8((i & 1 ? odd : p) + (i & ~1) * OSD_BLOCK);
        const uint8x16_t h4 = vpmaxq_u8(vpmaxq_u8(vpmaxq_u8(x[0], x[1]), vpmaxq_u8(x[2], x[3])), vpmaxq_u8(vpmaxq_u8(x[4], x[5]), vpmaxq_u8(x[6], x[7])));
        const uint8x16_t l4 = vpminq_u8(vpminq_u8(vpminq_u8(x[0], x[1]), vpminq_u8(x[2], x[3])), vpminq_u8(vpminq_u8(x[4], x[5]), vpminq_u8(x[6], x[7])));
        const uint8x8_t hi = vpmax_u8(vget_low_u8(h4), vget_high_u8(h4)), lo = vpmin_u8(vget_low_u8(l4), vget_high_u8(l4));
        const uint8x8_t t = vand_u8(vcge_u8(hi, vdup_n_u8(OSD_WHITE)), vcle_u8(lo, vdup_n_u8(OSD_BLACK)));
        vst1_u8(text + b, vand_u8(t, vdup_n_u8(1)));
        if (vget_lane_u64(vreinterpret_u64_u8(t), 0)) {
            const uint8x16_t w = vdupq_n_u8(OSD_WHITE);
            uint8x16_t c[8];
            for (int i = 0; i < 8; i++) c[i] = vcgeq_u8(x[i], w);       /* -1 each, summed mod 256 */
            const uint8x16_t c4 = vpaddq_u8(vpaddq_u8(vpaddq_u8(c[0], c[1]), vpaddq_u8(c[2], c[3])), vpaddq_u8(vpaddq_u8(c[4], c[5]), vpaddq_u8(c[6], c[7])));
            const uint8x8_t cnt = vreinterpret_u8_s8(vneg_s8(vreinterpret_s8_u8(vpadd_u8(vget_low_u8(c4), vget_high_u8(c4)))));
            n += vaddlv_u8(vand_u8(cnt, t));
        }
    }
#endif
    for (; b < width / OSD_BLOCK; b++, p += OSD_BLOCK) {
        uint8_t hi = 0, lo = 255, c = 0;
        for (int x = 0; x < OSD_BLOCK; x++) {
            hi = p[x] > hi ? p[x] : hi;
            lo = p[x] < lo ? p[x] : lo;
            c = (uint8_t)(c + (p[x] >= OSD_WHITE));
        }
        text[b] = hi >= OSD_WHITE && lo <= OSD_BLACK;
        n += text[b] ? c : 0;
    }
    s->white[0][l] = (uint16_t)n;
}

/* Native 2x: scan source pixels directly in 8-px blocks (= 16 doubled output px) without writing s->across */
static void find_text_2x(scaler_t *s, const field_t *f, int l) {
    const uint8_t *p = f->y[l];
    uint8_t *text = s->text[l];
    unsigned n = 0;
    int b = 0;
#ifdef __ARM_NEON
    for (; b + 8 <= FIELD_W / (OSD_BLOCK / 2); b += 8, p += 8 * (OSD_BLOCK / 2)) {
        uint8x8_t x[8];
        for (int i = 0; i < 8; i++) x[i] = vld1_u8(p + i * (OSD_BLOCK / 2));
        const uint8x8_t h4 = vpmax_u8(vpmax_u8(vpmax_u8(x[0], x[1]), vpmax_u8(x[2], x[3])),
                                      vpmax_u8(vpmax_u8(x[4], x[5]), vpmax_u8(x[6], x[7])));
        const uint8x8_t l4 = vpmin_u8(vpmin_u8(vpmin_u8(x[0], x[1]), vpmin_u8(x[2], x[3])),
                                      vpmin_u8(vpmin_u8(x[4], x[5]), vpmin_u8(x[6], x[7])));
        const uint8x8_t t = vand_u8(vcge_u8(h4, vdup_n_u8(OSD_WHITE)), vcle_u8(l4, vdup_n_u8(OSD_BLACK)));
        vst1_u8(text + b, vand_u8(t, vdup_n_u8(1)));
        if (vget_lane_u64(vreinterpret_u64_u8(t), 0)) {
            const uint8x8_t w = vdup_n_u8(OSD_WHITE);
            uint8x8_t c[8];
            for (int i = 0; i < 8; i++) c[i] = vcge_u8(x[i], w);
            const uint8x8_t c4 = vpadd_u8(vpadd_u8(vpadd_u8(c[0], c[1]), vpadd_u8(c[2], c[3])),
                                          vpadd_u8(vpadd_u8(c[4], c[5]), vpadd_u8(c[6], c[7])));
            const uint8x8_t cnt = vreinterpret_u8_s8(vneg_s8(vreinterpret_s8_u8(c4)));
            n += 2u * (unsigned)vaddlv_u8(vand_u8(cnt, t));
        }
    }
#endif
    for (; b < FIELD_W / (OSD_BLOCK / 2); b++, p += OSD_BLOCK / 2) {
        uint8_t hi = 0, lo = 255, c = 0;
        for (int x = 0; x < OSD_BLOCK / 2; x++) {
            hi = p[x] > hi ? p[x] : hi;
            lo = p[x] < lo ? p[x] : lo;
            c = (uint8_t)(c + (p[x] >= OSD_WHITE));
        }
        text[b] = hi >= OSD_WHITE && lo <= OSD_BLACK;
        n += text[b] ? 2u * c : 0;
    }
    s->white[0][l] = (uint16_t)n;
}

static void build_taps(scaler_t *s, int h, int out_h);

void picture_begin(scaler_t *s, const field_t *f) {
    s->alone = s->weave ? 0 : s->alone < 2 ? s->alone + 1 : 2;       /* woven fields are not looked at: they need no rule */
    if (s->alone == 2 && s->h == f->h && s->lower != f->lower) {
        /* not filled in yet for this field: white[0] is the last field's, white[1] the one's before */
        const uint16_t *up = s->white[s->lower ? 1 : 0], *low = s->white[s->lower ? 0 : 1];
        unsigned same = 0, higher = 0;
        for (int l = 1; l < f->h; l++) {
            same += (unsigned)(low[l] > up[l] ? low[l] - up[l] : up[l] - low[l]);
            higher += (unsigned)(low[l - 1] > up[l] ? low[l - 1] - up[l] : up[l] - low[l - 1]);
        }
        if (higher * 5 < same * 4 && s->osd < OSD_SURE) s->osd++;
        else if (same * 5 < higher * 4 && s->osd > -OSD_SURE) s->osd--;
    }
    memcpy(s->white[1], s->white[0], sizeof s->white[0]);
    memset(s->ring, 0xff, sizeof s->ring);     /* another field */
    if (s->taps_h != f->h || s->taps_out_h != g_height) build_taps(s, f->h, g_height);
    s->h = f->h;
    s->lower = f->lower;
    s->weave = NULL;
}

int g_weave = 1;

int picture_weaves(const calm_t *m, const field_t *f) {
    /* not in the first fields, after a lost one, or from a camera that sends no interlace */
    return __atomic_load_n(&g_weave, __ATOMIC_RELAXED) && m->h == f->h && m->seen[0] >= 2 && m->seen[1] >= 2 && m->last != (f->lower != 0);
}

void picture_weave(scaler_t *s, const calm_t *m) {
    s->weave = m;
    memset(s->mids, 0xff, sizeof s->mids);
}

/* Field line l across into its place in the ring */
PER_WIDTH void line_across(scaler_t *s, const field_t *f, int l, int width) {
    const int i = l % RING;
    if (width == PIC_WIDE) {
        across3(f->y[l], FIELD_W, s->across[i]);
        for (int p = 0; p < 2; p++) across3(f->c[p][l], FIELD_W / 2, s->across_c[p][i]);
    } else {
        across(f->y[l], FIELD_W, s->across[i], &g_across);
        across2(f->c[0][l], f->c[1][l], FIELD_W / 2, s->across_c[0][i], s->across_c[1][i], &g_across);
    }
    s->ring[i] = (int16_t)l;
}

PER_WIDTH void lines_across(scaler_t *s, const field_t *f, int line0, int line1, int width) {
    for (int l = line0; l < line1;) {
        if (width == PIC_WIDE || l + 1 == line1) {
            line_across(s, f, l, width);
            if (!s->weave) find_text(s, l, width);
            l++;
            continue;
        }
        across2(f->y[l], f->y[l + 1], FIELD_W, s->across[l % RING], s->across[(l + 1) % RING], &g_across);
        for (const int e = l + 2; l < e; l++) {
            const int i = l % RING;
            across2(f->c[0][l], f->c[1][l], FIELD_W / 2, s->across_c[0][i], s->across_c[1][i], &g_across);
            s->ring[i] = (int16_t)l;
            if (!s->weave) find_text(s, l, width);
        }
    }
}
ONE_WIDTH void across_43(scaler_t *s, const field_t *f, int line0, int line1) { lines_across(s, f, line0, line1, PIC_W); }
ONE_WIDTH void across_169(scaler_t *s, const field_t *f, int line0, int line1) { lines_across(s, f, line0, line1, PIC_WIDE); }
ONE_WIDTH void across_2x(scaler_t *s, const field_t *f, int line0, int line1) {
    if (!s->weave) for (int l = line0; l < line1; l++) find_text_2x(s, f, l);
}
void picture_across(scaler_t *s, const field_t *f, int line0, int line1) {
    (g_width == PIC_WIDE ? across_169 : g_width == PIC_2X_W ? across_2x : across_43)(s, f, line0, line1);
}

/* Where an output row lies among the field's lines: the two fields sit half a field line apart. */
static double row_pos(int h, int lower, int row, int rows) { return ((row + 0.5) * 2 * h / rows - 0.5 - (lower ? 1 : 0)) / 2; }
#define TEXT_MOVE(lower) ((lower) ? -0.25 : 0.25)       /* text_row */

static row_tap_t row_tap(int h, int lower, int row, int rows, double move) {
    const double pos = row_pos(h, lower, row, rows) + move;
    const int l0 = (int)floor(pos);
    const taps_t t = cubic(pos - l0);
    row_tap_t r = { (int16_t)l0, { t.w[0], t.w[1], t.w[2], t.w[3] } };
    return r;
}

/* Between the 2 h lines of both fields: the cubic B-spline, all of whose taps are positive. The OSD's chip draws the same
 * lines in both fields, so woven they are pairs of equal lines, which the filter above shows as steps at every upright edge.
 * This one does not, so no text has to be found; it also takes out what the two fields differ by. */
static taps_t soft(double t) {
    const double u = 1 - t, b[4] = { u * u * u / 6, (3 * t * t * t - 6 * t * t + 4) / 6, (3 * u * u * u - 6 * u * u + 4) / 6, t * t * t / 6 };
    int sum = 0;
    taps_t r;
    for (int i = 0; i < 4; i++) sum += r.w[i] = (uint8_t)lround(128 * b[i]);
    r.w[t < 0.5 ? 1 : 2] = (uint8_t)(r.w[t < 0.5 ? 1 : 2] + 128 - sum);
    return r;
}

/* The rows' filters depend only on the field's height, the picture's height and which field it is */
static void build_taps(scaler_t *s, int h, int out_h) {
    for (int lower = 0; lower < 2; lower++) {
        for (int row = 0; row < out_h; row++) {
            s->luma[lower][row] = row_tap(h, lower, row, out_h, 0);
            s->text_taps[lower][row] = row_tap(h, lower, row, out_h, TEXT_MOVE(lower));
        }
        for (int row = 0; row < out_h / 2; row++) s->chroma[lower][row] = row_tap(h, lower, row, out_h / 2, 0);
        for (int from = 0; from < out_h; from += 2)     /* two rows share one of the colours; the second needs the later line */
            for (int osd = 0; osd < 2; osd++) {
                const double y = row_pos(h, lower, from + 1, out_h), c = row_pos(h, lower, from / 2, out_h / 2);
                const double p = fmax(osd ? fmax(y, y + TEXT_MOVE(lower)) : y, c);
                s->need[lower][osd][from / 2] = (int16_t)((int)floor(p) + 2);  /* the lowest of the filter's four lines */
            }
    }
    for (int row = 0; row < out_h; row++) {             /* as row_pos() among both fields' lines, the same for both */
        const double pos = (row + 0.5) * 2 * h / out_h - 0.5;
        const int l0 = (int)floor(pos);
        const taps_t t = soft(pos - l0);
        s->frame[row] = (row_tap_t){ (int16_t)l0, { t.w[0], t.w[1], t.w[2], t.w[3] } };
    }
    for (int lower = 0; lower < 2; lower++)
        for (int from = 0; from < out_h; from += 2) {
            int need = (int)floor(row_pos(h, lower, from / 2, out_h / 2)) + 2;         /* the colour */
            for (int i = s->frame[from + 1].line + 1; i <= s->frame[from + 1].line + 2; i++) {
                const int l = (i >> 1) + ((i & 1) == lower ? 0 : 2 - lower);    /* weave_mid's lowest line */
                if (l > need) need = l;
            }
            s->need_weave[lower][from / 2] = (int16_t)need;
        }
    s->taps_h = h;
    s->taps_out_h = out_h;
}

int picture_ready(const scaler_t *s, const field_t *f, int from, int lines) {
    const int out_h = s->taps_out_h;
    if (lines >= f->h) return out_h;
    const int16_t *need = s->weave ? s->need_weave[f->lower != 0] : s->need[f->lower != 0][s->osd > 0];
    for (; from < out_h; from += 2)
        if (need[from / 2] >= lines) break;
    return from;
}

PER_WIDTH taps_t row_taps(const field_t *f, const row_tap_t *t, const uint8_t *plane, const uint8_t *r[4], int *line, int width) {
    const int l0 = t->line;
    if (line) *line = l0;
    for (int j = 0; j < 4; j++) {
        int l = l0 - 1 + j;
        r[j] = plane + (size_t)(l < 0 ? 0 : l >= f->h ? f->h - 1 : l) * width;
    }
    taps_t k = { { t->w[0], t->w[1], t->w[2], t->w[3] } };
    return k;
}

/* The same from the ring: plane 0 Y, 1 Cb, 2 Cr. ring_lines() has made sure the lines are there. */
PER_WIDTH taps_t ring_taps(const scaler_t *s, const field_t *f, const row_tap_t *t, int plane, const uint8_t *r[4], int *line) {
    const int l0 = t->line;
    if (line) *line = l0;
    for (int j = 0; j < 4; j++) {
        const int l = l0 - 1 + j < 0 ? 0 : l0 - 1 + j >= f->h ? f->h - 1 : l0 - 1 + j;
        r[j] = plane ? s->across_c[plane - 1][l % RING] : s->across[l % RING];
    }
    taps_t k = { { t->w[0], t->w[1], t->w[2], t->w[3] } };
    return k;
}

/* The lines rows [row0, row1) need, made again if they are not in the ring any more (a chunk of more than RING - 3 lines
 * across, or rows that wait for many lines). Before the loops over the rows: a call there would cost them registers. */
#define PIECE_ROWS 32                   /* at most 13 lines (PAL: 8.5 lines, the filter's 3 more, the text's 1) */
_Static_assert(PIECE_ROWS * FIELD_H / PIC_H + 5 <= RING, "the ring holds a piece's lines");
static __attribute__((noinline)) void ring_lines(scaler_t *s, const field_t *f, int row0, int row1, int width) {
    const int lower = f->lower != 0, text = s->osd > 0;
    int lo = s->luma[lower][row0].line, hi = s->luma[lower][row1 - 1].line;
    if (s->chroma[lower][row0 / 2].line < lo) lo = s->chroma[lower][row0 / 2].line;
    if (s->chroma[lower][(row1 - 1) / 2].line > hi) hi = s->chroma[lower][(row1 - 1) / 2].line;
    if (text && s->text_taps[lower][row0].line < lo) lo = s->text_taps[lower][row0].line;
    if (text && s->text_taps[lower][row1 - 1].line > hi) hi = s->text_taps[lower][row1 - 1].line;
    lo = lo - 1 < 0 ? 0 : lo - 1;
    hi = hi + 2 >= f->h ? f->h - 1 : hi + 2;
    for (int l = lo; l <= hi; l++)
        if (s->ring[l % RING] != l) {
            if (width == PIC_WIDE) line_across(s, f, l, PIC_WIDE);
            else line_across(s, f, l, PIC_W);
        }
}

#ifdef __ARM_NEON
static inline uint8x16_t down16(const uint8_t *const r[4], int x, const vtaps_t *t) {
    return filter16(vld1q_u8(r[0] + x), vld1q_u8(r[1] + x), vld1q_u8(r[2] + x), vld1q_u8(r[3] + x), t);
}
/* k rows from the same four lines (3.75 or 4.5 rows a line): the lines are loaded once for all of them */
static inline __attribute__((always_inline)) void down_rows(const uint8_t *const r[4], const vtaps_t *v, uint8_t *const *o, int k, int width, int add) {
    for (int x = 0; x < width; x += 16) {
        const uint8x16_t a = vld1q_u8(r[0] + x), b = vld1q_u8(r[1] + x), c = vld1q_u8(r[2] + x), d = vld1q_u8(r[3] + x);
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (int j = 0; j < k; j++) vst1q_u8(o[j] + x, (add ? soft16 : filter16)(a, b, c, d, &v[j]));
    }
}
static inline __attribute__((always_inline)) void down_rows_uv(const uint8_t *const r[4], const uint8_t *const q[4], const vtaps_t *v,
                                                                uint8_t *const *o, int k, int width) {
    for (int x = 0; x < width / 2; x += 16) {
        const uint8x16_t a = vld1q_u8(r[0] + x), b = vld1q_u8(r[1] + x), c = vld1q_u8(r[2] + x), d = vld1q_u8(r[3] + x);
        const uint8x16_t e = vld1q_u8(q[0] + x), g = vld1q_u8(q[1] + x), h = vld1q_u8(q[2] + x), i = vld1q_u8(q[3] + x);
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (int j = 0; j < k; j++) {
            const uint8x16x2_t z = { { filter16(a, b, c, d, &v[j]), filter16(e, g, h, i, &v[j]) } };
            vst2q_u8(o[j] + 2 * x, z);
        }
    }
}
static inline __attribute__((always_inline)) void down_rows_2x(const uint8_t *const r[4], const vtaps_t *v, uint8_t *const *o, int k, int add) {
    for (int x = 0; x < FIELD_W; x += 16) {
        const uint8x16_t a = vld1q_u8(r[0] + x), b = vld1q_u8(r[1] + x), c = vld1q_u8(r[2] + x), d = vld1q_u8(r[3] + x);
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (int j = 0; j < k; j++) {
            const uint8x16_t y = (add ? soft16 : filter16)(a, b, c, d, &v[j]);
            const uint8x16x2_t z = { { y, y } };
            vst2q_u8(o[j] + 2 * x, z);
        }
    }
}
static inline __attribute__((always_inline)) void down_rows_uv_2x(const uint8_t *const r[4], const uint8_t *const q[4], const vtaps_t *v,
                                                                   uint8_t *const *o, int k) {
    for (int x = 0; x < FIELD_W / 2; x += 16) {
        const uint8x16_t a = vld1q_u8(r[0] + x), b = vld1q_u8(r[1] + x), c = vld1q_u8(r[2] + x), d = vld1q_u8(r[3] + x);
        const uint8x16_t e = vld1q_u8(q[0] + x), g = vld1q_u8(q[1] + x), h = vld1q_u8(q[2] + x), i = vld1q_u8(q[3] + x);
#ifdef __clang__
#pragma clang loop unroll(full)
#endif
        for (int j = 0; j < k; j++) {
            const uint8x16_t cb = filter16(a, b, c, d, &v[j]), cr = filter16(e, g, h, i, &v[j]);
            const uint16x8_t p0 = vreinterpretq_u16_u8(vzip1q_u8(cb, cr));
            const uint16x8_t p1 = vreinterpretq_u16_u8(vzip2q_u8(cb, cr));
            const uint16x8x2_t z0 = { { p0, p0 } }, z1 = { { p1, p1 } };
            vst2q_u16((uint16_t *)(void *)(o[j] + 4 * x), z0);
            vst2q_u16((uint16_t *)(void *)(o[j] + 4 * x + 32), z1);
        }
    }
}
#endif

/* The blocks with text near a field line, and the row's blocks among them once more, with a whole line between the
 * fields instead of half a one: a quarter up in one and down in the other, so that the text stays where it is on
 * average. */
typedef struct { int line, n; uint16_t x[PIC_WIDE / OSD_BLOCK]; } text_blocks_t;

PER_WIDTH void text_blocks(const scaler_t *s, const field_t *f, int line, text_blocks_t *t, int width) {
    const int N = width / OSD_BLOCK;
    uint8_t near[PIC_WIDE / OSD_BLOCK + 4] = { 0 };     /* with a margin, for the black edge: two blocks in 16:9, they are narrower */
    for (int l = line - 1 < 0 ? 0 : line - 1; l <= line + 2 && l < f->h; l++)
        for (int b = 0; b < N; b++) near[b + 2] |= s->text[l][b];
    t->line = line;
    t->n = 0;
    for (int b = 0; b < N; b++)
        if (near[b + 1] | near[b + 2] | near[b + 3] | (width == PIC_WIDE ? near[b] | near[b + 4] : 0)) t->x[t->n++] = (uint16_t)(b * OSD_BLOCK);
}

static inline void text_row(const scaler_t *s, const field_t *f, int row, const text_blocks_t *t, uint8_t *o) {
    const uint8_t *q[4];
    const taps_t k = ring_taps(s, f, &s->text_taps[f->lower != 0][row], 0, q, NULL);
#ifdef __ARM_NEON
    const vtaps_t v = vtaps(k);
#endif
    for (int i = 0; i < t->n; i++) {
        const int x = t->x[i];
#ifdef __ARM_NEON
        vst1q_u8(o + x, down16(q, x, &v));
#else
        for (int j = x; j < x + OSD_BLOCK; j++) o[j] = tap4(q[0][j], q[1][j], q[2][j], q[3][j], k.w);
#endif
    }
}

static void text_row_2x(const scaler_t *s, const field_t *f, int row, const text_blocks_t *t, uint8_t *o) {
    const uint8_t *q[4];
    const taps_t k = row_taps(f, &s->text_taps[f->lower != 0][row], f->y[0], q, NULL, FIELD_W);
#ifdef __ARM_NEON
    const vtaps_t v = vtaps(k);
#endif
    for (int i = 0; i < t->n; i++) {
        const int x = t->x[i], sx = x / 2;
#ifdef __ARM_NEON
        const uint8x8_t y = filter8(vld1_u8(q[0] + sx), vld1_u8(q[1] + sx), vld1_u8(q[2] + sx), vld1_u8(q[3] + sx), &v);
        const uint8x8x2_t z = { { y, y } };
        vst2_u8(o + x, z);
#else
        for (int j = 0; j < OSD_BLOCK / 2; j++) o[x + 2 * j] = o[x + 2 * j + 1] = tap4(q[0][sx + j], q[1][sx + j], q[2][sx + j], q[3][sx + j], k.w);
#endif
    }
}

/* Line i of the other field's, between this field's lines a and a + 1 */
#define WEAVE_SLOPE 16                  /* from `still` on, 8 codes further only this field is left */
#define WEAVE_STILL 3                   /* `still` is this part of calm()'s reach: at all of it faint texture that moved was
                                         * still woven, its error 1.3 times that of the field alone (simulated, 2026-12-20) */
static __attribute__((noinline)) void weave_mid(const scaler_t *s, const field_t *f, int i, uint8_t *restrict o) {
    const calm_t *m = s->weave;
    const int k = f->lower != 0, a = k ? i - 1 : i, last = f->h - 1;
    const int l0 = a < 0 ? 0 : a, l1 = a + 1 > last ? last : a + 1;
    const uint8_t *p0 = f->y[a - 1 < 0 ? 0 : a - 1], *p1 = f->y[l0], *p2 = f->y[l1], *p3 = f->y[a + 2 > last ? last : a + 2];
    const uint8_t *w = m->shown[!k][i], *d0 = m->moved[k][l0], *d1 = m->moved[k][l1], *d2 = m->moved[!k][i];
    const uint8_t still = m->still[l0] > m->still[l1] ? m->still[l0] : m->still[l1];
    int x = 0;
#ifdef __ARM_NEON
    /* (w (128 - 16 t) + b 16 t + 64) >> 7 is (w (8 - t) + b t + 4) >> 3 */
    _Static_assert(WEAVE_SLOPE == 16, "the weights below");
    const uint8x16_t st = vdupq_n_u8(still), eight = vdupq_n_u8(8);
    const uint8x8_t nine = vdup_n_u8(9);
    for (; x < FIELD_W; x += 16) {
        const uint8x16_t a0 = vld1q_u8(p0 + x), a1 = vld1q_u8(p1 + x), a2 = vld1q_u8(p2 + x), a3 = vld1q_u8(p3 + x), o1 = vld1q_u8(w + x);
        const uint8x16_t d = vmaxq_u8(vmaxq_u8(vld1q_u8(d0 + x), vld1q_u8(d1 + x)), vld1q_u8(d2 + x));
        const uint16x8_t lo = vmlal_u8(vmull_u8(vget_low_u8(a1), nine), vget_low_u8(a2), nine), hi = vmlal_u8(vmull_u8(vget_high_u8(a1), nine), vget_high_u8(a2), nine);
        const int16x8_t bl = vreinterpretq_s16_u16(vsubq_u16(lo, vaddl_u8(vget_low_u8(a0), vget_low_u8(a3))));
        const int16x8_t bh = vreinterpretq_s16_u16(vsubq_u16(hi, vaddl_high_u8(a0, a3)));
        const uint8x16_t b = vqrshrun_high_n_s16(vqrshrun_n_s16(bl, 4), bh, 4);
        const uint8x16_t t = vminq_u8(vqsubq_u8(d, st), eight), u = vsubq_u8(eight, t);
        const uint16x8_t ol = vmlal_u8(vmull_u8(vget_low_u8(o1), vget_low_u8(u)), vget_low_u8(b), vget_low_u8(t));
        const uint16x8_t oh = vmlal_high_u8(vmull_high_u8(o1, u), b, t);
        vst1q_u8(o + x, vrshrn_high_n_u16(vrshrn_n_u16(ol, 3), oh, 3));
    }
#endif
    for (; x < FIELD_W; x++) {
        int16_t b = (int16_t)((9 * (p1[x] + p2[x]) - p0[x] - p3[x] + 8) >> 4);          /* the cubic filter's middle */
        b = b < 0 ? 0 : b > 255 ? 255 : b;
        uint8_t d = d0[x] > d1[x] ? d0[x] : d1[x];
        d = d > d2[x] ? d : d2[x];
        uint8_t t = d > still ? (uint8_t)(d - still) : 0;
        t = t > 128 / WEAVE_SLOPE ? 128 / WEAVE_SLOPE : t;
        o[x] = (uint8_t)((w[x] * (128 - t * WEAVE_SLOPE) + b * (t * WEAVE_SLOPE) + 64) >> 7);
    }
}

/* Line i of the 2 h: this field's scaled line or the one between, made when it is first asked for; with it the next one, if a
 * row before row1 needs it (last: the lowest line those need): two together take less than two alone */
PER_WIDTH const uint8_t *weave_line(scaler_t *s, const field_t *f, int i, int last, int width) {
    i = i < 0 ? 0 : i >= 2 * f->h ? 2 * f->h - 1 : i;
    const int l = i >> 1;
    if ((i & 1) == (f->lower != 0)) return width == PIC_2X_W ? f->y[l] : s->across[l % RING];
    uint8_t *mid = s->mid[l % RING];
    if (s->mids[l % RING] != l) {
        if (width == PIC_2X_W) weave_mid(s, f, l, mid);
        else {
            uint8_t line[2][FIELD_W];
            weave_mid(s, f, l, line[0]);
            if (width == PIC_WIDE) across3(line[0], FIELD_W, mid);
            else if (i + 2 <= last && l + 1 < f->h) {
                weave_mid(s, f, l + 1, line[1]);
                across2(line[0], line[1], FIELD_W, mid, s->mid[(l + 1) % RING], &g_across);
                s->mids[(l + 1) % RING] = (int16_t)(l + 1);
            } else across(line[0], FIELD_W, mid, &g_across);
        }
        s->mids[l % RING] = (int16_t)l;
    }
    return mid;
}

/* The luma's rows [row0, row1) of both fields' lines */
PER_WIDTH void rows_weave(scaler_t *s, const field_t *f, uint8_t *y, int stride, int row0, int row1, int width) {
#define ROWS_MAX_WEAVE 3
    const int last = s->frame[row1 - 1].line + 2;
    for (int row = row0, k; row < row1; row += k) {
        const row_tap_t *rt = &s->frame[row];
        for (k = 1; k < ROWS_MAX_WEAVE && row + k < row1 && rt[k].line == rt[0].line; k++) {}
        const uint8_t *r[4];
        for (int j = 0; j < 4; j++) r[j] = weave_line(s, f, rt->line - 1 + j, last, width);
        uint8_t *o[ROWS_MAX_WEAVE];
        for (int j = 0; j < k; j++) o[j] = y + (size_t)(row + j) * stride;
#ifdef __ARM_NEON
        vtaps_t v[ROWS_MAX_WEAVE];
        for (int j = 0; j < k; j++) v[j] = vtaps((taps_t){ { rt[j].w[0], rt[j].w[1], rt[j].w[2], rt[j].w[3] } });
        if (width == PIC_2X_W) switch (k) {
        case 1: down_rows_2x(r, v, o, 1, 1); break;
        case 2: down_rows_2x(r, v, o, 2, 1); break;
        default: down_rows_2x(r, v, o, 3, 1); break;
        } else switch (k) {
        case 1: down_rows(r, v, o, 1, width, 1); break;
        case 2: down_rows(r, v, o, 2, width, 1); break;
        default: down_rows(r, v, o, 3, width, 1); break;
        }
#else
        const int twice = width == PIC_2X_W;
        for (int j = 0; j < k; j++)
            for (int x = 0; x < width; x++) o[j][x] = (uint8_t)((r[0][x >> twice] * rt[j].w[0] + r[1][x >> twice] * rt[j].w[1] + r[2][x >> twice] * rt[j].w[2] + r[3][x >> twice] * rt[j].w[3] + 64) >> 7);
#endif
    }
#undef ROWS_MAX_WEAVE
}

#define ROWS_MAX 3                      /* that share their lines, at a time: 16 taps and 4 lines would not fit in the registers */
PER_WIDTH void rows_down(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1, int width) {
    const uint8_t *r[4], *q[4];
    text_blocks_t text = { .line = -FIELD_H };
    const int lower = f->lower != 0;
    if (s->weave) rows_weave(s, f, y, stride, row0, row1, width);
    else for (int row = row0, k; row < row1; row += k) {
        const row_tap_t *rt = &s->luma[lower][row];
        for (k = 1; k < ROWS_MAX && row + k < row1 && rt[k].line == rt[0].line; k++) {}
        int line;
        taps_t t[ROWS_MAX];
        uint8_t *o[ROWS_MAX];
        for (int j = 0; j < k; j++) {
            t[j] = ring_taps(s, f, &rt[j], 0, r, &line);
            o[j] = y + (size_t)(row + j) * stride;
        }
#ifdef __ARM_NEON
        vtaps_t v[ROWS_MAX];
        for (int j = 0; j < k; j++) v[j] = vtaps(t[j]);
        switch (k) {
        case 1: down_rows(r, v, o, 1, width, 0); break;
        case 2: down_rows(r, v, o, 2, width, 0); break;
        default: down_rows(r, v, o, 3, width, 0); break;
        }
#else
        for (int j = 0; j < k; j++)
            for (int x = 0; x < width; x++) o[j][x] = tap4(r[0][x], r[1][x], r[2][x], r[3][x], t[j].w);
#endif
        if (s->osd <= 0) continue;
        if (text.line != line) text_blocks(s, f, line, &text, width);
        if (text.n)
            for (int j = 0; j < k; j++) text_row(s, f, row + j, &text, o[j]);
    }
    for (int row = row0 / 2, k; row < row1 / 2; row += k) {
        const row_tap_t *rt = &s->chroma[lower][row];
        for (k = 1; k < 2 && row + k < row1 / 2 && rt[k].line == rt[0].line; k++) {}
        taps_t t[2];
        uint8_t *o[2];
        for (int j = 0; j < k; j++) {
            t[j] = ring_taps(s, f, &rt[j], 1, r, NULL);
            ring_taps(s, f, &rt[j], 2, q, NULL);
            o[j] = uv + (size_t)(row + j) * stride;
        }
#ifdef __ARM_NEON
        vtaps_t v[2];
        for (int j = 0; j < k; j++) v[j] = vtaps(t[j]);
        switch (k) {
        case 1: down_rows_uv(r, q, v, o, 1, width); break;
        default: down_rows_uv(r, q, v, o, 2, width); break;
        }
#else
        for (int j = 0; j < k; j++)
            for (int x = 0; x < width / 2; x++) {
                o[j][2 * x]     = tap4(r[0][x], r[1][x], r[2][x], r[3][x], t[j].w);
                o[j][2 * x + 1] = tap4(q[0][x], q[1][x], q[2][x], q[3][x], t[j].w);
            }
#endif
    }
}

PER_WIDTH void pieces_down(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1, int width) {
    for (int a = row0, b; a < row1; a = b) {
        b = a + PIECE_ROWS < row1 ? a + PIECE_ROWS : row1;
        ring_lines(s, f, a, b, width);
        rows_down(s, f, y, uv, stride, a, b, width);
    }
}
ONE_WIDTH void down_43(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1) {
    pieces_down(s, f, y, uv, stride, row0, row1, PIC_W);
}
ONE_WIDTH void down_169(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1) {
    pieces_down(s, f, y, uv, stride, row0, row1, PIC_WIDE);
}
ONE_WIDTH void down_2x(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1) {
#define ROWS_MAX_2X 4
    const uint8_t *r[4], *q[4];
    text_blocks_t text = { .line = -FIELD_H };
    const int lower = f->lower != 0;
    if (s->weave) rows_weave(s, f, y, stride, row0, row1, PIC_2X_W);
    else for (int row = row0, k; row < row1; row += k) {
        const row_tap_t *rt = &s->luma[lower][row];
        for (k = 1; k < ROWS_MAX_2X && row + k < row1 && rt[k].line == rt[0].line; k++) {}
        int line;
        taps_t t[ROWS_MAX_2X];
        uint8_t *o[ROWS_MAX_2X];
        for (int j = 0; j < k; j++) {
            t[j] = row_taps(f, &rt[j], f->y[0], r, &line, FIELD_W);
            o[j] = y + (size_t)(row + j) * stride;
        }
#ifdef __ARM_NEON
        vtaps_t v[ROWS_MAX_2X];
        for (int j = 0; j < k; j++) v[j] = vtaps(t[j]);
        switch (k) {
        case 1: down_rows_2x(r, v, o, 1, 0); break;
        case 2: down_rows_2x(r, v, o, 2, 0); break;
        case 3: down_rows_2x(r, v, o, 3, 0); break;
        default: down_rows_2x(r, v, o, 4, 0); break;
        }
#else
        for (int j = 0; j < k; j++)
            for (int x = 0; x < FIELD_W; x++) o[j][2 * x] = o[j][2 * x + 1] = tap4(r[0][x], r[1][x], r[2][x], r[3][x], t[j].w);
#endif
        if (s->osd <= 0) continue;
        if (text.line != line) text_blocks(s, f, line, &text, PIC_2X_W);
        if (text.n)
            for (int j = 0; j < k; j++) text_row_2x(s, f, row + j, &text, o[j]);
    }
    for (int row = row0 / 2, k; row < row1 / 2; row += k) {
        const row_tap_t *rt = &s->chroma[lower][row];
        for (k = 1; k < 2 && row + k < row1 / 2 && rt[k].line == rt[0].line; k++) {}
        taps_t t[2];
        uint8_t *o[2];
        for (int j = 0; j < k; j++) {
            t[j] = row_taps(f, &rt[j], f->c[0][0], r, NULL, FIELD_W / 2);
            row_taps(f, &rt[j], f->c[1][0], q, NULL, FIELD_W / 2);
            o[j] = uv + (size_t)(row + j) * stride;
        }
#ifdef __ARM_NEON
        vtaps_t v[2];
        for (int j = 0; j < k; j++) v[j] = vtaps(t[j]);
        switch (k) {
        case 1: down_rows_uv_2x(r, q, v, o, 1); break;
        default: down_rows_uv_2x(r, q, v, o, 2); break;
        }
#else
        for (int j = 0; j < k; j++)
            for (int x = 0; x < FIELD_W / 2; x++) {
                const uint8_t cb = tap4(r[0][x], r[1][x], r[2][x], r[3][x], t[j].w);
                const uint8_t cr = tap4(q[0][x], q[1][x], q[2][x], q[3][x], t[j].w);
                o[j][4 * x] = o[j][4 * x + 2] = cb;
                o[j][4 * x + 1] = o[j][4 * x + 3] = cr;
            }
#endif
    }
#undef ROWS_MAX_2X
}
void picture_down(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1) {
    (g_width == PIC_WIDE ? down_169 : g_width == PIC_2X_W ? down_2x : down_43)(s, f, y, uv, stride, row0, row1);
}

/* Full-range RGB to Rec.709 video range. */
void field_lines_from_argb(field_t *f, const uint32_t *argb, int line0, int line1) {
    for (int l = line0; l < line1; l++) {
        const uint8_t *p = (const uint8_t *)(argb + (size_t)l * FIELD_W);       /* B G R A */
        uint8_t *y = f->y[l], *cb = f->c[0][l], *cr = f->c[1][l];
        int x = 0;
#ifdef __ARM_NEON
        for (; x < FIELD_W; x += 16) {
            const uint8x16x4_t v = vld4q_u8(p + 4 * x);
            const uint8x16_t b = v.val[0], g = v.val[1], r = v.val[2];
            uint16x8_t lo = vmull_u8(vget_low_u8(r), vdup_n_u8(47)), hi = vmull_high_u8(r, vdupq_n_u8(47));
            lo = vmlal_u8(lo, vget_low_u8(g), vdup_n_u8(157)); hi = vmlal_high_u8(hi, g, vdupq_n_u8(157));
            lo = vmlal_u8(lo, vget_low_u8(b), vdup_n_u8(16));  hi = vmlal_high_u8(hi, b, vdupq_n_u8(16));
            vst1q_u8(y + x, vaddq_u8(vrshrn_high_n_u16(vrshrn_n_u16(lo, 8), hi, 8), vdupq_n_u8(16)));
            /* pairs averaged; 112 * 255 fits 16 bits signed */
            const int16x8_t b2 = vreinterpretq_s16_u16(vrshrq_n_u16(vpaddlq_u8(b), 1));
            const int16x8_t g2 = vreinterpretq_s16_u16(vrshrq_n_u16(vpaddlq_u8(g), 1));
            const int16x8_t r2 = vreinterpretq_s16_u16(vrshrq_n_u16(vpaddlq_u8(r), 1));
            const int16x8_t u = vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(b2, 112), g2, -86), r2, -26);
            const int16x8_t w = vmlaq_n_s16(vmlaq_n_s16(vmulq_n_s16(r2, 112), g2, -102), b2, -10);
            vst1_u8(cb + x / 2, vreinterpret_u8_s8(veor_s8(vrshrn_n_s16(u, 8), vdup_n_s8(-128))));
            vst1_u8(cr + x / 2, vreinterpret_u8_s8(veor_s8(vrshrn_n_s16(w, 8), vdup_n_s8(-128))));
        }
#endif
        for (; x < FIELD_W; x += 2) {
            const uint8_t *a = p + 4 * x, *e = a + 4;
            y[x]     = (uint8_t)(16 + ((47 * a[2] + 157 * a[1] + 16 * a[0] + 128) >> 8));
            y[x + 1] = (uint8_t)(16 + ((47 * e[2] + 157 * e[1] + 16 * e[0] + 128) >> 8));
            int b = (a[0] + e[0] + 1) >> 1, g = (a[1] + e[1] + 1) >> 1, r = (a[2] + e[2] + 1) >> 1;
            cb[x / 2] = (uint8_t)(128 + ((112 * b - 86 * g - 26 * r + 128) >> 8));
            cr[x / 2] = (uint8_t)(128 + ((112 * r - 102 * g - 10 * b + 128) >> 8));
        }
    }
}

static int vote(int v, int up) { v += up ? 1 : -1; return v > 12 ? 12 : v < -12 ? -12 : v; }

int parity_next(parity_t *p, float frac) {
    /* The decoder reports the sync once it has lasted 13.5 of a line's 64 us: 0.21 of a line when
     * it began with the line, 0.71 when in its middle. The beam is then half a line further up. */
    const int lower = frac < 0.46f || frac > 0.96f;
    const int odd = p->n++ & 1;
    p->alternating = vote(p->alternating, lower ^ odd);
    p->constant = vote(p->constant, lower);
    const int a = p->alternating < 0 ? -p->alternating : p->alternating;
    const int c = p->constant < 0 ? -p->constant : p->constant;
    return a >= c ? (p->alternating > 0) ^ odd : p->constant > 0;
}

/* ---- grain ---- */
#define CALM_REACH 12           /* mean difference over 5 pixels from which on nothing is mixed, with a clean picture */
#define CALM_REACH_MAX 40       /* ... and at most, with a noisy one */
#define CALM_MAX   128          /* of 256: the most that comes from the frame before (main's 160 trailed on real motion) */
#define CALM_NOISE 95           /* reach = noise x 0.95 (the tip's 4-sample noise x 1.9, the picture's, x 0.5): what
                                 * still moves at a weak signal is not mixed away; more left trails (offline, 2026-12-15) */

static inline int mn(int a, int b) { return a < b ? a : b; }
static inline int mx(int a, int b) { return a > b ? a : b; }
/* An edge comes in a fraction of a pixel further left or right from frame to frame, which at a steep one is a large
 * difference: the OSD's text was taken for moving, and its edges flickered. So an eighth of the line's range over 3 pixels
 * is no motion. The largest single difference, which finds text that has gone, counts only as far as it is over half that range:
 * the colour carrier's rest turns every frame and is as large, but the line has it now, and where text has gone it is flat. */
/* Mixes the line with what was shown of it a frame ago, the more the more alike over 5 pixels. reach8: 8 x the
 * mean difference from which on nothing is mixed; the weight rises to CALM_MAX in the same share of it at every reach,
 * so a noisier picture mixes the same differences relative to its noise. The largest difference of the 5 counts a quarter at least:
 * the OSD's white and black strokes cancel out in the mean, and left ticks for some fields where text had been. moved: motion()'s, which is the same measure, or NULL. */
static inline __attribute__((always_inline)) void calm_by(uint8_t *p, uint8_t *old, uint8_t *moved, int n, int reach8) {
    int x = 0;
    const int slope = (CALM_REACH * 8 * 4 * 128) / reach8;     /* w << 7 per unit of reach8 - m; reach8 * slope <= 49152 */
#ifdef __ARM_NEON
    /* The differences stay in registers, a window over 32 pixels and a vector either side, the edge ones repeated
     * (n is a multiple of 32: two halves to overlap, and no register moves between steps). (e w + 128) >> 8 is SQRDMULH
     * by w << 7: exact, as w << 7 <= CALM_MAX << 7 fits. */
    const uint16x8_t reach = vdupq_n_u16((uint16_t)reach8), top = vdupq_n_u16(CALM_MAX << 7), sl = vdupq_n_u16((uint16_t)slope);
    const uint8_t *p16 = hide(p + 16), *o16 = hide(old + 16);
    uint8x16_t pv = vld1q_u8(p), ov = vld1q_u8(old);
    int16x8_t c0 = vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(ov), vget_low_u8(pv)));
    int16x8_t c1 = vreinterpretq_s16_u16(vsubl_high_u8(ov, pv));
    int16x8_t l = vdupq_laneq_s16(c0, 0);
    uint8x16_t before = vdupq_laneq_u8(pv, 0);
    uint8x16_t ap = vabdq_u8(ov, pv), al_ = vdupq_laneq_u8(ap, 0);
#define MOST5(l, c, r) vmaxq_u8(vmaxq_u8(c, vmaxq_u8(vextq_u8(l, c, 15), vextq_u8(c, r, 1))), vmaxq_u8(vextq_u8(l, c, 14), vextq_u8(c, r, 2)))
#define CALM8(l, c, r, pb, out, m_, g, one) do { \
        m_ = vabsq_s16(vaddq_s16(vshlq_n_s16(vaddq_s16(c, vaddq_s16(vextq_s16(l, c, 7), vextq_s16(c, r, 1))), 1), \
                                                 vaddq_s16(vextq_s16(l, c, 6), vextq_s16(c, r, 2)))); \
        m_ = vreinterpretq_s16_u16(vmaxq_u16(vqsubq_u16(vreinterpretq_u16_s16(m_), vmovl_u8(g)), vshll_n_u8(one, 1))); \
        const uint16x8_t w_ = vminq_u16(vmulq_u16(vqsubq_u16(reach, vreinterpretq_u16_s16(m_)), sl), top); \
        out = vaddw_u8(vreinterpretq_u16_s16(vqrdmulhq_s16(c, vreinterpretq_s16_u16(w_))), pb); } while (0)
    for (;; x += 32) {
        const uint8x16_t pb = vld1q_u8(p16 + x), ob = vld1q_u8(o16 + x);
        const int16x8_t d0 = vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(ob), vget_low_u8(pb)));
        const int16x8_t d1 = vreinterpretq_s16_u16(vsubl_high_u8(ob, pb));
        int16x8_t r0, r1;
        uint8x16_t pn = pv, an;
        const uint8x16_t ab = vabdq_u8(ob, pb);
        const int last = x + 32 >= n;
        if (!last) {
            const uint8x16_t on = vld1q_u8(old + x + 32);
            pn = vld1q_u8(p + x + 32);
            r0 = vreinterpretq_s16_u16(vsubl_u8(vget_low_u8(on), vget_low_u8(pn)));
            r1 = vreinterpretq_s16_u16(vsubl_high_u8(on, pn));
            an = vabdq_u8(on, pn);
        } else {
            r0 = r1 = vdupq_laneq_s16(d1, 7);
            pn = vdupq_laneq_u8(pb, 15);
            an = vdupq_laneq_u8(ab, 15);
        }
        const uint8x16_t al = vextq_u8(before, pv, 15), ar = vextq_u8(pv, pb, 1), bl = vextq_u8(pv, pb, 15), br = vextq_u8(pb, pn, 1);
        const uint8x16_t ga = vsubq_u8(vmaxq_u8(pv, vmaxq_u8(al, ar)), vminq_u8(pv, vminq_u8(al, ar)));
        const uint8x16_t gb = vsubq_u8(vmaxq_u8(pb, vmaxq_u8(bl, br)), vminq_u8(pb, vminq_u8(bl, br)));
        before = pb;
        const uint8x16_t oa_ = vqsubq_u8(MOST5(al_, ap, ab), vqaddq_u8(ga, ga)), ob_ = vqsubq_u8(MOST5(ap, ab, an), vqaddq_u8(gb, gb));
        al_ = ab; ap = an;
        uint16x8_t o0, o1, o2, o3;
        int16x8_t m0, m1, m2, m3;
        CALM8(l, c0, c1, vget_low_u8(pv), o0, m0, vget_low_u8(ga), vget_low_u8(oa_));
        CALM8(c0, c1, d0, vget_high_u8(pv), o1, m1, vget_high_u8(ga), vget_high_u8(oa_));
        CALM8(c1, d0, d1, vget_low_u8(pb), o2, m2, vget_low_u8(gb), vget_low_u8(ob_));
        CALM8(d0, d1, r0, vget_high_u8(pb), o3, m3, vget_high_u8(gb), vget_high_u8(ob_));
        const uint8x16_t oa = vqmovun_high_s16(vqmovun_s16(vreinterpretq_s16_u16(o0)), vreinterpretq_s16_u16(o1));
        const uint8x16_t oz = vqmovun_high_s16(vqmovun_s16(vreinterpretq_s16_u16(o2)), vreinterpretq_s16_u16(o3));
        vst1q_u8(p + x, oa); vst1q_u8(p + x + 16, oz);
        vst1q_u8(old + x, oa); vst1q_u8(old + x + 16, oz);
        if (moved) {
            vst1q_u8(moved + x, vshrn_high_n_u16(vshrn_n_u16(vreinterpretq_u16_s16(m0), 3), vreinterpretq_u16_s16(m1), 3));
            vst1q_u8(moved + x + 16, vshrn_high_n_u16(vshrn_n_u16(vreinterpretq_u16_s16(m2), 3), vreinterpretq_u16_s16(m3), 3));
        }
        if (last) break;
        l = d1; c0 = r0; c1 = r1; pv = pn;
    }
#undef CALM8
#undef MOST5
#else
    int16_t d[FIELD_W + 16];
    int16_t *e = d + 8;
    for (int i = 0; i < n; i++) e[i] = (int16_t)(old[i] - p[i]);
    for (int i = 1; i <= 8; i++) { e[-i] = e[0]; e[n - 1 + i] = e[n - 1]; }
    for (int last = p[0], here; x < n; x++, last = here) {
        here = p[x];
        int m = 2 * e[x] + 2 * (e[x - 1] + e[x + 1]) + e[x - 2] + e[x + 2];         /* 8 x the mean */
        m = m < 0 ? -m : m;
        int one = 0;
        for (int j = -2; j <= 2; j++) one = abs(e[x + j]) > one ? abs(e[x + j]) : one;
        const int next = x + 1 < n ? p[x + 1] : here, g = mx(here, mx(last, next)) - mn(here, mn(last, next));
        m = mx(m > g ? m - g : 0, one > 2 * g ? 2 * one - 4 * g : 0);
        if (moved) moved[x] = (uint8_t)(m >> 3);
        int w = m < reach8 ? (reach8 - m) * slope : 0;
        w = w > CALM_MAX << 7 ? CALM_MAX << 7 : w;
        /* as SQRDMULH: (2 e w + 2^15) >> 16 */
        p[x] = old[x] = (uint8_t)(p[x] + ((2 * e[x] * w + 32768) >> 16));
    }
#endif
}

static __attribute__((noinline)) void calm(uint8_t *p, uint8_t *old, int n, int reach8) { calm_by(p, old, NULL, n, reach8); }
static __attribute__((noinline)) void calm_moved(uint8_t *p, uint8_t *old, uint8_t *moved, int n, int reach8) { calm_by(p, old, moved, n, reach8); }

/* ---- sparks ----
 * A click (the phase turning a whole turn within a few samples) leaves a dot 2-3 pixels wide, mostly dark on bright
 * parts. Where the decoder marked a step over a quarter turn and the pixel lies more than SPARK_T outside all four
 * neighbours that need no later line (the line above as decoded, the last field's two lines around it, this line a
 * frame ago), it takes the middle of them. A mark the last field of this parity had at the same place is a white
 * stroke of a far-deviating VTX, not a click, and a line mostly marked is snow: both are left alone. */
#define SPARK_T 20
#define SPARK_LINE_MOST 25      /* % of a line's pixels marked */
static void spark_line(calm_t *m, field_t *f, int k, int l) {
    const uint8_t *mk = f->click[l], *was = m->click[k][l];
    int marked = 0;
    for (int b = 0; b < FIELD_W / 8; b++) marked += __builtin_popcount(mk[b]);
    if (!marked || marked * 100 > FIELD_W * SPARK_LINE_MOST || l == 0 || l + 1 >= f->h || m->seen[0] < 2 || m->seen[1] < 2) return;
    const uint8_t *a = m->above[m->at], *p = m->y[k][l], *u = m->y[!k][k ? l : l - 1], *dn = m->y[!k][k ? l + 1 : l];
    uint8_t *y = f->y[l];
    for (int b = 0; b < FIELD_W / 8; b++) {
        const unsigned bits = mk[b] & ~was[b];
        if (!bits) continue;
        for (int j = 0; j < 8; j++) if (bits >> j & 1) {
            const int x = 8 * b + j, A = a[x], P = p[x], U = u[x], D = dn[x], V = y[x];
            if (V <= mx(mx(A, P), mx(U, D)) + SPARK_T && V >= mn(mn(A, P), mn(U, D)) - SPARK_T) continue;
            y[x] = (uint8_t)((mx(mn(A, P), mn(U, D)) + mn(mx(A, P), mx(U, D)) + 1) >> 1);
            if (x & 1) continue;
            for (int c = 0; c < 2; c++) {       /* the colour the same way, if it stands out too */
                const int cx = x >> 1, cA = f->c[c][l - 1][cx], cP = m->c[k][c][l][cx], cU = m->c[!k][c][k ? l : l - 1][cx], cD = m->c[!k][c][k ? l + 1 : l][cx], cV = f->c[c][l][cx];
                if (cV > mx(mx(cA, cP), mx(cU, cD)) + SPARK_T / 2 || cV < mn(mn(cA, cP), mn(cU, cD)) - SPARK_T / 2)
                    f->c[c][l][cx] = (uint8_t)((mx(mn(cA, cP), mn(cU, cD)) + mn(mx(cA, cP), mx(cU, cD)) + 1) >> 1);
            }
        }
    }
}

/* How far a line is from the frame before's, as calm() measures it: over 5 pixels, so that the colour carrier's rest,
 * which turns from frame to frame, is no motion */
static __attribute__((noinline)) void motion(const uint8_t *restrict p, const uint8_t *restrict old, uint8_t *restrict o) {
    int16_t d[FIELD_W + 4], *e = d + 2;
    for (int x = 0; x < FIELD_W; x++) e[x] = (int16_t)(old[x] - p[x]);
    e[-2] = e[-1] = e[0];
    e[FIELD_W] = e[FIELD_W + 1] = e[FIELD_W - 1];
    for (int x = 0; x < FIELD_W; x++) {
        const int16_t m = (int16_t)(2 * (e[x - 1] + e[x] + e[x + 1]) + e[x - 2] + e[x + 2]);
        const int last = p[x ? x - 1 : 0], next = p[x + 1 < FIELD_W ? x + 1 : x], g = mx(p[x], mx(last, next)) - mn(p[x], mn(last, next)), a = abs(m);
        int one = 0;
        for (int j = -2; j <= 2; j++) one = abs(e[x + j]) > one ? abs(e[x + j]) : one;
        o[x] = (uint8_t)(mx(a > g ? a - g : 0, one > 2 * g ? 2 * one - 4 * g : 0) >> 3);
    }
}

/* ---- sharper, cleaner colour ----
 * The last step on a line, after what the temporal filter keeps of it: only what is shown changes. Both need no later
 * line. In 8 bits, 16 pixels at a time. */
int g_enhance = 1;

#define SHOW_FADE 8             /* the decoder's noise (x4 codes) from which on both do less, */
#define SHOW_PLAIN 40           /* and from which on nothing is sharpened and no colour made stronger */

/* The luma in one pass. Sharper: y + gain / 16 x its distance from the mean of the pixels 2 to either side. That is strongest
 * at 3 MHz, where the camera's finest detail is, and nothing at 6, where there is only noise. An edge goes past what is
 * around it by SHARP_OVER codes at most: more shows as a halo around the OSD's text.
 * Grain: a camera has its own, three times as strong in the dark (measured: 3.8 codes at luma 45, 1.3 at 150), which the
 * decoder's noise does not tell. A distance within it is not sharpened but smoothed, with the four pixels beside it and the
 * one above, each taken as no further away than the grain is. So is a speck: a pixel beyond both beside it and the one above.
 * Dots: the decoder tells colour from luma by the line above. Where that is another picture, as under the OSD's letters, the
 * colour carrier is left in the luma, 3.4 pixels a cycle: there the mean with the pixels 2 to either side takes it out.
 * A dot is off both of those, to the same side; where only one is elsewhere, a stroke ends, and that must not run into it.
 * Nor is a pixel one that the line above has too: a narrow stroke goes on there.
 * Black: 235 stays, the distance from it grows by more / 256 (dark_field). Then a curve that keeps black and white and takes
 * most from what is between, SHADOW / 64 x (y - 16) (235 - y) / 256: the OSD's black is thin, and comes in far from black.
 * Written to y and shown. */
#define SHADOW 24
#define SHARP_OVER 12
#define SHARP_STEEP 160         /* codes: an edge this steep, the OSD's, is sharp already and would only flicker and show its pixels */
#define DOTS_STEP 20            /* codes from the line above from which on it is another picture */
#define DOTS_MOST 88            /* codes: more than this within 5 pixels is an edge, not dots (70 under text on a yellow wall, 93 the top of a thin stroke) */
#define DOTS_WHITE 214          /* luma from which on it is the text itself, which has none */
#define SPECK_MOST 64           /* codes around it: more is the OSD's black edge */
#define GRAIN_LIGHT 5           /* codes, from luma GRAIN_DARK on; an eighth of the way below it more */
#define GRAIN_DARK 120
static __attribute__((noinline)) void show_luma(uint8_t *y, const uint8_t *up, uint8_t *shown, int gain, int noise, int more) {
    uint8_t line[FIELD_W + 2 * PAD];
    pad(line, y, FIELD_W);
    const uint8_t *p = line + PAD;
    const int base = 4 + (noise >> 2);
#ifdef __ARM_NEON
    const uint8x16_t vb = vdupq_n_u8((uint8_t)base), top = vdupq_n_u8(SHARP_OVER), black = vdupq_n_u8(16), white = vdupq_n_u8(235);
    const uint8x16_t light = vdupq_n_u8(GRAIN_LIGHT), dark = vdupq_n_u8(GRAIN_DARK), steep = vdupq_n_u8(SHARP_STEEP);
    const uint8x8_t g = vdup_n_u8((uint8_t)gain), mo = vdup_n_u8((uint8_t)more);
    uint8x16_t last = vld1q_u8(p - 16), m = vld1q_u8(p), above = vld1q_u8(up), over_l = vdupq_laneq_u8(above, 0);
    for (int x = 0; x < FIELD_W; x += 16) {
        const uint8x16_t next = vld1q_u8(p + x + 16);
        const uint8x16_t a = vextq_u8(last, m, 14), b = vextq_u8(last, m, 15), d = vextq_u8(m, next, 1), e = vextq_u8(m, next, 2);
        const uint8x16_t t = vsraq_n_u8(light, vqsubq_u8(dark, m), 3), tl = vqsubq_u8(m, t), th = vqaddq_u8(m, t);
#define NEAR(v) vminq_u8(vmaxq_u8(v, tl), th)
        const uint8x16_t beside = vhaddq_u8(vrhaddq_u8(NEAR(a), NEAR(e)), vrhaddq_u8(NEAR(b), NEAR(d)));
        const uint8x16_t over_r = x + 16 < FIELD_W ? vld1q_u8(up + x + 16) : vdupq_laneq_u8(above, 15);
        const uint8x16_t over_mean = vrhaddq_u8(above, vrhaddq_u8(vextq_u8(over_l, above, 14), vextq_u8(above, over_r, 2)));
        const uint8x16_t smooth = vrhaddq_u8(beside, vrhaddq_u8(m, NEAR(above)));
        const uint8x16_t speck = vorrq_u8(vcltq_u8(m, vminq_u8(above, vminq_u8(b, d))), vcgtq_u8(m, vmaxq_u8(above, vmaxq_u8(b, d))));
#undef NEAR
        const uint8x16_t lo = vminq_u8(m, vminq_u8(vminq_u8(a, b), vminq_u8(d, e))), hi = vmaxq_u8(m, vmaxq_u8(vmaxq_u8(a, b), vmaxq_u8(d, e)));
        const uint8x16_t range = vsubq_u8(hi, lo), most = vshrq_n_u8(vqsubq_u8(steep, range), 2);
        const uint8x16_t over = vminq_u8(vshrq_n_u8(range, 2), top), mean = vrhaddq_u8(a, e);
        const uint8x16_t far = vqsubq_u8(vabdq_u8(m, mean), vsraq_n_u8(vb, vqsubq_u8(dark, m), 3));
        const uint8x16_t u = vminq_u8(vcombine_u8(vqrshrn_n_u16(vmull_u8(vget_low_u8(far), g), 4), vqrshrn_n_u16(vmull_u8(vget_high_u8(far), g), 4)), most);
        const uint8x16_t rise = vminq_u8(vqaddq_u8(m, u), vqaddq_u8(hi, over)), fall = vmaxq_u8(vqsubq_u8(m, u), vqsubq_u8(lo, over));
        const uint8x16_t alike = vmvnq_u8(veorq_u8(vcgtq_u8(a, m), vcgtq_u8(e, m))), off = vandq_u8(vminq_u8(vabdq_u8(m, a), vabdq_u8(m, e)), alike);
        const uint8x16_t flat = vrhaddq_u8(m, mean), less = vminq_u8(vmaxq_u8(flat, vqsubq_u8(m, off)), vqaddq_u8(m, off)), dots = vandq_u8(vcgtq_u8(vminq_u8(vabdq_u8(flat, over_mean), vabdq_u8(m, above)), vdupq_n_u8(DOTS_STEP)), vandq_u8(vcltq_u8(range, vdupq_n_u8(DOTS_MOST)), vcltq_u8(hi, vdupq_n_u8(DOTS_WHITE))));
        const uint8x16_t v = vminq_u8(vbslq_u8(dots, less, vbslq_u8(vorrq_u8(vandq_u8(speck, vcltq_u8(range, vdupq_n_u8(SPECK_MOST))), vceqzq_u8(far)), smooth, vbslq_u8(vcgeq_u8(m, mean), rise, fall))), white), w = vsubq_u8(white, v);
        const uint8x16_t k = vrshrn_high_n_u16(vrshrn_n_u16(vmull_u8(vget_low_u8(w), mo), 8), vmull_u8(vget_high_u8(w), mo), 8);
        const uint8x16_t z = vmaxq_u8(vqsubq_u8(v, k), black), up16 = vsubq_u8(z, black), down = vsubq_u8(white, z);
        const uint8x16_t mid = vrshrn_high_n_u16(vrshrn_n_u16(vmull_u8(vget_low_u8(up16), vget_low_u8(down)), 8), vmull_high_u8(up16, down), 8);
        const uint8x16_t o = vsubq_u8(z, vrshrn_high_n_u16(vrshrn_n_u16(vmull_u8(vget_low_u8(mid), vdup_n_u8(SHADOW)), 6), vmull_u8(vget_high_u8(mid), vdup_n_u8(SHADOW)), 6));
        vst1q_u8(y + x, o);
        vst1q_u8(shown + x, o);
        last = m; m = next;
        over_l = above; above = over_r;
    }
#else
    for (int x = 0; x < FIELD_W; x++) {
        const int m = p[x], mean = (p[x - 2] + p[x + 2] + 1) >> 1, more_grain = m < GRAIN_DARK ? (GRAIN_DARK - m) >> 3 : 0, t = GRAIN_LIGHT + more_grain;
        const int far = abs(m - mean) - base - more_grain;
        const int speck = (m < p[x - 1] && m < p[x + 1] && m < up[x]) || (m > p[x - 1] && m > p[x + 1] && m > up[x]);
        int v, lo = m, hi = m;
        for (int j = -2; j <= 2; j++) { lo = p[x + j] < lo ? p[x + j] : lo; hi = p[x + j] > hi ? p[x + j] : hi; }
        const int over_mean = (up[x] + ((up[x > 1 ? x - 2 : 0] + up[x + 2 < FIELD_W ? x + 2 : FIELD_W - 1] + 1) >> 1) + 1) >> 1, flat = (m + mean + 1) >> 1;
        if (abs(flat - over_mean) > DOTS_STEP && abs(m - up[x]) > DOTS_STEP && hi - lo < DOTS_MOST && hi < DOTS_WHITE) {
            const int a = abs(m - p[x - 2]), e = abs(m - p[x + 2]), off = (p[x - 2] > m) != (p[x + 2] > m) ? 0 : a < e ? a : e;
            v = flat < m - off ? m - off : flat > m + off ? m + off : flat;
        }
        else if (far <= 0 || (speck && hi - lo < SPECK_MOST)) {
            int n[5] = { p[x - 2], p[x + 2], p[x - 1], p[x + 1], up[x] };
            for (int j = 0; j < 5; j++) n[j] = n[j] < m - t ? m - t : n[j] > m + t ? m + t : n[j];
            v = ((((n[0] + n[1] + 1) >> 1) + ((n[2] + n[3] + 1) >> 1)) >> 1);
            v = (v + ((m + n[4] + 1) >> 1) + 1) >> 1;
        } else {
            const int most = hi - lo < SHARP_STEEP ? (SHARP_STEEP - (hi - lo)) >> 2 : 0;
            const int over = (hi - lo) >> 2 < SHARP_OVER ? (hi - lo) >> 2 : SHARP_OVER, w = (far * gain + 8) >> 4, u = w < most ? w : most;
            v = m >= mean ? (m + u < hi + over ? m + u : hi + over) : (m - u > lo - over ? m - u : lo - over);
        }
        v = v > 235 ? 235 : v < 0 ? 0 : v;
        v -= ((235 - v) * more + 128) >> 8;
        v = v < 16 ? 16 : v;
        v -= ((((v - 16) * (235 - v) + 128) >> 8) * SHADOW + 32) >> 6;
        y[x] = shown[x] = (uint8_t)v;
    }
#endif
}

#define FRINGE_FROM 64          /* codes of a luma step from which on the colour beside it fades; gone 64 further */
#define COLOUR_WHITE 214        /* luma with no colour; all of it from 16 below. The OSD's white is above 215 even where the
                                 * colour around it has clipped it, a wall in full light below 205. Beside black, as the OSD's is, up to 30 less */
#define FRINGE_STEP 1           /* ... and by this many codes a line at most: false colour is strong, and ran down out of the text */
#define FRINGE_LEAST 8          /* of 64: what stays of a steep edge's own colour, or one above it would stay down all of the edge */
#define COLOUR_DARK 20          /* luma with a quarter of the colour; all of it from 24 above */
#define COLOUR_LIKE 16          /* codes between a line's colour and the one's above up to which they are averaged, */
#define COLOUR_SAME 4           /* and up to which the one above counts three times: more ran down out of the OSD's text */
#define COLOUR_CORE 2           /* codes of colour that are noise on grey */
/* Luma steps as steep as the OSD's text have detail at the colour carrier, which comes out as false colour: there the line
 * above's is taken instead, which is that of what is around the text (grey would show as a box around each letter). own: the
 * share of each pixel's own colour, of 64. The OSD's white, which the colour around it runs into, has none. In the dark most
 * of it is the camera's noise: less is shown. q: the share that is shown, times gain / 16, of 64. above: how steep the line
 * before was, as the decoder's colour is the mean of two lines; this line's afterwards. */
static __attribute__((noinline)) void colour_share(const uint8_t *y, uint8_t *above, int first, int gain, uint8_t *q, uint8_t *own) {
    uint8_t odd[FIELD_W / 2 + 2 * PAD], *s = odd + PAD;
    int x = 0;
#ifdef __ARM_NEON
    for (; x < FIELD_W / 2; x += 16) vst1q_u8(s + x, vuzp2q_u8(vld1q_u8(y + 2 * x), vld1q_u8(y + 2 * x + 16)));
#else
    for (; x < FIELD_W / 2; x++) s[x] = y[2 * x + 1];
#endif
    s[-2] = s[-1] = y[0];
    s[FIELD_W / 2] = s[FIELD_W / 2 - 1];
    x = 0;
#ifdef __ARM_NEON
    const uint8x16_t from = vdupq_n_u8(FRINGE_FROM), all = vdupq_n_u8(64);
    const uint8x8_t g = vdup_n_u8((uint8_t)gain);
    for (; x < FIELD_W / 2; x += 16) {
        const uint8x16_t a = vld1q_u8(s + x - 2), b = vld1q_u8(s + x - 1), c = vld1q_u8(s + x), d = vld1q_u8(s + x + 1);
        const uint8x16_t at = vmaxq_u8(b, c), hi = vmaxq_u8(vmaxq_u8(a, d), at);
        const uint8x16_t e = vsubq_u8(hi, vminq_u8(vminq_u8(a, b), vminq_u8(c, d)));
        const uint8x16_t w = first ? e : vmaxq_u8(e, vld1q_u8(above + x));
        const uint8x16_t light = vqsubq_u8(vqshlq_n_u8(vqsubq_u8(vdupq_n_u8(COLOUR_WHITE), at), 2), vqsubq_u8(w, from)), dark = vqaddq_u8(vqshlq_n_u8(vqsubq_u8(at, vdupq_n_u8(COLOUR_DARK)), 1), vdupq_n_u8(16));
        /* the pixel beside the white too, which lies on the black edge: scaling mixes it into the white */
        const uint8x16_t beside = vqaddq_u8(vqshlq_n_u8(vqsubq_u8(vdupq_n_u8(COLOUR_WHITE), hi), 2), vqshlq_n_u8(vqsubq_u8(vdupq_n_u8(2 * FRINGE_FROM), w), 2));
        const uint8x16_t k = vminq_u8(vminq_u8(all, beside), vminq_u8(light, dark));
        vst1q_u8(own + x, vmaxq_u8(vqsubq_u8(all, vqsubq_u8(w, from)), vdupq_n_u8(FRINGE_LEAST)));
        vst1q_u8(above + x, e);
        vst1q_u8(q + x, vcombine_u8(vrshrn_n_u16(vmull_u8(vget_low_u8(k), g), 4), vrshrn_n_u16(vmull_u8(vget_high_u8(k), g), 4)));
    }
#endif
    for (; x < FIELD_W / 2; x++) {
        int lo = 255, hi = 0;
        for (int j = -2; j <= 1; j++) { lo = s[x + j] < lo ? s[x + j] : lo; hi = s[x + j] > hi ? s[x + j] : hi; }
        const int e = hi - lo, w = first || e > above[x] ? e : above[x], at = s[x - 1] > s[x] ? s[x - 1] : s[x];
        const int o = w <= FRINGE_FROM ? 64 : 64 + FRINGE_FROM - w;
        own[x] = (uint8_t)(o < FRINGE_LEAST ? FRINGE_LEAST : o);
        int k = 64;
        const int bright = at < COLOUR_WHITE ? (4 * (COLOUR_WHITE - at) < 255 ? 4 * (COLOUR_WHITE - at) : 255) : 0, edge = w > FRINGE_FROM ? w - FRINGE_FROM : 0;
        const int light = bright > edge ? bright - edge : 0, dark = at > COLOUR_DARK ? 2 * (at - COLOUR_DARK) + 16 : 16;
        k = k < light ? k : light;
        const int beside = (hi < COLOUR_WHITE ? 4 * (COLOUR_WHITE - hi) : 0) + (w < 2 * FRINGE_FROM ? 4 * (2 * FRINGE_FROM - w) : 0);
        k = k < beside ? k : beside;
        k = k < dark ? k : dark;
        above[x] = (uint8_t)e;
        q[x] = (uint8_t)((k * gain + 8) >> 4);
    }
}
/* At steep edges and two pixels around them the mean with the frame before's (was), moving or not: the colour carrier is turned half round there, so false
 * colour is the opposite one and goes, where it flickered between red and green down every upright stroke of the OSD's text.
 * Smoothed over 7 pixels, 14 of luma (the decoder's colour is hardly finer), and with the line above where the two are alike:
 * the camera's colour noise comes in blotches. Then cored, and times q / 64. above: the line above so smoothed; this one's afterwards */
static __attribute__((noinline)) void colour(uint8_t *c, const uint8_t *was, const uint8_t *q, const uint8_t *own, uint8_t *above, int first) {
    uint8_t line[FIELD_W / 2 + 2 * PAD], three[FIELD_W / 2 + 2 * PAD], *t = three + PAD;
    int x = 0;
#ifdef __ARM_NEON
    for (; x < FIELD_W / 2; x += 16) {
        const uint8x16_t v = vld1q_u8(c + x);
        const uint8x16_t near = vminq_u8(vld1q_u8(own + x), vminq_u8(vld1q_u8(own + x - 2), vld1q_u8(own + x + 2)));
        vst1q_u8(line + PAD + x, vbslq_u8(vcltq_u8(near, vdupq_n_u8(64)), vrhaddq_u8(v, vld1q_u8(was + x)), v));
    }
#endif
    for (; x < FIELD_W / 2; x++) line[PAD + x] = own[x] < 64 || own[x - 2] < 64 || own[x + 2] < 64 ? (uint8_t)((c[x] + was[x] + 1) >> 1) : c[x];
    memset(line, line[PAD], PAD);
    memset(line + PAD + FIELD_W / 2, line[PAD + FIELD_W / 2 - 1], PAD);
    const uint8_t *p = line + PAD;
    x = 0;
#ifdef __ARM_NEON
    for (; x < FIELD_W / 2; x += 16) vst1q_u8(t + x, vrhaddq_u8(vld1q_u8(p + x), vhaddq_u8(vld1q_u8(p + x - 1), vld1q_u8(p + x + 1))));
#endif
    for (; x < FIELD_W / 2; x++) t[x] = (uint8_t)((p[x] + ((p[x - 1] + p[x + 1]) >> 1) + 1) >> 1);
    t[-2] = t[-1] = t[0];
    t[FIELD_W / 2] = t[FIELD_W / 2 + 1] = t[FIELD_W / 2 - 1];
    if (first) memcpy(above, t, FIELD_W / 2);
    x = 0;
#ifdef __ARM_NEON
    const uint8x16_t grey = vdupq_n_u8(128), core = vdupq_n_u8(COLOUR_CORE), most = vdupq_n_u8(112), like = vdupq_n_u8(COLOUR_LIKE), same = vdupq_n_u8(COLOUR_SAME);
    for (; x < FIELD_W / 2; x += 16) {
        const uint8x16_t n = vrhaddq_u8(vld1q_u8(t + x), vhaddq_u8(vld1q_u8(t + x - 2), vld1q_u8(t + x + 2))), u = vld1q_u8(above + x), k = vld1q_u8(q + x);
        const uint8x16_t z = vbslq_u8(vcleq_u8(vabdq_u8(n, u), like), vbslq_u8(vcleq_u8(vabdq_u8(n, u), same), vrhaddq_u8(vrhaddq_u8(n, u), u), vrhaddq_u8(n, u)), n), w = vld1q_u8(own + x), far = vabdq_u8(z, u);
        uint8x16_t go = vcombine_u8(vrshrn_n_u16(vmull_u8(vget_low_u8(far), vget_low_u8(w)), 6), vrshrn_n_u16(vmull_u8(vget_high_u8(far), vget_high_u8(w)), 6));
        go = vminq_u8(go, vbslq_u8(vcleq_u8(w, vdupq_n_u8(FRINGE_LEAST)), vdupq_n_u8(FRINGE_STEP), vdupq_n_u8(255)));
        const uint8x16_t v = vbslq_u8(vcgeq_u8(z, u), vaddq_u8(u, go), vsubq_u8(u, go));
        vst1q_u8(above + x, v);
        const uint8x16_t d = vqsubq_u8(vabdq_u8(v, grey), core);
        const uint8x16_t o = vminq_u8(vcombine_u8(vqrshrn_n_u16(vmull_u8(vget_low_u8(d), vget_low_u8(k)), 6), vqrshrn_n_u16(vmull_u8(vget_high_u8(d), vget_high_u8(k)), 6)), most);
        vst1q_u8(c + x, vbslq_u8(vcgeq_u8(v, grey), vaddq_u8(grey, o), vsubq_u8(grey, o)));
    }
#endif
    for (; x < FIELD_W / 2; x++) {
        int v = (t[x] + ((t[x - 2] + t[x + 2]) >> 1) + 1) >> 1;
        const int u = above[x];
        const int apart = abs(v - u);
        if (apart <= COLOUR_LIKE) v = (v + u + 1) >> 1;
        if (apart <= COLOUR_SAME) v = (v + u + 1) >> 1;
        int go = (abs(v - u) * own[x] + 32) >> 6;
        if (own[x] <= FRINGE_LEAST && go > FRINGE_STEP) go = FRINGE_STEP;
        v = v >= u ? u + go : u - go;
        above[x] = (uint8_t)v;
        int d = (v < 128 ? 128 - v : v - 128) - COLOUR_CORE;
        d = d < 0 ? 0 : (d * q[x] + 32) >> 6;
        d = d > 112 ? 112 : d;
        c[x] = (uint8_t)(v < 128 ? 128 - d : 128 + d);
    }
}

/* Many cameras send their black well above the signal's (measured: 15 % of white), which makes the whole picture pale and
 * bright. The darkest half percent of the picture is brought down to DARK_AT, slowly, so that nobody sees it move, and by no
 * more than DARK_MOST; where something darker comes into the picture it goes back eight times as fast. White stays. */
#define DARK_AT 18
#define DARK_MOST 40
static void dark_field(calm_t *m) {
    if (m->dark_n) {
        unsigned c = 0;
        int b = 0;
        while (b < DARK_BINS && (c += m->dark[b]) <= m->dark_n / 200) b++;
        int to = b - DARK_AT;
        to = (to < 0 ? 0 : to > DARK_MOST ? DARK_MOST : to) * 256;
        m->lift += (to - m->lift) / (to > m->lift ? 64 : 8);
    }
    memset(m->dark, 0, sizeof m->dark);
    m->dark_n = 0;
}
static void dark_line(calm_t *m, const uint8_t *y) {
    for (int x = 20; x < FIELD_W - 20; x += 8) if (y[x] < DARK_BINS) m->dark[y[x]]++;
    m->dark_n += (FIELD_W - 40) / 8;
}
static int show_fade(int v, int noise) {
    return noise <= SHOW_FADE ? v : noise >= SHOW_PLAIN ? 0 : v * (SHOW_PLAIN - noise) / (SHOW_PLAIN - SHOW_FADE);
}

/* was: the colour of this line a frame ago */
static void show_line(calm_t *m, field_t *f, int k, int l, uint8_t was[2][FIELD_W / 2]) {
    uint8_t *shown = m->shown[k][l];
    if (!__atomic_load_n(&g_enhance, __ATOMIC_RELAXED)) {
        memcpy(shown, f->y[l], FIELD_W);
        return;
    }
    if (l == 0) dark_field(m);
    if (l % 4 == 0 && f->noise[l] < BURST_GOES_ON) dark_line(m, f->y[l]);
    /* the colour by the field's noise alone, or lines would differ in colour; the luma also by the line's own */
    const int noise = m->run > m->est ? m->run : m->est;
    uint8_t q[FIELD_W / 2], wide[FIELD_W / 2 + 4], *own = wide + 2;     /* colour() looks two pixels to either side */
    memset(wide, 64, 2); memset(wide + FIELD_W / 2 + 2, 64, 2);
    colour_share(f->y[l], m->steep, l == 0, 16 + show_fade(2, m->est), q, own);
    for (int p = 0; p < 2; p++) colour(f->c[p][l], was[p], q, own, m->above_c[p], l == 0);
    /* the line above as the temporal filter keeps it: not sharpened */
    show_luma(f->y[l], m->y[k][l ? l - 1 : 0], shown, show_fade(12, noise), noise, m->lift / (219 - m->lift / 256));
}

int g_calm = 1;
int g_hold_lost = 1;

/* One byte of each cache line: a prefetch may be dropped */
static void touch(const uint8_t *p, int n) { for (int i = 0; i < n; i += 64) (void)*(const volatile uint8_t *)(p + i); }
void calm_ahead(const calm_t *m, int lower, int line0, int line1) {
    const int k = lower != 0;
    for (int l = line0; l < line1 && l < m->h; l++) {
        touch(m->y[k][l], FIELD_W);
        touch(m->moved[k][l], FIELD_W);
        touch(m->shown[k][l], FIELD_W);
        for (int p = 0; p < 2; p++) touch(m->c[k][p][l], FIELD_W / 2);
    }
}
void weave_ahead(const calm_t *m, int lower, int line0, int line1) {
    const int k = lower != 0;
    for (int l = line0; l < line1 && l < m->h; l++) {
        touch(m->moved[!k][l], FIELD_W);
        touch(m->shown[!k][l], FIELD_W);
    }
}

void field_calm(calm_t *m, field_t *f, int line0, int line1) {
    const int k = f->lower != 0;
    if (m->h != f->h) {                 /* first field, or another standard: nothing to mix with */
        memset(m, 0, sizeof *m);
        memset(m->held, HOLD_MAX, sizeof m->held);
        m->h = f->h;
        m->est = m->run = 0;
    }
    if (line0 == 0) {                   /* a new field: the last one's median noise is where this one's starts */
        if (m->hist_n) { unsigned c = 0; int b = 0; while (b < 63 && (c += m->hist[b]) <= m->hist_n / 2) b++; m->est = 4 * b + 2; }
        memset(m->hist, 0, sizeof m->hist); m->hist_n = 0;
        m->run = m->est;
        if (m->seen[k] < 2) m->seen[k]++;
        m->last = k;
    }
    const int lost_ok = __atomic_load_n(&g_hold_lost, __ATOMIC_RELAXED), on = __atomic_load_n(&g_calm, __ATOMIC_RELAXED);
    for (int l = line0; l < line1; l++) {
        const int torn = f->noise[l] >= (m->burst ? BURST_GOES_ON : BURST_BEGIN);
        const int after = m->burst;     /* the line after a burst still has it: the comb filter uses two */
        m->burst = torn;
        m->torn += (torn ? 256 : 0) - (m->torn >> 8);
        /* the noise: one value per field from the last one, falling at once within this one where it is cleaner
         * (a clean band in a noisy field must not be mixed as noisy), rising slowly */
        if (l >= 10 && l + 10 < f->h) { m->hist[f->tip[l] >> 2 > 63 ? 63 : f->tip[l] >> 2]++; m->hist_n++; }
        m->run = f->tip[l] < m->run ? f->tip[l] : m->run + ((f->tip[l] - m->run) >> 3);
        int r = m->run * CALM_NOISE * 2 / 100;          /* run is x4 codes; reach8 = 8 x reach */
        r = r < CALM_REACH * 8 ? CALM_REACH * 8 : r > CALM_REACH_MAX * 8 ? CALM_REACH_MAX * 8 : r;
        m->still[l] = (uint8_t)(r / (8 * WEAVE_STILL));
        memcpy(m->above[!m->at], f->y[l], FIELD_W);
        uint8_t was[2][FIELD_W / 2];
        for (int p = 0; p < 2; p++) memcpy(was[p], m->seen[k] < 2 ? f->c[p][l] : m->c[k][p][l], FIELD_W / 2);
        if ((torn || after) && m->held[k][l] < HOLD_MAX && (m->torn < BURST_LINES * 256 || (lost_ok && f->noise[l] >= LOST_NOISE))) {
            m->held[k][l]++;
            memset(m->moved[k][l], 255, FIELD_W);       /* nothing known of it */
            memcpy(f->y[l], m->y[k][l], FIELD_W);
            for (int p = 0; p < 2; p++) memcpy(f->c[p][l], m->c[k][p][l], FIELD_W / 2);
        } else {
            if (!torn) m->held[k][l] = 0;
            if (on) spark_line(m, f, k, l);
            if (!on) {
                motion(f->y[l], m->y[k][l], m->moved[k][l]);
                memcpy(m->y[k][l], f->y[l], FIELD_W);
                for (int p = 0; p < 2; p++) memcpy(m->c[k][p][l], f->c[p][l], FIELD_W / 2);
            } else {
                calm_moved(f->y[l], m->y[k][l], m->moved[k][l], FIELD_W, r);
                /* colour: twice as far above the clean reach (colour noise is the worst of a weak picture, and colour
                 * lag the least seen), the same with a clean picture */
                for (int p = 0; p < 2; p++) calm(f->c[p][l], m->c[k][p][l], FIELD_W / 2, 2 * r - CALM_REACH * 8);
            }
        }
        show_line(m, f, k, l, was);
        m->at = !m->at;
        memcpy(m->click[k][l], f->click[l], FIELD_W / 8);
    }
}
