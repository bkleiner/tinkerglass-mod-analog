// SPDX-License-Identifier: AGPL-3.0-or-later
/* picture.c on the host, and built for aarch64 its NEON paths: both must give the checksums in main(). */
#include "../view/picture.c"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define SHOWN_SUM 0xfe7c40aeu
#define CALM_SUM 0x5e02b89cu

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s: ", #c); printf(__VA_ARGS__); puts(""); } } while (0)

static field_t f;
static scaler_t s;
static uint32_t argb[FIELD_H * FIELD_W];
#define STRIDE 2048
static int width, height;               /* the picture's: PIC_W x PIC_H, PIC_WIDE x PIC_H, PIC_2X_W x PIC_2X_H */
static uint8_t out[STRIDE * PIC_H * 3 / 2];
#define Y(row, x)  out[(row) * STRIDE + (x)]
#define UV(row, x) out[(height + (row)) * STRIDE + (x)]

static void scale(void) {
    picture_begin(&s, &f);
    picture_across(&s, &f, 0, f.h);
    picture_down(&s, &f, out, out + STRIDE * height, STRIDE, 0, height);
}
static void fill(uint32_t c) { for (int i = 0; i < FIELD_H * FIELD_W; i++) argb[i] = c; }

/* A field of one grey; lines [from, to) are torn: white, and the decoder says noise */
static void torn_field(calm_t *m, int lower, int grey, int from, int to, int noise) {
    f.h = 240; f.lower = lower;
    memset(f.c, 128, sizeof f.c);
    memset(f.noise, 0, sizeof f.noise);
    for (int l = 0; l < 240; l++) memset(f.y[l], l >= from && l < to ? 235 : grey, FIELD_W);
    for (int l = from; l < to; l++) f.noise[l] = (uint8_t)noise;
    for (int l = 0; l < 240; l += 8) field_calm(m, &f, l, l + 8);
}
static int white(void) { int n = 0; for (int l = 0; l < 240; l++) n += f.y[l][300] > 200; return n; }

static void bursts(void) {
    static calm_t m;
    torn_field(&m, 0, 60, 100, 106, 9);
    CHECK(white() == 6, "the first field has nothing to hold: %d", white());
    for (int i = 0; i < 4; i++) torn_field(&m, i & 1, 60, 0, 0, 0);
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 0, "a burst is hidden: %d", white());
    CHECK(f.y[103][300] == 60 && f.y[106][300] == 60, "by the line of a frame ago, and the line after it: %d %d", f.y[103][300], f.y[106][300]);
    CHECK(f.y[99][300] == 120 && f.y[107][300] == 120, "the lines around it are today's: %d %d", f.y[99][300], f.y[107][300]);
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 0, "a second time: %d", white());
    torn_field(&m, 0, 120, 100, 106, 9);
    CHECK(white() == 6, "not a third time, nothing is held for long: %d", white());
    for (int i = 0; i < 4; i++) torn_field(&m, i & 1, 120, 0, 0, 0);
    torn_field(&m, 0, 120, 100, 106, BURST_BEGIN - 1);
    CHECK(white() == 6, "a bright spot stays: %d", white());
    /* a weak transmitter: noise everywhere. Once it is, nothing is held */
    for (int i = 0; i < 8; i++) torn_field(&m, i & 1, 120, 0, 0, 0);
    torn_field(&m, 0, 120, 0, 240, 9);
    CHECK(white() >= 240 - BURST_LINES * 5 / 4, "the snow comes through at once: %d", white());
    torn_field(&m, 1, 120, 0, 240, 9);
    CHECK(white() == 240, "and then all of it: %d", white());
}

/* Every pixel across by the rule itself: cubic filter (not Native 2x), lines two at a time and one alone */
static void across_by_rule(void) {
    int bad = 0;
    for (int l0 = 0; l0 < f.h; l0 += 3) {
        picture_across(&s, &f, l0, l0 + 2 < f.h ? l0 + 2 : f.h);
        picture_across(&s, &f, l0 + 2 < f.h ? l0 + 2 : f.h, l0 + 3 < f.h ? l0 + 3 : f.h);
        for (int l = l0; l < l0 + 3 && l < f.h; l++) for (int p = 0; p < 3; p++) for (int x = 0, out_w = p ? width / 2 : width, in = p ? FIELD_W / 2 : FIELD_W; x < out_w; x++) {
            const uint8_t *src = p ? f.c[p - 1][l] : f.y[l], *got = p ? s.across_c[p - 1][l % RING] : s.across[l % RING];
            const double at = (x + 0.5) * in / out_w - 0.5;
            const int x0 = (int)floor(at);
            const taps_t t = cubic(at - x0);
            int v[4];
            for (int j = 0; j < 4; j++) { const int k = x0 - 1 + j; v[j] = src[k < 0 ? 0 : k >= in ? in - 1 : k]; }
            bad += got[x] != tap4(v[0], v[1], v[2], v[3], t.w);
        }
    }
    CHECK(!bad, "%d wide: %d pixels not by the rule", width, bad);
}

/* want: the checksum of the pictures below. In 4:3 it is that of the scaler before it had a second width; a change of the filter or of the
 * text's rule on purpose changes both */
static void pictures(int w, int h_out, uint32_t want_sum) {
    uint32_t sum = 2166136261u;
    width = w;
    height = h_out;
    picture_init(w, h_out);
    memset(&s, 0, sizeof s);

    static const struct { uint32_t c; int y, u, v; } flat[] = {
        { 0xff000000, 16, 128, 128 }, { 0xffffffff, 235, 128, 128 }, { 0xffff0000, 63, 102, 240 },
        { 0xff00ff00, 172, 42, 26 }, { 0xff0000ff, 32, 240, 118 } };
    for (unsigned i = 0; i < sizeof flat / sizeof *flat; i++) {
        fill(flat[i].c); f.h = 240; field_lines_from_argb(&f, argb, 0, 240); f.lower = i & 1; scale();
        int ok = 1;
        for (int r = 0; r < height; r++) for (int x = 0; x < width; x++) ok &= abs(Y(r, x) - flat[i].y) <= 1;
        for (int r = 0; r < height / 2; r++) for (int x = 0; x < width; x += 2)
            ok &= abs(UV(r, x) - flat[i].u) <= 1 && abs(UV(r, x + 1) - flat[i].v) <= 1;
        CHECK(ok, "flat %08x: got %d %d %d", flat[i].c, Y(500, 700), UV(250, 700), UV(250, 701));
    }

    /* A field that grows: the same picture as from the whole one, although the lines to come hold rubbish, and no row waits
     * for a line more than its filter needs */
    for (int v = 0; v < 8; v++) {
        static field_t all;
        static scaler_t g;
        static uint8_t want[STRIDE * PIC_H * 3 / 2], got[sizeof want];
        all.h = v & 1 ? 288 : 240; all.lower = v >> 1 & 1;
        for (int l = 0; l < all.h; l++) for (int x = 0; x < FIELD_W; x++) {
            all.y[l][x] = (x / 9 + l / 5) % 4 == 0 ? (x / 3 % 3 ? 235 : 20) : (uint8_t)(rand() % 200 + 20);
            all.c[0][l][x / 2] = (uint8_t)rand(); all.c[1][l][x / 2] = (uint8_t)rand();
        }
        memset(&g, 0, sizeof g);
        picture_begin(&g, &all);
        g.osd = v >> 2 & 1;
        picture_across(&g, &all, 0, all.h);
        picture_down(&g, &all, want, want + STRIDE * height, STRIDE, 0, height);
        f = all;
        memset(f.y, 0x77, sizeof f.y); memset(f.c, 0x77, sizeof f.c);
        memset(&g, 0x77, sizeof g);
        memset(&g.white, 0, sizeof g.white); g.h = 0;
        picture_begin(&g, &f);
        g.osd = v >> 2 & 1;
        int rows = 0, waits = 0;
        for (int l = 0, e; l < f.h; l = e) {
            e = l + 1 + rand() % 6;
            if (e > f.h) e = f.h;
            memcpy(f.y[l], all.y[l], (size_t)(e - l) * FIELD_W);
            for (int p = 0; p < 2; p++) memcpy(f.c[p][l], all.c[p][l], (size_t)(e - l) * FIELD_W / 2);
            picture_across(&g, &f, l, e);
            const int r = picture_ready(&g, &f, rows, e);
            if (r > rows) picture_down(&g, &f, got, got + STRIDE * height, STRIDE, rows, r);
            rows = r;
            if (e < f.h && e - rows * f.h / height > 3) waits++;
        }
        CHECK(rows == height && !waits, "%d lines, lower %d: %d rows, %d times more than 3 lines behind", f.h, f.lower, rows, waits);
        int bad = 0;
        for (int r = 0; r < height * 3 / 2; r++) bad += memcmp(want + r * STRIDE, got + r * STRIDE, width) != 0;
        CHECK(!bad, "%d lines, lower %d, text %d: %d rows differ", f.h, f.lower, g.osd, bad);
    }

    /* A slope seen by both fields of one frame must land on the same rows: no bobbing */
    for (int h = 240; h <= 288; h += 48) {
        int at[2][PIC_H];
        for (int lower = 0; lower < 2; lower++) {
            f.h = h; f.lower = lower;
            for (int l = 0; l < h; l++) memset(f.y[l], 16 + (2 * l + lower) * 200 / (2 * h), FIELD_W);
            memset(f.c, 128, sizeof f.c);
            scale();
            for (int r = 0; r < height; r++) at[lower][r] = Y(r, 720);
        }
        int worst = 0;
        for (int r = 12; r < height - 12; r++) { int d = abs(at[0][r] - at[1][r]); if (d > worst) worst = d; }
        CHECK(worst <= 1, "h=%d: the fields differ by %d", h, worst);
    }

    /* Noise: edges stay inside the picture, and a checksum to compare C with NEON */
    unsigned seed = 1;
    for (int i = 0; i < FIELD_H * FIELD_W; i++) { seed = seed * 1103515245u + 12345u; argb[i] = seed ^ (seed >> 13); }
    for (int h = 240; h <= 288; h += 48) for (int lower = 0; lower < 2; lower++) for (int text = 0; text < 2; text++) {
        memset(out, 7, sizeof out);
        f.h = h; field_lines_from_argb(&f, argb, 0, h); f.lower = lower;
        for (int l = 10; l < h; l += 20) for (int x = 40; x < 600; x += 50) for (int k = 0; k < 6; k++) {       /* the OSD's text: white, black edges */
            memset(&f.y[l + k][x], 16, 9); memset(&f.y[l + k][x + 2], 235, 5);
        }
        picture_begin(&s, &f);
        s.osd = text ? OSD_SURE : -OSD_SURE;
        if (width != PIC_2X_W) across_by_rule();
        picture_across(&s, &f, 0, h);
        picture_down(&s, &f, out, out + STRIDE * height, STRIDE, 0, height);
        int ok = 1;
        for (int r = 0; r < height * 3 / 2; r++) for (int x = width; x < STRIDE; x++) ok &= out[r * STRIDE + x] == 7;
        CHECK(ok, "wrote outside the picture");
        for (int r = 0; r < height * 3 / 2; r++) for (int x = 0; x < width; x++) sum = (sum ^ out[r * STRIDE + x]) * 16777619u;
    }
    CHECK(sum == want_sum, "%dx%d: checksum %08x, not %08x", width, height, sum, want_sum);

    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 50; i++) { f.h = 240; field_lines_from_argb(&f, argb, 0, 240); scale(); }
    clock_gettime(CLOCK_MONOTONIC, &b);
    fprintf(stderr, "%dx%d: %.2f ms per field\n", width, height, ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6) / 50);
}

/* ---- grain and sparks ---- */
static uint32_t rs = 12345u;
static int rnd(void) { rs = rs * 1103515245u + 12345u; return (int)(rs >> 16 & 0x7fff); }
static double gauss(void) { double a = (rnd() + 1) / 32769.0, b = rnd() / 32768.0; return sqrt(-2 * log(a)) * cos(6.283185307 * b); }
static int clampi(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
/* a field of a picture (pic(l, x)) with noise of sd codes, the decoder's tip noise saying so */
static void noisy_field(int lower, double sd, int (*pic)(int, int, int), int t) {
    f.h = 240; f.lower = lower;
    memset(f.noise, 0, sizeof f.noise); memset(f.click, 0, sizeof f.click);
    for (int l = 0; l < 240; l++) { f.tip[l] = (uint8_t)(sd / 1.9 * 4 > 255 ? 255 : sd / 1.9 * 4);   /* the tip's noise is the picture's / 1.9 */
        for (int x = 0; x < FIELD_W; x++) f.y[l][x] = (uint8_t)clampi(pic(l, x, t) + (int)lrint(sd * gauss()));
        for (int x = 0; x < FIELD_W / 2; x++) f.c[0][l][x] = f.c[1][l][x] = (uint8_t)clampi(128 + (int)lrint(sd * gauss())); }
}
static void calm_all(calm_t *m) { for (int l = 0; l < 240; l += 8) field_calm(m, &f, l, l + 8); }
static int flat_pic(int l, int x, int t) { (void)l; (void)x; (void)t; return 120; }
/* a 20-code step moving 4 pixels a field to the right */
static int step_pic(int l, int x, int t) { (void)l; return x < 200 + 4 * t ? 140 : 120; }
static double rms_vs(int (*pic)(int, int, int), int t) { double e = 0; long n = 0; for (int l = 20; l < 220; l++) for (int x = 40; x < 600; x++) { const double d = f.y[l][x] - pic(l, x, t); e += d * d; n++; } return sqrt(e / n); }

static void grain(void) {
    /* checksum of the mixing over noisy fields at three noise levels: the same on the host and with NEON */
    { static calm_t m; uint32_t sum = 2166136261u; rs = 7;
      for (int i = 0; i < 24; i++) { noisy_field(i & 1, i < 8 ? 2 : i < 16 ? 9 : 30, step_pic, i); calm_all(&m);
          for (int l = 0; l < 240; l++) for (int x = 0; x < FIELD_W; x++) sum = (sum ^ f.y[l][x]) * 16777619u;
          for (int l = 0; l < 240; l++) for (int x = 0; x < FIELD_W / 2; x++) sum = (sum ^ f.c[0][l][x] ^ (uint32_t)f.c[1][l][x] << 8) * 16777619u; }
      CHECK(sum == CALM_SUM, "mixing checksum %08x, not %08x", sum, CALM_SUM); }
    /* a still picture: less grain, clean or noisy (the reach follows the noise) */
    for (int k = 0; k < 2; k++) { static calm_t m; const double sd = k ? 25 : 4; memset(&m, 0, sizeof m); rs = 11;
        for (int i = 0; i < 12; i++) { noisy_field(i & 1, sd, flat_pic, i); calm_all(&m); }
        const double r = rms_vs(flat_pic, 0);
        CHECK(r < sd * (k ? 0.92 : 0.65), "still, noise %.0f: %.2f left", sd, r); }
    /* a moving 20-code step at a weak signal (noise 25): what is left of the last frame behind it is small against the
     * noise (offline: recv/NOTES.md) */
    { static calm_t m; rs = 13; double behind = 0; int nb = 0;
      for (int i = 0; i < 16; i++) { noisy_field(i & 1, 25, step_pic, i); calm_all(&m);
          if (i >= 8) for (int l = 20; l < 220; l++) for (int x = 200 + 4 * i - 2 * 4; x < 200 + 4 * i; x++) { behind += 140 - f.y[l][x]; nb++; } }
      behind /= nb;
      CHECK(behind < 2, "a 20-code step leaves %.1f codes of the last frame behind it", behind); }
}

/* a field with one dark dot (a click) at (l, x), marked or not; mark_only: the mark without the dot */
static void dot_field(calm_t *m, int lower, int grey, int l0, int x0, int dot, int mark) {
    f.h = 240; f.lower = lower;
    memset(f.noise, 0, sizeof f.noise); memset(f.tip, 0, sizeof f.tip); memset(f.click, 0, sizeof f.click);
    memset(f.y, grey, sizeof f.y); memset(f.c, 128, sizeof f.c);
    if (dot) for (int x = x0; x < x0 + 3; x++) f.y[l0][x] = 20;
    if (mark) for (int x = x0 - 2; x < x0 + 5; x++) f.click[l0][x >> 3] |= (uint8_t)(1u << (x & 7));
    calm_all(m);
}
static void sparks(void) {
    static calm_t m;
    for (int i = 0; i < 4; i++) dot_field(&m, i & 1, 200, 0, 0, 0, 0);
    dot_field(&m, 0, 200, 100, 300, 1, 1);
    CHECK(f.y[100][301] > 150, "a marked click is mended: %d", f.y[100][301]);
    dot_field(&m, 1, 200, 100, 300, 1, 0);
    CHECK(f.y[100][301] < 100, "a dot without a mark stays: %d", f.y[100][301]);
    /* a dark stroke the decoder marks in every field (a far-deviating VTX's text) is picture: kept from the second on */
    dot_field(&m, 0, 200, 120, 400, 1, 1);
    dot_field(&m, 1, 200, 0, 0, 0, 0);
    dot_field(&m, 0, 200, 120, 400, 1, 1);
    CHECK(f.y[120][401] < 100, "a mark at the same place as in the last field of this parity: not mended: %d", f.y[120][401]);
    /* nothing mended is carried on: after strong -> marks everywhere -> strong, a thin white line is back at once */
    static calm_t w;
    for (int i = 0; i < 6; i++) { dot_field(&w, i & 1, 60, 0, 0, 0, 0); for (int x = 100; x < 110; x++) f.y[50][x] = 235; }
    for (int i = 0; i < 6; i++) { f.h = 240; f.lower = i & 1; memset(f.noise, 0, sizeof f.noise); memset(f.tip, 0, sizeof f.tip);
        memset(f.click, 0xff, sizeof f.click); memset(f.y, 60, sizeof f.y); memset(f.c, 128, sizeof f.c);
        for (int x = 100; x < 110; x++) f.y[50][x] = 235;
        calm_all(&w);
        CHECK(f.y[50][105] > 200, "a line marked from end to end is left alone, field %d: %d", i, f.y[50][105]); }
}

/* White text with black edges over a moving picture, as an OSD chip draws it: one field line higher in the lower field.
 * The scaler has to notice by itself and keep the text on the same rows. */
static void text_steady(void) {
    static scaler_t s;
    picture_init(PIC_W, PIC_H);
    memset(&s, 0, sizeof s);
    double at[2] = { 0, 0 };
    for (int k = 0; k < 60; k++) {
        f.h = 240; f.lower = k & 1;
        memset(f.c, 128, sizeof f.c);
        for (int l = 0; l < 240; l++) for (int x = 0; x < FIELD_W; x++) f.y[l][x] = (uint8_t)(70 + ((x + 3 * k) / 16 + l / 12) % 5 * 10);
        for (int top = 30; top < 210; top += 30) for (int l = top; l < top + 9; l++) for (int x = 40; x < 600; x += 24) for (int i = -2; i < 8; i++)
            f.y[l - f.lower][x + i] = i < 0 || i > 5 || l == top || l == top + 8 ? 8 : 235;
        picture_begin(&s, &f);
        picture_across(&s, &f, 0, 240);
        picture_down(&s, &f, out, out + STRIDE * PIC_H, STRIDE, 0, PIC_H);
        double sum = 0, wt = 0;
        for (int r = 100 * PIC_H / 240; r < 140 * PIC_H / 240; r++) for (int x = 0; x < PIC_W; x++) { const int v = Y(r, x) - 190; if (v > 0) { sum += (double)r * v; wt += v; } }
        if (k >= 40) at[f.lower] += sum / wt / 10;
    }
    CHECK(s.osd > 0, "the text is not recognised: %d", s.osd);
    CHECK(fabs(at[1] - at[0]) < 0.5, "text moves %.2f rows between the fields", fabs(at[1] - at[0]));
}

/* ---- weaving ---- */
/* The camera's picture on both fields' lines: an edge, stripes and a slope, `shift` pixels to the left */
static int scene(int row, int x, int shift) {
    x += shift;
    if (row >= 100 && row < 103) return 200;                            /* thinner than two of a field's lines */
    if (row >= 200 && row < 260) return (x / 24 + row / 5) & 1 ? 180 : 60;
    return row > 300 + (x % 640) / 8 ? 150 : 70;
}
/* The chip's text: white with a black edge, the same line of it in both fields */
static int text_at(int l, int x) {
    if (l < 60 || l >= 78 || x < 200 || x >= 420) return -1;
    const int cx = (x - 200) % 24, cl = l - 60;
    return cx < 3 || cx > 15 ? -1 : cx < 5 || cx > 13 || cl < 2 || cl > 15 ? 30 : 235;
}
static void camera(int i, int h, int speed, int text) {
    f.h = h; f.lower = i & 1;
    memset(f.c, 128, sizeof f.c);
    memset(f.noise, 0, sizeof f.noise);
    for (int l = 0; l < h; l++) for (int x = 0; x < FIELD_W; x++) {
        const int t = text ? text_at(l + f.lower, x) : -1;
        f.y[l][x] = (uint8_t)(t >= 0 ? t : scene(2 * l + f.lower, x, i * speed));
    }
}
static calm_t wm;
/* As the scaler thread has it: lines come in pieces, and the rows that are ready go out */
static void show(int pieces) {
    picture_begin(&s, &f);
    if (picture_weaves(&wm, &f)) picture_weave(&s, &wm);
    for (int l = 0, rows = 0; l < f.h;) {
        const int e = pieces && l + 8 < f.h ? l + 8 : f.h;
        field_calm(&wm, &f, l, e);
        picture_across(&s, &f, l, e);
        l = e;
        const int r = picture_ready(&s, &f, rows, l);
        if (r > rows) picture_down(&s, &f, out, out + STRIDE * height, STRIDE, rows, r);
        rows = r;
    }
}
/* The mean difference of two pictures in a row, in codes, of the rows [a, b) of 480 */
static double flutter(int h, int speed, int text, int on, int a, int b) {
    static uint8_t was[sizeof out];
    g_weave = on;
    memset(&wm, 0, sizeof wm);
    memset(&s, 0, sizeof s);
    double sum = 0;
    for (int i = 0; i < 40; i++) {
        camera(i, h, speed, text);
        memcpy(was, out, sizeof out);
        show(1);
    }
    long n = 0;
    for (int r = a * height / 480; r < b * height / 480; r++) for (int x = 200 * width / 640; x < 420 * width / 640; x++, n++) sum += abs(Y(r, x) - was[r * STRIDE + x]);
    g_weave = 1;
    return sum / n;
}
static void weaving(int w, int h_out) {
    static uint8_t whole[sizeof out];
    width = w; height = h_out;
    picture_init(w, h_out);
    for (int h = 240; h <= 288; h += 48) {
        const double alone = flutter(h, 0, 1, 0, 60, 470), woven = flutter(h, 0, 1, 1, 60, 470);
        /* enhanced, black is still being brought down, less than a code a field */
        CHECK(alone > 2 && woven <= (g_enhance ? 0.3 : 0), "%dx%d, %d lines: a still picture moves by %.2f codes, alone %.2f", w, h_out, h, woven, alone);
        /* every line fast enough to see: no line of the other field is left in it */
        for (int i = 0; i < 12; i++) { camera(i, h, 7, 0); show(1); }
        int comb = 0;
        const int k = f.lower;
        for (int l = 103; l < 127; l++) for (int x = 0; x < FIELD_W; x++) {
            /* stripes 2.5 lines high: between two equal lines of this field lies that colour */
            uint8_t line[FIELD_W];
            if (!x) weave_mid(&s, &f, l, line);
            if (!x) for (int q = 0; q < FIELD_W; q++) {
                const int a = f.y[l - k][q], b = f.y[l - k + 1][q];
                comb += a == b && f.y[l - k - 1][q] == a && f.y[l - k + 2][q] == a && abs(line[q] - a) > 12;
            }
        }
        CHECK(!comb, "%dx%d, %d lines: %d pixels of the other field where the picture moves", w, h_out, h, comb);
        /* the same in pieces as all at once */
        calm_t *before = malloc(sizeof wm);
        *before = wm;
        memset(out, 0, sizeof out);
        camera(12, h, 1, 1); show(0); memcpy(whole, out, sizeof out);
        wm = *before;
        memset(out, 0, sizeof out);
        camera(12, h, 1, 1); show(1);
        CHECK(!memcmp(whole, out, sizeof out), "%dx%d, %d lines: in pieces another picture", w, h_out, h);
        free(before);
    }
    /* two fields of the same kind in a row (one lost, no interlace): this one alone */
    camera(2, 240, 0, 0); show(1); camera(2, 240, 0, 0); show(1);
    CHECK(!s.weave, "woven with a field of the same kind");
}

/* ---- sharper, cleaner colour ---- */
/* Stripes 4 pixels wide at the left, a flat part with a step of text height, one colour all over */
static void show_field(calm_t *m, int lower, int tip, int cb) {
    f.h = 240; f.lower = lower;
    memset(f.noise, 0, sizeof f.noise); memset(f.click, 0, sizeof f.click); memset(f.tip, tip, sizeof f.tip);
    memset(f.c[0], cb, sizeof f.c[0]); memset(f.c[1], 128, sizeof f.c[1]);
    for (int l = 0; l < 240; l++) for (int x = 0; x < FIELD_W; x++)
        f.y[l][x] = (uint8_t)(x < 200 ? (x & 2 ? 120 : 100) : x < 400 ? 100 : x < 500 ? 24 : 200);
    calm_all(m);
}
static int swing(void) { int lo = 255, hi = 0; for (int x = 100; x < 120; x++) { lo = mn(lo, f.y[100][x]); hi = mx(hi, f.y[100][x]); } return hi - lo; }
static void shown(void) {
    static calm_t m;
    for (int on = 0; on < 2; on++) {
        g_enhance = on;
        memset(&m, 0, sizeof m);
        for (int i = 0; i < 30; i++) show_field(&m, i & 1, 0, 168);
        const int w = swing();
        CHECK(on ? w > 24 : w == 20, "%d: stripes of 20 codes are %d", on, w);
        CHECK(f.y[100][300] == (on ? 82 : 100) && f.c[0][100][150] == (on ? 171 : 168), "%d: flat parts, 100 (darker by the curve) and 168: %d %d", on, f.y[100][300], f.c[0][100][150]);
        CHECK(f.c[0][100][250] == (on ? 128 : 168), "%d: the colour beside an edge as steep as the text's is %d", on, f.c[0][100][250]);
        int lo = 255, hi = 0;
        for (int x = 480; x < 520; x++) { lo = mn(lo, f.y[100][x]); hi = mx(hi, f.y[100][x]); }
        CHECK(lo >= 24 - 12 * on && hi <= 200 + 12 * on, "%d: an edge from 24 to 200 goes from %d to %d", on, lo, hi);
        CHECK(!memcmp(m.shown[1][100], f.y[100], FIELD_W) && m.y[1][100][101] == 100, "the weave has what is shown, the temporal filter what it was");
    }
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 4; i++) show_field(&m, i & 1, 0, 88);
    CHECK(f.c[0][100][150] == 85, "88 is %d", f.c[0][100][150]);
    for (int i = 0; i < 4; i++) show_field(&m, i & 1, 0, 130);
    CHECK(f.c[0][100][150] == 128, "two codes of colour are noise: %d", f.c[0][100][150]);
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 6; i++) show_field(&m, i & 1, 60, 168);
    CHECK(swing() <= 20 && swing() >= 16 && f.c[0][100][150] == 166, "a weak link: nothing sharpened, colour no stronger: %d %d", swing(), f.c[0][100][150]);
    /* colour in white as the text's none, in the dark less; blotches and grain of a camera in the dark are smoothed */
    for (int k = 0; k < 3; k++) {
        static const int grey[3] = { 235, 24, 120 };
        double d[2] = { 0, 0 };
        for (int on = 0; on < 2; on++) {
            g_enhance = on;
            memset(&m, 0, sizeof m);
            rs = 5;
            noisy_field(0, 0, flat_pic, 0);
            memset(f.y, grey[k], sizeof f.y); memset(f.c, 168, sizeof f.c);
            calm_all(&m);
            if (on) CHECK(k == 0 ? f.c[0][100][150] == 128 : k == 1 ? f.c[0][100][150] < 145 && f.c[0][100][150] > 130 : f.c[0][100][150] == 171, "168 at luma %d is %d", grey[k], f.c[0][100][150]);
            memset(&m, 0, sizeof m);
            noisy_field(0, 2, flat_pic, 0); memset(f.tip, 0, sizeof f.tip);
            calm_all(&m);
            double mean = 0;                                  /* the curve makes it darker */
            for (int l = 20; l < 220; l++) for (int x = 40; x < 280; x++) mean += f.y[l][x] / (200.0 * 240);
            for (int l = 20; l < 220; l++) for (int x = 40; x < 280; x++) d[on] += abs(f.c[0][l][x] - 128) + fabs(f.y[l][x] - mean);
        }
        CHECK(d[1] < d[0] * 0.6, "grain: %.0f, was %.0f", d[1], d[0]);
    }
    /* a camera whose black is at 50: down to near black within seconds, white stays; back at once when something is black */
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 620; i++) {
        noisy_field(i & 1, 0, flat_pic, 0);
        for (int l = 0; l < 240; l++) { memset(f.y[l], 50, 100); memset(f.y[l] + 400, 235, 100); if (i >= 600) memset(f.y[l] + 100, 20, 60); }
        const int was = m.lift;
        calm_all(&m);
        CHECK(abs(m.lift - was) <= (i < 600 ? 128 : 1024), "black moves by %d/256 codes in a field", m.lift - was);
        if (i == 599) CHECK(f.y[100][50] <= 20 && f.y[100][450] == 235 && f.y[100][300] < 95, "50, 120 and 235 are %d, %d and %d", f.y[100][50], f.y[100][300], f.y[100][450]);
    }
    CHECK(f.y[100][50] >= 36 && f.y[100][130] >= 16, "with something black in it, 50 is %d", f.y[100][50]);
    /* the OSD's white over a yellow wall, clipped by its colour to 218: no colour is left in it; the wall keeps its own */
    memset(&m, 0, sizeof m);
    noisy_field(0, 0, flat_pic, 0);
    memset(f.y, 185, sizeof f.y); memset(f.c[0], 70, sizeof f.c[0]); memset(f.c[1], 140, sizeof f.c[1]);
    for (int l = 90; l < 110; l++) memset(f.y[l] + 300, 218, 8);
    calm_all(&m);
    CHECK(f.c[0][100][151] == 128 && f.c[1][100][151] == 128 && f.c[0][100][50] < 72, "text over yellow is %d %d, the wall %d", f.c[0][100][151], f.c[1][100][151], f.c[0][100][50]);
    /* dots of the colour carrier in the line under white text, turned every frame: gone; under text that went: no rest of it */
    for (int gone = 0; gone < 2; gone++) {
        int lo = 255, hi = 0;
        memset(&m, 0, sizeof m);
        for (int i = 0; i < 22; i++) {
            noisy_field(i & 1, 0, flat_pic, 0);
            memset(f.y, 165, sizeof f.y); memset(f.c, 128, sizeof f.c);
            if (!gone || i < 20) for (int l = 90; l < 100; l++) for (int x = 300; x < 340; x++) f.y[l][x] = !gone || x % 8 < 4 ? 235 : 60;
            if (!gone) for (int x = 300; x < 340; x++) f.y[100][x] = (uint8_t)(165 + lrint(35 * cos(x * 6.2832 / 3.4 + (i / 2 & 1) * 3.1416)));
            calm_all(&m);
        }
        for (int x = 306; x < 334; x++) { const int v = f.y[gone ? 95 : 100][x]; lo = mn(lo, v); hi = mx(hi, v); }
        CHECK(hi - lo <= 14, "%s differ by %d", gone ? "where text was, pixels" : "under text, pixels", hi - lo);
    }
    /* a white upright stroke, a bar beside it that ends: the line where both are no longer full white has no dark pixel in the stroke */
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 12; i++) {
        noisy_field(i & 1, 0, flat_pic, 0);
        memset(f.y, 110, sizeof f.y); memset(f.c, 128, sizeof f.c);
        for (int l = 80; l < 120; l++) { memset(f.y[l] + 300, l == 100 ? 205 : 235, 8); if (l >= 95 && l < 100) memset(f.y[l] + 308, 235, 20); }
        calm_all(&m);
    }
    CHECK(f.y[100][306] >= f.y[100][304] - 4, "beside the bar's end the stroke is %d, in its middle %d", f.y[100][306], f.y[100][304]);
    /* the same from the goggles: the A of "ACRO", a narrow stroke, below its bar (2026-12-20; the 213 became 156) */
    static const uint8_t stroke[3][12] = { { 89, 154, 210, 226, 233, 233, 234, 235, 235, 235, 235, 235 },
        { 92, 153, 205, 213, 174, 111, 77, 60, 48, 44, 51, 84 }, { 87, 153, 206, 224, 183, 96, 47, 33, 23, 25, 26, 63 } };
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 12; i++) {
        noisy_field(i & 1, 0, flat_pic, 0);
        memset(f.y, 60, sizeof f.y); memset(f.c, 128, sizeof f.c);
        for (int l = 80; l < 120; l++) memcpy(f.y[l] + 300, stroke[l < 100 ? 0 : l == 100 ? 1 : 2], 12);
        calm_all(&m);
    }
    CHECK(f.y[100][303] >= 195, "the 213 of a narrow stroke below a bar is %d", f.y[100][303]);
    static const uint8_t tops[2][12] = { { 33, 33, 34, 43, 40, 32, 28, 26, 24, 26, 27, 25 }, { 26, 34, 70, 142, 187, 204, 171, 105, 57, 35, 31, 28 } };
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 12; i++) {
        noisy_field(i & 1, 0, flat_pic, 0);
        memset(f.y, 30, sizeof f.y); memset(f.c, 128, sizeof f.c);
        for (int l = 80; l < 120; l++) memcpy(f.y[l] + 300, tops[l >= 100], 12);
        calm_all(&m);
    }
    CHECK(f.y[100][305] >= 185, "the 204 in the first line of a thin stroke is %d", f.y[100][305]);
    /* false colour down a steep upright edge, the opposite one a frame later: neither red nor green */
    int most = 0;
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 24; i++) {
        noisy_field(i & 1, 0, flat_pic, 0);
        memset(f.y, 150, sizeof f.y); memset(f.c, 128, sizeof f.c);
        for (int l = 80; l < 120; l++) {
            memset(f.y[l] + 300, 235, 4); memset(f.y[l] + 304, 20, 6); memset(f.y[l] + 310, 235, 4);
            memset(f.c[1][l] + 148, i / 2 & 1 ? 158 : 98, 12);
        }
        calm_all(&m);
        if (i >= 12) for (int l = 80; l < 120; l++) for (int x = 148; x < 160; x++) most = mx(most, abs(f.c[1][l][x] - 128));
    }
    CHECK(most <= 2, "false colour at an upright edge is %d", most);
    /* the same with NEON */
    uint32_t sum = 2166136261u;
    rs = 21;
    memset(&m, 0, sizeof m);
    for (int i = 0; i < 12; i++) {
        noisy_field(i & 1, i < 6 ? 2 : 9, scene, i);
        for (int l = 0; l < 240; l += 7) for (int x = 0; x < FIELD_W; x++) f.y[l][x] = (uint8_t)rnd();
        calm_all(&m);
        for (int l = 0; l < 240; l++) for (int x = 0; x < FIELD_W; x++) sum = (sum ^ f.y[l][x] ^ (uint32_t)f.c[x & 1][l][x / 2] << 8) * 16777619u;
    }
    CHECK(sum == SHOWN_SUM, "shown checksum %08x, not %08x", sum, SHOWN_SUM);
    g_enhance = 0;
}

int main(void) {
    g_enhance = 0;        /* shown() has it on */
    pictures(PIC_W, PIC_H, 0xfab9dd1du);
    pictures(PIC_WIDE, PIC_H, 0xdc6c90a7u);
    pictures(PIC_2X_W, PIC_2X_H, 0x17661987u);

    /* Field order */
    parity_t p = { 0 };
    int bad = 0;
    for (int i = 0; i < 200; i++) {
        int got = parity_next(&p, i % 37 == 30 ? 0.5f : (i & 1) ? 0.21f : 0.71f);
        if (i > 20) bad += got != (i & 1);
    }
    CHECK(!bad, "interlaced: %d wrong", bad);
    for (int i = 0; i < 60; i++) { int got = parity_next(&p, 0.21f); if (i > 40) bad += got != 1; }
    CHECK(!bad, "progressive: %d wrong", bad);

    bursts();
    grain();
    sparks();
    text_steady();
    weaving(PIC_W, PIC_H);
    weaving(PIC_WIDE, PIC_H);
    weaving(PIC_2X_W, PIC_2X_H);
    shown();
    g_enhance = 1;    /* woven, sharpened lines stand as still */
    weaving(PIC_W, PIC_H);

    puts(fails ? "FAIL" : "ok");
    return fails != 0;
}
