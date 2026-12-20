// SPDX-License-Identifier: AGPL-3.0-or-later
/* picture.c: a decoded field to the NV12 picture the video plane shows. The display has no
 * plane scaler (/proc/display/feature), so this is the scaler. */
#ifndef ANALOG_PICTURE_H
#define ANALOG_PICTURE_H
#include <stdint.h>

#define FIELD_W  640
#define FIELD_H  288            /* PAL; NTSC has 240 lines */
#define PIC_W    1440           /* 4:3 on the 1920x1080 panel */
#define PIC_WIDE 1920           /* 16:9, from a camera that squeezes it into the same signal */
#define PIC_2X_W 1280           /* Native 2x: exact 2x width (640 -> 1280), 4:3 */
#define PIC_H    1080
#define PIC_2X_H 960            /* Native 2x: exact 2x NTSC height (480 -> 960), centred */

/* One field as the decoder drew it, before scaling. */
typedef struct {
    int h;                      /* lines */
    int lower;                  /* its lines lie between (below) those of the other field */
    uint64_t t_us;              /* when its last samples arrived */
    uint8_t noise[FIELD_H];     /* per line, the decoder's line_noise */
    uint8_t tip[FIELD_H];       /* per line, the decoder's tip_noise: the picture's noise in luma codes, x4 */
    uint8_t click[FIELD_H][FIELD_W / 8];    /* per line, the decoder's click marks, a bit a pixel */
    uint8_t y[FIELD_H][FIELD_W];
    uint8_t c[2][FIELD_H][FIELD_W / 2];     /* Cb, Cr */
} field_t;

/* Which field is it? The decoder measures where in a line the vertical sync began: at the start
 * of one or in its middle. One noisy measurement must not make the picture jump by a line, so
 * the pattern over the last fields decides (alternating, or always the same from cameras that
 * send no interlace). */
typedef struct { int alternating, constant; unsigned n; } parity_t;
int parity_next(parity_t *p, float vsync_line_fraction);

/* The picture's size for this run, e.g. PIC_W x PIC_H, PIC_WIDE x PIC_H, or PIC_2X_W x PIC_2X_H; before anything else here */
void picture_init(int width, int height);
/* Lines [line0, line1) of the decoder's picture (f->h is set) */
void field_lines_from_argb(field_t *f, const uint32_t *argb, int line0, int line1);

/* Less grain where the picture stands still: a line is mixed with what was shown of it one frame ago,
 * the more the more alike the two are over a few pixels. Where something moves nothing is mixed, and
 * it needs no later field, so it adds no delay.
 * Lines torn by a short burst (Wi-Fi: 5 to 15 lines) are replaced by those of one frame ago, as long as the
 * picture around them is clean and not more than HOLD_MAX times in a row: what comes in from a weak
 * transmitter is shown as it is, never held. With g_hold_lost, lines with nothing of the picture left (the signal gone) are
 * held too, however many, up to HOLD_MAX times. */
#define BURST_BEGIN 5           /* line_noise; bright spots and text stay below */
#define BURST_GOES_ON 3
#define BURST_LINES 32          /* torn lines, of the last few hundred, that are still bursts */
#define HOLD_MAX 2
#define DARK_BINS 80
#define LOST_NOISE 15           /* line_noise of a line that is noise from end to end */
typedef struct {
    int h;
    int burst, torn;                    /* the line before was torn; leaky count of them, in 1/256 */
    int seen[2];                        /* fields of each parity mixed so far, to 2 */
    unsigned hist[64], hist_n;          /* this field's tip noise, in codes, of the lines away from the edges */
    int est, run;                       /* the last field's median and this line's running noise, x4 */
    int at;
    uint8_t above[2][FIELD_W];          /* [at]: the line before as the decoder drew it, before any repair; the other is for this one */
    uint8_t click[2][FIELD_H][FIELD_W / 8];         /* the last field's click marks, by field->lower */
    uint8_t held[2][FIELD_H];           /* times in a row; HOLD_MAX also while there is nothing to hold */
    uint8_t y[2][FIELD_H][FIELD_W], c[2][2][FIELD_H][FIELD_W / 2];      /* by field->lower */
    uint8_t shown[2][FIELD_H][FIELD_W]; /* by field->lower: y as shown, sharpened; the weave takes its lines from here */
    uint8_t steep[FIELD_W / 2];         /* the line before's steepness of luma */
    uint8_t above_c[2][FIELD_W / 2];    /* the line before's colour as smoothed */
    unsigned dark[DARK_BINS], dark_n;   /* this field's luma below DARK_BINS, of every 8th pixel; pixels counted */
    int lift;                           /* codes the camera's black lies too high, x256 */
    int last;                           /* the last field's lower */
    uint8_t moved[2][FIELD_H][FIELD_W]; /* by field->lower: how far a pixel was from the frame before, over 5 pixels */
    uint8_t still[FIELD_H];             /* per line of this field: up to which of that it is noise */
} calm_t;
void field_calm(calm_t *m, field_t *f, int line0, int line1);     /* lines in order; line0 == 0 begins a field */
/* What field_calm needs of the last fields for these lines, and what the weave does, into the cache: for the time before they
 * come in. It changes nothing but when the memory is waited for. */
void calm_ahead(const calm_t *m, int lower, int line0, int line1);
void weave_ahead(const calm_t *m, int lower, int line0, int line1);
extern int g_calm;                      /* 0: no mixing with the frame before (the setting temporal_filter) */
extern int g_hold_lost;                 /* the setting hold_lost_lines */
extern int g_enhance;                   /* sharper, cleaner and stronger colour (the setting enhance_picture) */
extern int g_weave;                     /* still parts from both fields (the setting enhance_picture too) */

/* The flight controller's OSD chip draws its text one line higher in every lower field, although the
 * field lies only half a line lower: scaled like the camera's picture, the text shakes by half a
 * line. So blocks with text in them (hard white next to black) are placed by the chip's rule.
 * Whether it applies is seen from the white pixels per line of successive fields. */
#define OSD_BLOCK 16
typedef struct { int16_t line; uint8_t w[4]; } row_tap_t;    /* the filter's top line but one, weights */
/* The lines across are kept for the last RING field lines only: written for all of a field they went through the
 * cache to memory and back. A row's four lines and a chunk of eight fit; one that is gone is made again. */
#define RING 16
typedef struct {
    _Alignas(64) uint8_t across[RING][PIC_WIDE];        /* Y, by field line % RING */
    _Alignas(64) uint8_t across_c[2][RING][PIC_WIDE / 2];   /* Cb, Cr */
    int16_t ring[RING];                     /* the field line in each, -1: none */
    uint8_t text[FIELD_H][PIC_WIDE / OSD_BLOCK];
    uint16_t white[2][FIELD_H];             /* per line: this field's and the one before */
    int h, lower, osd;                      /* osd > 0: the rule applies */
    int alone;                              /* fields in a row that were not woven, to 2 */
    int taps_h, taps_out_h;                 /* field and picture heights the tables below are for */
    row_tap_t luma[2][PIC_H], text_taps[2][PIC_H], chroma[2][PIC_H / 2];  /* by lower */
    int16_t need[2][2][PIC_H / 2];          /* [lower][osd > 0][row / 2]: picture_ready's lowest line */
    /* Weaving: the picture is made of both fields' lines, 2 h of them. This field's are every other one; between them
     * lies the last field's line where nothing moved, and where something did one made from this field alone. What
     * stands still is then the same picture in every field: alone, each field's 240 lines show thin edges and the OSD's
     * text half a line higher or lower than the other's, 30 times a second. It needs no text rule: the chip's lines,
     * a line off in one field, become pairs of equal lines, and the rows' filter is soft enough not to show them as
     * steps. The colour stays the field's own. */
    const calm_t *weave;                    /* NULL: this field alone */
    row_tap_t frame[PIC_H];                 /* line: of the 2 h */
    int16_t need_weave[2][PIC_H / 2];
    _Alignas(64) uint8_t mid[RING][PIC_WIDE];   /* the lines between, scaled across (not in Native 2x), by line % RING */
    int16_t mids[RING];                     /* the line in each, -1: none */
} scaler_t;                                 /* one per thread of use */
/* Before the field's first line */
void picture_begin(scaler_t *s, const field_t *f);
/* With field_calm's state before this field: can it be woven with the last one? */
int picture_weaves(const calm_t *m, const field_t *f);
/* If so, after picture_begin: weave it. m must not go on to the next field before this one's last rows are made. */
void picture_weave(scaler_t *s, const calm_t *m);
/* First across for the field's lines, then down for the picture's rows [row0, row1) (even numbers)
 * whose source lines (two above, two below) are done. Both can follow a field that is still
 * coming in. */
void picture_across(scaler_t *s, const field_t *f, int line0, int line1);
/* With the field's first `lines` lines there: the picture's rows before this one can be made (from: some are known to be) */
int picture_ready(const scaler_t *s, const field_t *f, int from, int lines);
void picture_down(scaler_t *s, const field_t *f, uint8_t *y, uint8_t *uv, int stride, int row0, int row1);
#endif
