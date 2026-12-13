/*
 * nowplaying: screen-path spike for Sleeve.
 *
 * Renders the "Now Playing" mockup with Cairo + HarfBuzz into an offscreen
 * buffer, quantizes it to the 16 e-ink grays, copies it into /dev/fb0 and asks
 * the EPDC to refresh through FBInk's CLI. Then it animates the progress bar
 * with several waveform modes and prints how long each refresh took.
 *
 * It does NOT take the screen away from whoever owns it: run it through
 * run.sh, which pauses KOReader, saves the framebuffer and restores both.
 *
 * Usage: nowplaying <font_dir> <fbink_path> [ticks_per_mode]
 */
#include <cairo.h>
#include <cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>

#include <fcntl.h>
#include <linux/fb.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* ---------- screen ---------- */

static int W, H, STRIDE;          /* visible size and fb line length */
static uint8_t *fbmem;            /* mapped framebuffer, already offset to visible page */
static size_t fbmap_len;
static uint8_t *fbmap_base;
static cairo_surface_t *surf;     /* RGB24 offscreen canvas, W x H */
static const char *FBINK;

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int fb_open(void)
{
    int fd = open("/dev/fb0", O_RDWR);
    if (fd < 0) { perror("open /dev/fb0"); return -1; }
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f)) {
        perror("fb ioctl"); close(fd); return -1;
    }
    if (v.bits_per_pixel != 8) {
        fprintf(stderr, "expected 8bpp, got %u\n", v.bits_per_pixel); close(fd); return -1;
    }
    W = v.xres; H = v.yres; STRIDE = f.line_length;
    fbmap_len = f.smem_len;
    fbmap_base = mmap(NULL, fbmap_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (fbmap_base == MAP_FAILED) { perror("mmap"); return -1; }
    fbmem = fbmap_base + (size_t)v.yoffset * STRIDE + v.xoffset;
    fprintf(stderr, "fb: %dx%d stride %d yoffset %u\n", W, H, STRIDE, v.yoffset);
    return 0;
}

/* Copy a rectangle of the canvas to the framebuffer, quantized to 16 grays. */
static void blit(int x, int y, int w, int h)
{
    cairo_surface_flush(surf);
    const uint8_t *src = cairo_image_surface_get_data(surf);
    int sstride = cairo_image_surface_get_stride(surf);
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    for (int j = y; j < y + h; j++) {
        const uint32_t *row = (const uint32_t *)(src + (size_t)j * sstride);
        uint8_t *dst = fbmem + (size_t)j * STRIDE;
        for (int i = x; i < x + w; i++) {
            uint32_t p = row[i];
            unsigned r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
            unsigned yv = (r * 77 + g * 150 + b * 29 + 128) >> 8;  /* BT.601 luma */
            dst[i] = (uint8_t)(((yv + 8) / 17) * 17);               /* nearest of 16 levels */
        }
    }
}

/* Ask the EPDC to refresh a region and wait for it to finish. Returns ms. */
static double refresh(int x, int y, int w, int h, const char *wfm, int flash)
{
    char cmd[256];
    snprintf(cmd, sizeof cmd, "%s -q -w -W %s %s -s top=%d,left=%d,width=%d,height=%d",
             FBINK, wfm, flash ? "-f" : "", y, x, w, h);
    double t0 = now_ms();
    if (system(cmd) != 0) fprintf(stderr, "fbink failed: %s\n", cmd);
    return now_ms() - t0;
}

/* ---------- color & text ---------- */

static void gray(cairo_t *cr, int v) { cairo_set_source_rgb(cr, v / 255.0, v / 255.0, v / 255.0); }

enum { F_DISPLAY, F_DISPLAY_IT, F_TEXT, F_INTER, F_INTER_MED, F_INTER_SEMI, F_COUNT };
static const char *font_files[F_COUNT] = {
    "Fraunces-Display.ttf", "Fraunces-DisplayItalic.ttf", "Fraunces-Text.ttf",
    "Inter-Regular.ttf", "Inter-Medium.ttf", "Inter-SemiBold.ttf",
};
static FT_Library ftlib;
static FT_Face hb_faces[F_COUNT];          /* used only for shaping */
static cairo_font_face_t *cr_faces[F_COUNT]; /* separate FT_Face owned by cairo */

static int fonts_load(const char *dir)
{
    if (FT_Init_FreeType(&ftlib)) return -1;
    for (int i = 0; i < F_COUNT; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, font_files[i]);
        FT_Face a, b;
        if (FT_New_Face(ftlib, path, 0, &a) || FT_New_Face(ftlib, path, 0, &b)) {
            fprintf(stderr, "cannot load %s\n", path); return -1;
        }
        hb_faces[i] = a;
        cr_faces[i] = cairo_ft_font_face_create_for_ft_face(b, 0);
    }
    return 0;
}

typedef struct {
    int font;
    double size;
    double tracking;   /* extra advance per glyph, in em */
    int tabular;       /* tnum feature */
} Style;

/* Shape text, then either measure it (draw=0) or draw it with its left edge at x. */
static double text_run(cairo_t *cr, const Style *st, double x, double baseline, const char *s, int draw)
{
    FT_Face face = hb_faces[st->font];
    FT_Set_Char_Size(face, 0, (FT_F26Dot6)(st->size * 64), 72, 72);
    hb_font_t *hf = hb_ft_font_create(face, NULL);
    hb_buffer_t *buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, s, -1, 0, -1);
    hb_buffer_guess_segment_properties(buf);
    hb_feature_t feats[2];
    unsigned nfeat = 0;
    hb_feature_from_string("kern", -1, &feats[nfeat++]);
    if (st->tabular) hb_feature_from_string("tnum", -1, &feats[nfeat++]);
    hb_shape(hf, buf, feats, nfeat);

    unsigned n;
    hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &n);
    cairo_glyph_t *g = malloc(sizeof(cairo_glyph_t) * (n ? n : 1));
    double pen = x, track = st->tracking * st->size;
    for (unsigned i = 0; i < n; i++) {
        g[i].index = info[i].codepoint;
        g[i].x = pen + pos[i].x_offset / 64.0;
        g[i].y = baseline - pos[i].y_offset / 64.0;
        pen += pos[i].x_advance / 64.0 + track;
    }
    if (n) pen -= track; /* no tracking after the last glyph */
    if (draw && n) {
        cairo_set_font_face(cr, cr_faces[st->font]);
        cairo_set_font_size(cr, st->size);
        cairo_show_glyphs(cr, g, n);
    }
    free(g);
    hb_buffer_destroy(buf);
    hb_font_destroy(hf);
    return pen - x;
}

enum { LEFT, CENTER, RIGHT };
static double text(cairo_t *cr, const Style *st, double x, double baseline, int align, const char *s)
{
    double w = text_run(cr, st, 0, 0, s, 0);
    if (align == CENTER) x -= w / 2;
    else if (align == RIGHT) x -= w;
    text_run(cr, st, x, baseline, s, 1);
    return w;
}

/* ---------- icons (24-unit grid, like the mockup's SVGs) ---------- */

typedef struct { double cx, cy, px; } Icon; /* center and rendered size */

static void icon_begin(cairo_t *cr, Icon ic, double stroke24)
{
    cairo_save(cr);
    cairo_translate(cr, ic.cx - ic.px / 2, ic.cy - ic.px / 2);
    cairo_scale(cr, ic.px / 24.0, ic.px / 24.0);
    cairo_set_line_width(cr, stroke24);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
}
static void icon_end(cairo_t *cr) { cairo_restore(cr); }

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

static void ic_chevron_down(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.6);
    cairo_move_to(cr, 6, 9); cairo_line_to(cr, 12, 15); cairo_line_to(cr, 18, 9);
    cairo_stroke(cr); icon_end(cr);
}
static void ic_more(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 0);
    for (int i = 0; i < 3; i++) { cairo_new_sub_path(cr); cairo_arc(cr, 5 + 7 * i, 12, 1.6, 0, 2 * M_PI); }
    cairo_fill(cr); icon_end(cr);
}
static void ic_heart(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.5);
    cairo_move_to(cr, 12, 20);
    cairo_curve_to(cr, 12, 20, 4.5, 15.4, 4.5, 9.9);
    cairo_curve_to(cr, 4.5, 7.6, 6.4, 5.7, 8.7, 5.7);
    cairo_curve_to(cr, 10.1, 5.7, 11.3, 6.4, 12, 7.4);
    cairo_curve_to(cr, 12.7, 6.4, 13.9, 5.7, 15.3, 5.7);
    cairo_curve_to(cr, 17.6, 5.7, 19.5, 7.6, 19.5, 9.9);
    cairo_curve_to(cr, 19.5, 15.4, 12, 20, 12, 20);
    cairo_close_path(cr);
    cairo_stroke(cr); icon_end(cr);
}
static void ic_shuffle(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.6);
    cairo_move_to(cr, 3, 7); cairo_line_to(cr, 6.5, 7);
    cairo_curve_to(cr, 10.5, 7, 12.5, 17, 16.5, 17); cairo_line_to(cr, 21, 17);
    cairo_move_to(cr, 3, 17); cairo_line_to(cr, 6.5, 17);
    cairo_curve_to(cr, 8.1, 17, 9.3, 15.4, 10.3, 13.4);
    cairo_move_to(cr, 13.7, 9.6);
    cairo_curve_to(cr, 14.7, 8, 15.6, 7, 17, 7); cairo_line_to(cr, 21, 7);
    cairo_move_to(cr, 18, 4); cairo_line_to(cr, 21, 7); cairo_line_to(cr, 18, 10);
    cairo_move_to(cr, 18, 14); cairo_line_to(cr, 21, 17); cairo_line_to(cr, 18, 20);
    cairo_stroke(cr); icon_end(cr);
}
static void ic_repeat(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.6);
    cairo_move_to(cr, 17, 3); cairo_line_to(cr, 20, 6); cairo_line_to(cr, 17, 9);
    cairo_move_to(cr, 4, 11); cairo_line_to(cr, 4, 9);
    cairo_arc(cr, 7, 9, 3, M_PI, 1.5 * M_PI); cairo_line_to(cr, 20, 6);
    cairo_move_to(cr, 7, 21); cairo_line_to(cr, 4, 18); cairo_line_to(cr, 7, 15);
    cairo_move_to(cr, 20, 13); cairo_line_to(cr, 20, 15);
    cairo_arc(cr, 17, 15, 3, 0, M_PI / 2); cairo_line_to(cr, 4, 18);
    cairo_stroke(cr); icon_end(cr);
}
static void ic_skip(cairo_t *cr, Icon ic, int next)
{
    icon_begin(cr, ic, 0);
    if (next) {
        cairo_move_to(cr, 5.5, 5.5); cairo_line_to(cr, 5.5, 18.5); cairo_line_to(cr, 15, 12); cairo_close_path(cr);
        rrect(cr, 17, 5.5, 2, 13, 1);
    } else {
        cairo_move_to(cr, 18.5, 5.5); cairo_line_to(cr, 18.5, 18.5); cairo_line_to(cr, 9, 12); cairo_close_path(cr);
        rrect(cr, 5, 5.5, 2, 13, 1);
    }
    cairo_fill(cr); icon_end(cr);
}
static void ic_pause(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 0);
    rrect(cr, 6, 4.5, 4, 15, 1); rrect(cr, 14, 4.5, 4, 15, 1);
    cairo_fill(cr); icon_end(cr);
}
static void ic_headphones(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.6);
    cairo_move_to(cr, 4, 15); cairo_line_to(cr, 4, 12);
    cairo_arc(cr, 12, 12, 8, M_PI, 2 * M_PI); cairo_line_to(cr, 20, 15);
    cairo_stroke(cr);
    rrect(cr, 3, 14, 4, 6, 1.5); rrect(cr, 17, 14, 4, 6, 1.5);
    cairo_stroke(cr); icon_end(cr);
}
static void ic_volume(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.6);
    cairo_move_to(cr, 4, 9.5); cairo_line_to(cr, 7.5, 9.5); cairo_line_to(cr, 12, 6);
    cairo_line_to(cr, 12, 18); cairo_line_to(cr, 7.5, 14.5); cairo_line_to(cr, 4, 14.5); cairo_close_path(cr);
    cairo_stroke(cr);
    cairo_arc(cr, 12, 12, 4.2, -0.78, 0.78); cairo_stroke(cr);
    cairo_arc(cr, 12, 12, 7.5, -0.9, 0.9); cairo_stroke(cr);
    icon_end(cr);
}
static void ic_list(cairo_t *cr, Icon ic)
{
    icon_begin(cr, ic, 1.8);
    cairo_move_to(cr, 4, 6); cairo_line_to(cr, 20, 6);
    cairo_move_to(cr, 4, 12); cairo_line_to(cr, 20, 12);
    cairo_move_to(cr, 4, 18); cairo_line_to(cr, 14, 18);
    cairo_stroke(cr); icon_end(cr);
}

/* ---------- layout (mockup coordinates, re-centred for the real 1272x1696) ---------- */

#define PADX 76
#define CONTENT_W (W - 2 * PADX)

static const Style S_OVERLINE = { F_INTER_MED, 26, 0.14, 0 };
static const Style S_CONTEXT  = { F_INTER_SEMI, 34, 0, 0 };
static const Style S_COVER_BY = { F_TEXT, 34, 0.2, 0 };
static const Style S_COVER_TI = { F_DISPLAY_IT, 92, 0, 0 };
static const Style S_TITLE    = { F_DISPLAY, 84, -0.01, 0 };
static const Style S_SUB      = { F_INTER, 38, 0, 0 };
static const Style S_TIME     = { F_INTER, 30, 0, 1 };
static const Style S_PILL     = { F_INTER_MED, 32, 0, 0 };

#define ART_Y 180
#define ART_S 780
#define SCRUB_Y 1176
#define SCRUB_H 86   /* bar + time labels */
#define TRACK_LEN 185.0

static void draw_cover(cairo_t *cr, double x, double y, double s)
{
    /* halftone ground */
    gray(cr, 0xee); cairo_rectangle(cr, x, y, s, s); cairo_fill(cr);
    cairo_save(cr);
    cairo_rectangle(cr, x, y, s, s); cairo_clip(cr);
    gray(cr, 0x66);
    double cell = 16, r = cell * 0.3;
    for (double py = y + cell / 2; py < y + s; py += cell)
        for (double px = x + cell / 2; px < x + s; px += cell) {
            cairo_new_sub_path(cr); cairo_arc(cr, px, py, r, 0, 2 * M_PI);
        }
    cairo_fill(cr);
    /* the sun */
    gray(cr, 0x00);
    cairo_arc(cr, x + s * 0.64, y + s * 0.38, s * 0.24, 0, 2 * M_PI); cairo_fill(cr);
    cairo_restore(cr);
    /* frame */
    gray(cr, 0x00); cairo_set_line_width(cr, 3);
    cairo_rectangle(cr, x + 1.5, y + 1.5, s - 3, s - 3); cairo_stroke(cr);
    /* sleeve type */
    double inner_bottom = y + s - 3 - 48;
    text(cr, &S_COVER_TI, x + 51, inner_bottom - 20, LEFT, "Piano Works");
    text(cr, &S_COVER_BY, x + 51, inner_bottom - 92 - 8 - 9, LEFT, "ERIK SATIE");
}

static void draw_vinyl(cairo_t *cr, double cx, double cy, double r)
{
    for (double rr = r; rr > r * 0.16; rr -= 3) {
        gray(cr, ((int)((r - rr) / 3) % 2) ? 0x33 : 0x11);
        cairo_arc(cr, cx, cy, rr, 0, 2 * M_PI); cairo_fill(cr);
    }
    gray(cr, 0x00); cairo_arc(cr, cx, cy, r * 0.16, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, cx, cy, r * 0.15, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0x00); cairo_arc(cr, cx, cy, r * 0.013 + 2, 0, 2 * M_PI); cairo_fill(cr);
}

static void fmt_time(char *out, double s, int remaining)
{
    int t = (int)(s + 0.5);
    sprintf(out, "%s%d:%02d", remaining ? "\xe2\x88\x92" : "", t / 60, t % 60);
}

/* Draws the scrubber region (bar + time labels) for a given elapsed time. */
static void draw_scrubber(cairo_t *cr, double elapsed)
{
    double x0 = PADX, x1 = W - PADX, pct = elapsed / TRACK_LEN;
    gray(cr, 0xff); cairo_rectangle(cr, 0, SCRUB_Y, W, SCRUB_H); cairo_fill(cr);
    double ty = SCRUB_Y + 20;
    gray(cr, 0xbb); cairo_rectangle(cr, x0, ty - 2, x1 - x0, 4); cairo_fill(cr);
    double kx = x0 + pct * (x1 - x0);
    gray(cr, 0x00); cairo_rectangle(cr, x0, ty - 4, kx - x0, 8); cairo_fill(cr);
    cairo_arc(cr, kx, ty, 20, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, kx, ty, 18, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0x00); cairo_arc(cr, kx, ty, 14, 0, 2 * M_PI); cairo_fill(cr);
    char a[16], b[16];
    fmt_time(a, elapsed, 0); fmt_time(b, TRACK_LEN - elapsed, 1);
    gray(cr, 0x44);
    text(cr, &S_TIME, x0, SCRUB_Y + 79, LEFT, a);
    text(cr, &S_TIME, x1, SCRUB_Y + 79, RIGHT, b);
}

static void pill(cairo_t *cr, double x, double y, double w, double h, int filled)
{
    rrect(cr, x + (filled ? 0 : 1), y + (filled ? 0 : 1), w - (filled ? 0 : 2), h - (filled ? 0 : 2), h / 2);
    gray(cr, 0x00);
    if (filled) cairo_fill(cr); else { cairo_set_line_width(cr, 2); cairo_stroke(cr); }
}

static void draw_now_playing(cairo_t *cr, double elapsed)
{
    gray(cr, 0xff); cairo_paint(cr);
    gray(cr, 0x00);

    /* top bar */
    ic_chevron_down(cr, (Icon){ PADX + 56, 96, 56 });
    ic_more(cr, (Icon){ W - PADX - 56, 96, 56 });
    gray(cr, 0x55); text(cr, &S_OVERLINE, W / 2.0, 83, CENTER, "PLAYING FROM ALBUM");
    gray(cr, 0x00); text(cr, &S_CONTEXT, W / 2.0, 127, CENTER, "Piano Works");

    /* record peeking out of the sleeve */
    draw_vinyl(cr, PADX + 352 + 380, ART_Y + 10 + 380, 380);
    draw_cover(cr, PADX, ART_Y, ART_S);

    /* title */
    gray(cr, 0x00);
    text(cr, &S_TITLE, PADX, 1069, LEFT, "Gymnop\xc3\xa9" "die No. 1");
    double w = 0;
    gray(cr, 0x44); w += text(cr, &S_SUB, PADX, 1136, LEFT, "Erik Satie ");
    gray(cr, 0x88); w += text(cr, &S_SUB, PADX + w, 1136, LEFT, "\xc2\xb7");
    gray(cr, 0x44); text(cr, &S_SUB, PADX + w, 1136, LEFT, " 1888");
    gray(cr, 0x00); ic_heart(cr, (Icon){ W - PADX - 56, 1090, 60 });

    draw_scrubber(cr, elapsed);

    /* transport: centres spread like flex space-between */
    double cy = 1384, play = W / 2.0;
    double gap = (CONTENT_W - (4 * 112 + 196)) / 4.0;
    double c1 = PADX + 56, c2 = c1 + 56 + gap + 56, c4 = W - PADX - 56 - 112 - gap, c5 = W - PADX - 56;
    gray(cr, 0x00);
    ic_shuffle(cr, (Icon){ c1, cy, 52 });
    ic_skip(cr, (Icon){ c2, cy, 76 }, 0);
    cairo_arc(cr, play, cy, 98, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); ic_pause(cr, (Icon){ play, cy, 84 });
    gray(cr, 0x00);
    ic_skip(cr, (Icon){ c4, cy, 76 }, 1);
    ic_repeat(cr, (Icon){ c5, cy, 52 });

    /* bottom row */
    double rule = H - 56 - 110;
    cairo_rectangle(cr, PADX, rule, CONTENT_W, 2); cairo_fill(cr);
    double py = rule + 22, ph = 88, mid = py + ph / 2;
    double tw = text_run(cr, &S_PILL, 0, 0, "Headphones", 0);
    pill(cr, PADX, py, 20 + 44 + 16 + tw + 28, ph, 0);
    ic_headphones(cr, (Icon){ PADX + 20 + 22, mid, 44 });
    text(cr, &S_PILL, PADX + 20 + 44 + 16, mid + 11, LEFT, "Headphones");

    double uw = 28 + 44 + 14 + text_run(cr, &S_PILL, 0, 0, "Up next", 0) + 28;
    double ux = W - PADX - uw;
    pill(cr, ux, py, uw, ph, 1);
    gray(cr, 0xff);
    ic_list(cr, (Icon){ ux + 28 + 22, mid, 44 });
    text(cr, &S_PILL, ux + 28 + 44 + 14, mid + 11, LEFT, "Up next");
    gray(cr, 0x00);
    ic_volume(cr, (Icon){ ux - 8 - 56, mid, 52 });
}

/* ---------- main: draw, then benchmark progress-bar refreshes ---------- */

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <font_dir> <fbink> [ticks]\n", argv[0]); return 2; }
    FBINK = argv[2];
    int ticks = argc > 3 ? atoi(argv[3]) : 5;
    if (fb_open() || fonts_load(argv[1])) return 1;
    fprintf(stderr, "cairo %s, harfbuzz %s\n", cairo_version_string(), hb_version_string());

    surf = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
    cairo_t *cr = cairo_create(surf);
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
    cairo_set_font_options(cr, fo);

    double elapsed = 102; /* 1:42, as in the mockup */
    double t0 = now_ms();
    draw_now_playing(cr, elapsed);
    double t_draw = now_ms() - t0;
    t0 = now_ms();
    blit(0, 0, W, H);
    double t_blit = now_ms() - t0;
    double t_full = refresh(0, 0, W, H, "GC16", 1);
    printf("full screen: render %.0f ms, blit %.0f ms, GC16 flash refresh %.0f ms\n", t_draw, t_blit, t_full);
    fflush(stdout);
    FILE *shot = fopen("/var/tmp/sleeve-shot.raw", "wb"); /* exact pixels as sent to the panel */
    if (shot) {
        for (int j = 0; j < H; j++) fwrite(fbmem + (size_t)j * STRIDE, 1, W, shot);
        fclose(shot);
    }
    sleep(4);

    const char *modes[] = { "DU", "GL16", "REAGL", "GC16" };
    for (unsigned m = 0; m < sizeof modes / sizeof *modes; m++) {
        double sum = 0, mx = 0, rsum = 0;
        for (int i = 0; i < ticks; i++) {
            elapsed += 1;
            double a = now_ms();
            draw_scrubber(cr, elapsed);
            blit(0, SCRUB_Y, W, SCRUB_H);
            double r = now_ms() - a;
            double t = refresh(0, SCRUB_Y, W, SCRUB_H, modes[m], 0);
            sum += t; rsum += r; if (t > mx) mx = t;
            usleep(1000 * 1000);
        }
        printf("progress bar %-6s: refresh avg %.0f ms, max %.0f ms; render+blit avg %.1f ms\n",
               modes[m], sum / ticks, mx, rsum / ticks);
        fflush(stdout);
        sleep(2);
    }

    /* leave the frame on screen for a moment so it can be looked at */
    sleep(6);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    munmap(fbmap_base, fbmap_len);
    return 0;
}
