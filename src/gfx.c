#include "gfx.h"
#include "common.h"

#ifndef SLEEVE_WEB
#include <cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>
#endif

#include <fcntl.h>
#if !defined(SLEEVE_HOST) && !defined(SLEEVE_WEB)
#include <linux/fb.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#ifndef SLEEVE_WEB
#include <sys/mman.h>
#endif
#include <unistd.h>

int W, H;
static int PW, PH;         /* the panel itself; W and H shrink as text grows */

/* ===================================================================== */
/* E-ink controller (MediaTek hwtcon, Kindle PW6). Structs follow FBInk's  */
/* eink/mtk-kindle.h, which mirrors the kernel's hwtcon_ioctl_cmd.h.       */
/* ===================================================================== */

#ifndef SLEEVE_WEB
struct mxcfb_rect { uint32_t top, left, width, height; };
struct mxcfb_alt_buffer_data {
    uint32_t phys_addr, width, height;
    struct mxcfb_rect alt_update_region;
};
struct mxcfb_swipe_data { uint32_t direction, steps; };
struct mxcfb_update_data_mtk {
    struct mxcfb_rect update_region;
    uint32_t waveform_mode;
    uint32_t update_mode;
    uint32_t update_marker;
    int temp;
    unsigned int flags;
    int dither_mode;
    int quant_bit;
    struct mxcfb_alt_buffer_data alt_buffer_data;
    struct mxcfb_swipe_data swipe_data;
    uint32_t hist_bw_waveform_mode;
    uint32_t hist_gray_waveform_mode;
    uint32_t ts_pxp;
    uint32_t ts_epdc;
};
struct mxcfb_update_marker_data { uint32_t update_marker, collision_test; };

#define MXCFB_SEND_UPDATE_MTK          _IOW('F', 0x2E, struct mxcfb_update_data_mtk)
#define MXCFB_WAIT_FOR_UPDATE_COMPLETE _IOWR('F', 0x2F, struct mxcfb_update_marker_data)
#endif
#define WF_DU   1
#define WF_GC16 2
#define WF_GL16 3
#define UPDATE_MODE_PARTIAL 0
#define UPDATE_MODE_FULL    1
#define TEMP_USE_AMBIENT    0x1000

static int fbfd = -1;
static uint8_t *fbmap, *fbmem;
static size_t fbmap_len;
static int fbstride;
static uint32_t marker = 1;

static cairo_surface_t *canvas;
static cairo_t *cr_;
static uint8_t *shown;          /* what the panel currently shows, W*H gray */
static uint8_t *next_;          /* the frame being presented */
static int nav_count;
#define MAX_FORCED 16
static Rect forced[MAX_FORCED];
static int nforced;

#ifdef SLEEVE_HOST
#undef MXCFB_SEND_UPDATE_MTK
#undef MXCFB_WAIT_FOR_UPDATE_COMPLETE
#define MXCFB_SEND_UPDATE_MTK 0
#define MXCFB_WAIT_FOR_UPDATE_COMPLETE 0
#define ioctl(...) 0
#endif

#ifdef SLEEVE_WEB
static void epd_update(Rect r, int wf, int full, int wait)
{
    (void)wait;
    if (r.w > 0 && r.h > 0) web_epd(fbmem, fbstride, r.x, r.y, r.w, r.h, wf, full);
}
#else
static void epd_update(Rect r, int wf, int full, int wait)
{
    if (r.w <= 0 || r.h <= 0) return;
    struct mxcfb_update_data_mtk u;
    memset(&u, 0, sizeof u);
    u.update_region.top = r.y;
    u.update_region.left = r.x;
    u.update_region.width = r.w;
    u.update_region.height = r.h;
    u.waveform_mode = wf;
    u.update_mode = full ? UPDATE_MODE_FULL : UPDATE_MODE_PARTIAL;
    u.update_marker = marker++;
    u.temp = TEMP_USE_AMBIENT;
    if (ioctl(fbfd, MXCFB_SEND_UPDATE_MTK, &u) < 0) {
        logmsg("SEND_UPDATE failed for %dx%d+%d+%d", r.w, r.h, r.x, r.y);
        return;
    }
    if (wait) {
        struct mxcfb_update_marker_data m = { u.update_marker, 0 };
        ioctl(fbfd, MXCFB_WAIT_FOR_UPDATE_COMPLETE, &m);
    }
}

#endif

static void canvas_setup(void);

#if defined(SLEEVE_HOST) || defined(SLEEVE_WEB)
int screen_open(void)
{
    PW = 1272; PH = 1696; fbstride = PW;
    fbmem = fbmap = xcalloc((size_t)PW * PH, 1);
    canvas_setup();
    memset(shown, 0xff, (size_t)PW * PH);
    return 0;
}
void screen_close(void) {}
#ifndef SLEEVE_WEB
void gfx_snapshot(const char *path)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, PW, PH);
    uint8_t *d = cairo_image_surface_get_data(s);
    int st = cairo_image_surface_get_stride(s);
    for (int y = 0; y < PH; y++)
        for (int x = 0; x < PW; x++) ((uint32_t *)(d + (size_t)y * st))[x] = 0xff000000u | fbmem[(size_t)y * PW + x] * 0x010101u;
    cairo_surface_mark_dirty(s);
    cairo_surface_write_to_png(s, path);
    cairo_surface_destroy(s);
}
#endif
#else
int screen_open(void)
{
    fbfd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fbfd < 0) { logmsg("cannot open /dev/fb0"); return -1; }
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    if (ioctl(fbfd, FBIOGET_VSCREENINFO, &v) || ioctl(fbfd, FBIOGET_FSCREENINFO, &f)) return -1;
    if (v.bits_per_pixel != 8) { logmsg("unsupported bpp %u", v.bits_per_pixel); return -1; }
    PW = v.xres; PH = v.yres; fbstride = f.line_length; fbmap_len = f.smem_len;
    fbmap = mmap(NULL, fbmap_len, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
    if (fbmap == MAP_FAILED) { logmsg("mmap failed"); return -1; }
    fbmem = fbmap + (size_t)v.yoffset * fbstride + v.xoffset;
    canvas_setup();
    for (int y = 0; y < PH; y++) memcpy(shown + (size_t)y * PW, fbmem + (size_t)y * fbstride, PW);
    logmsg("screen %dx%d stride %d", PW, PH, fbstride);
    return 0;
}

void screen_close(void)
{
    if (cr_) cairo_destroy(cr_);
    if (canvas) cairo_surface_destroy(canvas);
    if (fbmap && fbmap != MAP_FAILED) munmap(fbmap, fbmap_len);
    if (fbfd >= 0) close(fbfd);
    free(shown); free(next_);
}
#endif

static void canvas_setup(void)
{
    canvas = cairo_image_surface_create(CAIRO_FORMAT_RGB24, PW, PH);
    cr_ = cairo_create(canvas);
#ifndef SLEEVE_WEB
    cairo_font_options_t *fo = cairo_font_options_create();
    cairo_font_options_set_antialias(fo, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(fo, CAIRO_HINT_STYLE_SLIGHT);
    cairo_font_options_set_hint_metrics(fo, CAIRO_HINT_METRICS_OFF);
    cairo_set_font_options(cr_, fo);
    cairo_font_options_destroy(fo);
#endif

    shown = xmalloc((size_t)PW * PH);
    next_ = xmalloc((size_t)PW * PH);
    W = PW;
    H = PH;
}

cairo_t *gfx_cr(void) { return cr_; }

/* Bigger text is everything bigger: pages are laid out on a smaller W x H and
 * drawn enlarged. */
static double zoom_ = 1;
void gfx_set_zoom(double z)
{
    zoom_ = z;
    W = (int)(PW / z);
    H = (int)(PH / z);
    cairo_identity_matrix(cr_);
    cairo_scale(cr_, z, z);
}
int gfx_px(double v) { return (int)lround(v * zoom_); }
double gfx_unpx(double v) { return v / zoom_; }
Rect gfx_rect_px(Rect r)
{
    int x = (int)floor(r.x * zoom_), y = (int)floor(r.y * zoom_);
    return (Rect){ x, y, (int)ceil((r.x + r.w) * zoom_) - x, (int)ceil((r.y + r.h) * zoom_) - y };
}
/* Covers are made at the size they have on the panel, dithered for it: they
 * go down dot for dot, not enlarged. */
void gfx_paint(cairo_t *cr, cairo_surface_t *s, double x, double y)
{
    cairo_user_to_device(cr, &x, &y);
    cairo_save(cr);
    cairo_identity_matrix(cr);
    cairo_set_source_surface(cr, s, floor(x + 0.5), floor(y + 0.5));
    cairo_paint(cr);
    cairo_restore(cr);
}

static void quantize_canvas(void)
{
    cairo_surface_flush(canvas);
    const uint8_t *src = cairo_image_surface_get_data(canvas);
    int ss = cairo_image_surface_get_stride(canvas);
    for (int y = 0; y < PH; y++) {
        const uint32_t *row = (const uint32_t *)(src + (size_t)y * ss);
        uint8_t *dst = next_ + (size_t)y * PW;
        for (int x = 0; x < PW; x++) {
            uint32_t p = row[x];
            unsigned r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
            unsigned l = (r * 77 + g * 150 + b * 29 + 128) >> 8;
            dst[x] = (uint8_t)(((l + 8) / 17) * 17);
        }
    }
}

static void copy_rect(Rect r)
{
    for (int y = r.y; y < r.y + r.h; y++) {
        memcpy(fbmem + (size_t)y * fbstride + r.x, next_ + (size_t)y * PW + r.x, r.w);
        memcpy(shown + (size_t)y * PW + r.x, next_ + (size_t)y * PW + r.x, r.w);
    }
}

static Rect clip_rect(Rect r)
{
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > PW) r.w = PW - r.x;
    if (r.y + r.h > PH) r.h = PH - r.y;
    return r;
}

void screen_mark_dirty(Rect r)
{
    if (nforced < MAX_FORCED) forced[nforced++] = clip_rect(r);
}

void screen_feedback(Rect r)
{
    r = clip_rect(r);
    if (r.w <= 0 || r.h <= 0) return;
    for (int y = r.y; y < r.y + r.h; y++) {
        uint8_t *row = fbmem + (size_t)y * fbstride;
        for (int x = r.x; x < r.x + r.w; x++) row[x] = 255 - shown[(size_t)y * PW + x];
    }
    epd_update(r, WF_DU, 0, 0);
    screen_mark_dirty(r);
}

/* Diff the new frame against the panel in 32-row bands, merge touching
 * bands into rectangles, and refresh only those. */
void gfx_present(enum Present kind)
{
    double t0 = now_ms();
    quantize_canvas();

    enum { BAND = 32 };
    Rect rects[64];
    int nr = 0;
    Rect cur = { 0, 0, 0, 0 };
    int open_ = 0;
    for (int by = 0; by < PH; by += BAND) {
        int bh = MIN(BAND, PH - by);
        int x0 = PW, x1 = -1;
        for (int y = by; y < by + bh; y++) {
            const uint8_t *a = shown + (size_t)y * PW, *b = next_ + (size_t)y * PW;
            if (!memcmp(a, b, PW)) continue;
            int l = 0, r = PW - 1;
            while (a[l] == b[l]) l++;
            while (a[r] == b[r]) r--;
            if (l < x0) x0 = l;
            if (r > x1) x1 = r;
        }
        for (int i = 0; i < nforced; i++) {
            Rect f = forced[i];
            if (f.y < by + bh && f.y + f.h > by) {
                if (f.x < x0) x0 = f.x;
                if (f.x + f.w - 1 > x1) x1 = f.x + f.w - 1;
            }
        }
        if (x1 >= x0) {
            if (open_) {
                int nx0 = MIN(cur.x, x0), nx1 = MAX(cur.x + cur.w - 1, x1);
                cur.x = nx0; cur.w = nx1 - nx0 + 1; cur.h = by + bh - cur.y;
            } else {
                cur = (Rect){ x0, by, x1 - x0 + 1, bh };
                open_ = 1;
            }
        } else if (open_) {
            if (nr < (int)ARRAY_LEN(rects)) rects[nr++] = cur;
            open_ = 0;
        }
    }
    if (open_ && nr < (int)ARRAY_LEN(rects)) rects[nr++] = cur;
    nforced = 0;

    if (kind == P_FLASH) {
        copy_rect((Rect){ 0, 0, PW, PH });
        epd_update((Rect){ 0, 0, PW, PH }, WF_GC16, 1, 1);
        nav_count = 0;
        return;
    }
    if (!nr) return;

    int area = 0;
    for (int i = 0; i < nr; i++) area += rects[i].w * rects[i].h;
    if (kind == P_NAV) {
        nav_count++;
        /* Clear ghosting with a flash every few big changes. */
        if (nav_count >= 6 && area > PW * PH / 3) {
            copy_rect((Rect){ 0, 0, PW, PH });
            epd_update((Rect){ 0, 0, PW, PH }, WF_GC16, 1, 0);
            nav_count = 0;
            logmsg("present flash %.0f ms", now_ms() - t0);
            return;
        }
    }
    int wf = kind == P_FAST ? WF_DU : kind == P_UPDATE ? WF_GL16 : WF_GC16;
    for (int i = 0; i < nr; i++) {
        copy_rect(rects[i]);
        epd_update(rects[i], wf, 0, 0);
    }
}

void screen_flash(void)
{
    epd_update((Rect){ 0, 0, PW, PH }, WF_GC16, 1, 1);
}

static int dark_;
void gfx_set_theme(int dark) { dark_ = dark; }
/* Every colour goes through here, so the dark theme is one flip. Pictures
 * (covers) are painted from surfaces and keep their own tones. */
void gray(cairo_t *cr, int v)
{
    if (dark_) v = 255 - v;
    cairo_set_source_rgb(cr, v / 255.0, v / 255.0, v / 255.0);
}
/* ===================================================================== */
/* Text                                                                    */
/* ===================================================================== */

#ifdef SLEEVE_WEB   /* the page has the same fonts and lays the letters out itself */
int fonts_load(const char *dir) { (void)dir; return 0; }
typedef struct { char *g; int n; double width; } Run;

static Run shape(const Style *st, const char *s, int len)
{
    Run r = { .n = len < 0 ? (int)strlen(s) : len };
    r.g = xmalloc((size_t)r.n + 1);
    memcpy(r.g, s, (size_t)r.n);
    r.g[r.n] = 0;
    r.width = web_text_width(st->font, st->size, st->tracking * st->size, st->tabular, r.g, r.n);
    return r;
}

static void draw_run(cairo_t *cr, const Style *st, Run *r, double x, double y)
{
    if (r->n) web_text_draw(cr, st->font, st->size, st->tracking * st->size, st->tabular, r->g, r->n, x, y);
}
#else
static const char *font_files[F_COUNT] = {
    "Fraunces-Display.ttf", "Fraunces-DisplayItalic.ttf", "Fraunces-Text.ttf",
    "Inter-Regular.ttf", "Inter-Medium.ttf", "Inter-SemiBold.ttf", "Inter-Bold.ttf",
};
static FT_Library ftlib;
static FT_Face shape_faces[F_COUNT];        /* HarfBuzz sizes these freely */
static cairo_font_face_t *draw_faces[F_COUNT]; /* a separate FT_Face per font, owned by cairo */

int fonts_load(const char *dir)
{
    if (FT_Init_FreeType(&ftlib)) return -1;
    for (int i = 0; i < F_COUNT; i++) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s", dir, font_files[i]);
        FT_Face a, b;
        int e = FT_New_Face(ftlib, path, 0, &a);
        if (!e && (e = FT_New_Face(ftlib, path, 0, &b))) FT_Done_Face(a);
        if (e && i == F_INTER_BOLD) {   /* the upload and Plex addresses and the quick-panel name use it: SemiBold will do */
            logmsg("cannot load font %s (FreeType error 0x%x), using SemiBold", path, e);
            shape_faces[i] = shape_faces[F_INTER_SEMI];
            draw_faces[i] = cairo_font_face_reference(draw_faces[F_INTER_SEMI]);
            continue;
        }
        if (e) {
            logmsg("cannot load font %s (FreeType error 0x%x)", path, e);
            return -1;
        }
        shape_faces[i] = a;
        draw_faces[i] = cairo_ft_font_face_create_for_ft_face(b, 0);
    }
    return 0;
}

typedef struct {
    cairo_glyph_t *g;
    unsigned n;
    double width;
} Run;

static Run shape(const Style *st, const char *s, int len)
{
    Run run = { 0 };
    FT_Face face = shape_faces[st->font];
    FT_Set_Char_Size(face, 0, (FT_F26Dot6)(st->size * 64), 72, 72);
    hb_font_t *hf = hb_ft_font_create(face, NULL);
    hb_buffer_t *buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, s, len, 0, len);
    hb_buffer_guess_segment_properties(buf);
    hb_feature_t feats[2];
    unsigned nf = 0;
    hb_feature_from_string("kern", -1, &feats[nf++]);
    if (st->tabular) hb_feature_from_string("tnum", -1, &feats[nf++]);
    hb_shape(hf, buf, feats, nf);
    unsigned n;
    hb_glyph_info_t *info = hb_buffer_get_glyph_infos(buf, &n);
    hb_glyph_position_t *pos = hb_buffer_get_glyph_positions(buf, &n);
    run.g = xmalloc(sizeof(cairo_glyph_t) * (n ? n : 1));
    run.n = n;
    double pen = 0, track = st->tracking * st->size;
    for (unsigned i = 0; i < n; i++) {
        run.g[i].index = info[i].codepoint;
        run.g[i].x = pen + pos[i].x_offset / 64.0;
        run.g[i].y = -pos[i].y_offset / 64.0;
        pen += pos[i].x_advance / 64.0 + (i + 1 < n ? track : 0);
    }
    run.width = pen;
    hb_buffer_destroy(buf);
    hb_font_destroy(hf);
    return run;
}

static void draw_run(cairo_t *cr, const Style *st, Run *run, double x, double y)
{
    if (!run->n) return;
    for (unsigned i = 0; i < run->n; i++) { run->g[i].x += x; run->g[i].y += y; }
    cairo_set_font_face(cr, draw_faces[st->font]);
    cairo_set_font_size(cr, st->size);
    cairo_show_glyphs(cr, run->g, run->n);
}
#endif

double text_w(const Style *st, const char *s)
{
    Run r = shape(st, s, -1);
    free(r.g);
    return r.width;
}

double text(cairo_t *cr, const Style *st, double x, double y, enum Align a, double maxw, const char *s)
{
    if (!s) s = "";
    Run r = shape(st, s, -1);
    if (maxw > 0 && r.width > maxw) {
        /* Cut back codepoint by codepoint until "text…" fits. */
        int len = (int)strlen(s);
        char *tmp = xmalloc(len + 4);
        while (len > 0) {
            len = utf8_prev(s, len);
            while (len > 0 && s[len - 1] == ' ') len--;
            memcpy(tmp, s, len);
            memcpy(tmp + len, "\xe2\x80\xa6", 4);
            free(r.g);
            r = shape(st, tmp, -1);
            if (r.width <= maxw) break;
        }
        free(tmp);
    }
    if (a == CENTER) x -= r.width / 2;
    else if (a == RIGHT) x -= r.width;
    draw_run(cr, st, &r, x, y);
    double w = r.width;
    free(r.g);
    return w;
}

int text_wrap(cairo_t *cr, const Style *st, double x, double y, double maxw, double lh,
              int maxlines, enum Align a, const char *s)
{
    int lines = 0;
    const char *p = s;
    while (*p && lines < maxlines) {
        while (*p == ' ') p++;
        /* take as many words as fit */
        int best = 0, i = 0, len = (int)strlen(p);
        while (i <= len) {
            if (p[i] == ' ' || p[i] == 0) {
                Run r = shape(st, p, i);
                free(r.g);
                if (r.width <= maxw || best == 0) best = i;
                if (r.width > maxw) break;
            }
            if (p[i] == 0) break;
            i++;
        }
        if (best == 0) best = len;
        char *line = xmalloc(best + 1);
        memcpy(line, p, best);
        line[best] = 0;
        int last = (lines == maxlines - 1) && p[best];
        text(cr, st, x, y + lines * lh, a, maxw, last ? p : line);
        free(line);
        p += best;
        lines++;
    }
    return lines;
}

/* ===================================================================== */
/* Shapes and icons                                                        */
/* ===================================================================== */

void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

void pill(cairo_t *cr, double x, double y, double w, double h, int filled)
{
    if (filled) { rrect(cr, x, y, w, h, h / 2); cairo_fill(cr); return; }
    rrect(cr, x + 1, y + 1, w - 2, h - 2, h / 2 - 1);
    cairo_set_line_width(cr, 2);
    cairo_stroke(cr);
}

static void ib(cairo_t *cr, Icon ic, double stroke24)
{
    cairo_save(cr);
    cairo_translate(cr, ic.cx - ic.px / 2, ic.cy - ic.px / 2);
    cairo_scale(cr, ic.px / 24.0, ic.px / 24.0);
    cairo_set_line_width(cr, stroke24);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
}
static void ie(cairo_t *cr) { cairo_restore(cr); }

void ic_chevron_down(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 6, 9); cairo_line_to(cr, 12, 15); cairo_line_to(cr, 18, 9);
    cairo_stroke(cr); ie(cr);
}
void ic_chevron_left(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 15, 6); cairo_line_to(cr, 9, 12); cairo_line_to(cr, 15, 18);
    cairo_stroke(cr); ie(cr);
}
void ic_chevron_right(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 9, 6); cairo_line_to(cr, 15, 12); cairo_line_to(cr, 9, 18);
    cairo_stroke(cr); ie(cr);
}
void ic_more(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 0);
    for (int i = 0; i < 3; i++) { cairo_new_sub_path(cr); cairo_arc(cr, 5 + 7 * i, 12, 1.6, 0, 2 * M_PI); }
    cairo_fill(cr); ie(cr);
}
void ic_heart(cairo_t *cr, Icon ic, int filled)
{
    ib(cr, ic, 1.5);
    cairo_move_to(cr, 12, 20);
    cairo_curve_to(cr, 12, 20, 4.5, 15.4, 4.5, 9.9);
    cairo_curve_to(cr, 4.5, 7.6, 6.4, 5.7, 8.7, 5.7);
    cairo_curve_to(cr, 10.1, 5.7, 11.3, 6.4, 12, 7.4);
    cairo_curve_to(cr, 12.7, 6.4, 13.9, 5.7, 15.3, 5.7);
    cairo_curve_to(cr, 17.6, 5.7, 19.5, 7.6, 19.5, 9.9);
    cairo_curve_to(cr, 19.5, 15.4, 12, 20, 12, 20);
    cairo_close_path(cr);
    if (filled) cairo_fill_preserve(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_shuffle(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 3, 7); cairo_line_to(cr, 6.5, 7);
    cairo_curve_to(cr, 10.5, 7, 12.5, 17, 16.5, 17); cairo_line_to(cr, 21, 17);
    cairo_move_to(cr, 3, 17); cairo_line_to(cr, 6.5, 17);
    cairo_curve_to(cr, 8.1, 17, 9.3, 15.4, 10.3, 13.4);
    cairo_move_to(cr, 13.7, 9.6);
    cairo_curve_to(cr, 14.7, 8, 15.6, 7, 17, 7); cairo_line_to(cr, 21, 7);
    cairo_move_to(cr, 18, 4); cairo_line_to(cr, 21, 7); cairo_line_to(cr, 18, 10);
    cairo_move_to(cr, 18, 14); cairo_line_to(cr, 21, 17); cairo_line_to(cr, 18, 20);
    cairo_stroke(cr); ie(cr);
}
void ic_repeat(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 17, 3); cairo_line_to(cr, 20, 6); cairo_line_to(cr, 17, 9);
    cairo_move_to(cr, 4, 11); cairo_line_to(cr, 4, 9);
    cairo_arc(cr, 7, 9, 3, M_PI, 1.5 * M_PI); cairo_line_to(cr, 20, 6);
    cairo_move_to(cr, 7, 21); cairo_line_to(cr, 4, 18); cairo_line_to(cr, 7, 15);
    cairo_move_to(cr, 20, 13); cairo_line_to(cr, 20, 15);
    cairo_arc(cr, 17, 15, 3, 0, M_PI / 2); cairo_line_to(cr, 4, 18);
    cairo_stroke(cr); ie(cr);
}
void ic_skip(cairo_t *cr, Icon ic, int next)
{
    ib(cr, ic, 0);
    if (next) {
        cairo_move_to(cr, 5.5, 5.5); cairo_line_to(cr, 5.5, 18.5); cairo_line_to(cr, 15, 12); cairo_close_path(cr);
        rrect(cr, 17, 5.5, 2, 13, 1);
    } else {
        cairo_move_to(cr, 18.5, 5.5); cairo_line_to(cr, 18.5, 18.5); cairo_line_to(cr, 9, 12); cairo_close_path(cr);
        rrect(cr, 5, 5.5, 2, 13, 1);
    }
    cairo_fill(cr); ie(cr);
}
void ic_pause(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 0);
    rrect(cr, 6, 4.5, 4, 15, 1); rrect(cr, 14, 4.5, 4, 15, 1);
    cairo_fill(cr); ie(cr);
}
void ic_play(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 0);
    cairo_move_to(cr, 7.5, 4.5); cairo_line_to(cr, 7.5, 19.5); cairo_line_to(cr, 19.5, 12); cairo_close_path(cr);
    cairo_fill(cr); ie(cr);
}
void ic_headphones(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 4, 15); cairo_line_to(cr, 4, 12);
    cairo_arc(cr, 12, 12, 8, M_PI, 2 * M_PI); cairo_line_to(cr, 20, 15);
    cairo_stroke(cr);
    rrect(cr, 3, 14, 4, 6, 1.5); rrect(cr, 17, 14, 4, 6, 1.5);
    cairo_stroke(cr); ie(cr);
}
void ic_volume(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 4, 9.5); cairo_line_to(cr, 7.5, 9.5); cairo_line_to(cr, 12, 6);
    cairo_line_to(cr, 12, 18); cairo_line_to(cr, 7.5, 14.5); cairo_line_to(cr, 4, 14.5); cairo_close_path(cr);
    cairo_stroke(cr);
    cairo_new_sub_path(cr); cairo_arc(cr, 12, 12, 4.2, -0.78, 0.78); cairo_stroke(cr);
    cairo_new_sub_path(cr); cairo_arc(cr, 12, 12, 7.5, -0.9, 0.9); cairo_stroke(cr);
    ie(cr);
}
void ic_list(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 4, 6); cairo_line_to(cr, 20, 6);
    cairo_move_to(cr, 4, 12); cairo_line_to(cr, 20, 12);
    cairo_move_to(cr, 4, 18); cairo_line_to(cr, 14, 18);
    cairo_stroke(cr); ie(cr);
}
void ic_bars(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 0);
    rrect(cr, 3, 9, 3.5, 11, 1); rrect(cr, 10.25, 4, 3.5, 16, 1); rrect(cr, 17.5, 12, 3.5, 8, 1);
    cairo_fill(cr); ie(cr);
}
void ic_close(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 6, 6); cairo_line_to(cr, 18, 18);
    cairo_move_to(cr, 18, 6); cairo_line_to(cr, 6, 18);
    cairo_stroke(cr); ie(cr);
}
void ic_sliders(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    static const double ys[3] = { 6, 12, 18 }, ks[3] = { 15, 8, 13 };
    for (int i = 0; i < 3; i++) {
        cairo_move_to(cr, 3, ys[i]); cairo_line_to(cr, ks[i] - 2.2, ys[i]);
        cairo_move_to(cr, ks[i] + 2.2, ys[i]); cairo_line_to(cr, 21, ys[i]);
        cairo_new_sub_path(cr); cairo_arc(cr, ks[i], ys[i], 2.2, 0, 2 * M_PI);
    }
    cairo_stroke(cr); ie(cr);
}
void ic_search(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_new_sub_path(cr);
    cairo_arc(cr, 10.5, 10.5, 6.5, 0, 2 * M_PI);
    cairo_move_to(cr, 15.5, 15.5); cairo_line_to(cr, 20, 20);
    cairo_stroke(cr); ie(cr);
}
void ic_plus(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 12, 5); cairo_line_to(cr, 12, 19);
    cairo_move_to(cr, 5, 12); cairo_line_to(cr, 19, 12);
    cairo_stroke(cr); ie(cr);
}
void ic_minus(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 5, 12); cairo_line_to(cr, 19, 12);
    cairo_stroke(cr); ie(cr);
}
void ic_refresh(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 7.5, -M_PI * 0.3, M_PI * 1.55);
    cairo_stroke(cr);
    cairo_move_to(cr, 19.5, 3.5); cairo_line_to(cr, 18.6, 7.9); cairo_line_to(cr, 14.3, 6.6);
    cairo_stroke(cr); ie(cr);
}

void ic_cloud(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_new_sub_path(cr);
    cairo_arc(cr, 8, 14, 4, M_PI * 0.5, M_PI * 1.4);
    cairo_arc(cr, 12.5, 10, 5, M_PI * 1.1, M_PI * 1.95);
    cairo_arc(cr, 17, 14, 4, M_PI * 1.6, M_PI * 0.5);
    cairo_close_path(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_download(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 12, 4); cairo_line_to(cr, 12, 15);
    cairo_move_to(cr, 7, 10.5); cairo_line_to(cr, 12, 15.5); cairo_line_to(cr, 17, 10.5);
    cairo_move_to(cr, 5, 19.5); cairo_line_to(cr, 19, 19.5);
    cairo_stroke(cr); ie(cr);
}

/* ===================================================================== */

cairo_surface_t *gray_surface(const Gray *g)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, g->w, g->h);
    uint8_t *d = cairo_image_surface_get_data(s);
    int st = cairo_image_surface_get_stride(s);
    for (int y = 0; y < g->h; y++) {
        uint32_t *row = (uint32_t *)(d + (size_t)y * st);
        const uint8_t *src = g->px + (size_t)y * g->w;
        for (int x = 0; x < g->w; x++) row[x] = 0xff000000u | src[x] * 0x010101u;
    }
    cairo_surface_mark_dirty(s);
    return s;
}

void gray_free(Gray *g)
{
    free(g->px);
    g->px = NULL;
}

/* Quick panel icons, drawn to sit inside a 56 px round button. */
void ic_wifi(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 2.0);
    cairo_arc(cr, 12, 18.5, 14, M_PI * 1.27, M_PI * 1.73); cairo_stroke(cr);
    cairo_arc(cr, 12, 18.5, 9.5, M_PI * 1.27, M_PI * 1.73); cairo_stroke(cr);
    cairo_arc(cr, 12, 18.5, 5, M_PI * 1.27, M_PI * 1.73); cairo_stroke(cr);
    cairo_arc(cr, 12, 18.5, 1.5, 0, 2 * M_PI); cairo_fill(cr);
    ie(cr);
}
void ic_bluetooth(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.7);
    cairo_move_to(cr, 7, 7.5); cairo_line_to(cr, 16.5, 16); cairo_line_to(cr, 12, 20.5); cairo_line_to(cr, 12, 3.5);
    cairo_line_to(cr, 16.5, 8); cairo_line_to(cr, 7, 16.5);
    cairo_stroke(cr); ie(cr);
}
void ic_contrast(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.7);
    cairo_arc(cr, 12, 12, 8, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_arc(cr, 12, 12, 8, M_PI * 0.5, M_PI * 1.5); cairo_close_path(cr); cairo_fill(cr);
    ie(cr);
}
void ic_gear(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.7);
    for (int i = 0; i < 8; i++) {
        double a = i * M_PI / 4;
        cairo_move_to(cr, 12 + 7.2 * cos(a), 12 + 7.2 * sin(a));
        cairo_line_to(cr, 12 + 9.6 * cos(a), 12 + 9.6 * sin(a));
    }
    cairo_set_line_width(cr, 3.2);
    cairo_stroke(cr);
    cairo_set_line_width(cr, 1.7);
    cairo_arc(cr, 12, 12, 6.5, 0, 2 * M_PI); cairo_stroke(cr);
    ie(cr);
}
void ic_check(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 5, 12.5); cairo_line_to(cr, 10, 17.5); cairo_line_to(cr, 19.5, 7);
    cairo_stroke(cr); ie(cr);
}
void ic_chevron_wide_up(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.4);
    cairo_move_to(cr, 1, 15); cairo_line_to(cr, 12, 10); cairo_line_to(cr, 23, 15);
    cairo_stroke(cr); ie(cr);
}
void ic_arrow_left(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.8);
    cairo_move_to(cr, 20, 12); cairo_line_to(cr, 4.5, 12);
    cairo_move_to(cr, 11, 5.5); cairo_line_to(cr, 4.5, 12); cairo_line_to(cr, 11, 18.5);
    cairo_stroke(cr); ie(cr);
}

/* Settings home: one per page */
void ic_library(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    rrect(cr, 3.5, 4, 4, 16, 1); rrect(cr, 9, 4, 4, 16, 1);
    cairo_stroke(cr);
    cairo_move_to(cr, 15.2, 5.2); cairo_line_to(cr, 19, 4.2); cairo_line_to(cr, 22, 19); cairo_line_to(cr, 18.2, 20);
    cairo_close_path(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_play_circle(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI);
    cairo_stroke(cr);
    cairo_move_to(cr, 10, 8.2); cairo_line_to(cr, 16, 12); cairo_line_to(cr, 10, 15.8); cairo_close_path(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_storage(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_save(cr); cairo_translate(cr, 12, 6); cairo_scale(cr, 1, 0.38);
    cairo_arc(cr, 0, 0, 8, 0, 2 * M_PI); cairo_restore(cr);
    cairo_stroke(cr);
    cairo_move_to(cr, 4, 6); cairo_line_to(cr, 4, 18);
    cairo_move_to(cr, 20, 6); cairo_line_to(cr, 20, 18);
    cairo_stroke(cr);
    for (int k = 0; k < 2; k++) {
        cairo_save(cr); cairo_translate(cr, 12, k ? 18 : 12); cairo_scale(cr, 1, 0.38);
        cairo_arc(cr, 0, 0, 8, 0, M_PI); cairo_restore(cr);
        cairo_stroke(cr);
    }
    ie(cr);
}
void ic_info(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI);
    cairo_move_to(cr, 12, 11); cairo_line_to(cr, 12, 16.5);
    cairo_stroke(cr);
    cairo_arc(cr, 12, 7.8, 1.1, 0, 2 * M_PI);
    cairo_fill(cr); ie(cr);
}

/* Rows and menus */
void ic_disc(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_arc(cr, 12, 12, 2.6, 0, 2 * M_PI); cairo_stroke(cr);
    ie(cr);
}
void ic_person(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 8, 4, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_move_to(cr, 4.5, 20.5); cairo_curve_to(cr, 5, 15.5, 8, 13.5, 12, 13.5);
    cairo_curve_to(cr, 16, 13.5, 19, 15.5, 19.5, 20.5);
    cairo_stroke(cr); ie(cr);
}
void ic_note(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 9.5, 17.5); cairo_line_to(cr, 9.5, 5); cairo_line_to(cr, 19.5, 3.5); cairo_line_to(cr, 19.5, 15.5);
    cairo_stroke(cr);
    cairo_arc(cr, 7, 17.5, 2.5, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_arc(cr, 17, 15.5, 2.5, 0, 2 * M_PI); cairo_stroke(cr);
    ie(cr);
}
void ic_folder(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3, 18.5); cairo_line_to(cr, 3, 5.5); cairo_line_to(cr, 9, 5.5); cairo_line_to(cr, 11, 8);
    cairo_line_to(cr, 21, 8); cairo_line_to(cr, 21, 18.5); cairo_close_path(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_clock(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_move_to(cr, 12, 7); cairo_line_to(cr, 12, 12); cairo_line_to(cr, 15.5, 14);
    cairo_stroke(cr); ie(cr);
}
void ic_tag(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3.5, 4.5); cairo_line_to(cr, 11.5, 3.5); cairo_line_to(cr, 20.5, 12.5); cairo_line_to(cr, 12.5, 20.5);
    cairo_line_to(cr, 3.5, 11.5); cairo_close_path(cr);
    cairo_stroke(cr);
    cairo_arc(cr, 8, 8, 1.4, 0, 2 * M_PI); cairo_fill(cr);
    ie(cr);
}
void ic_lock(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    rrect(cr, 5, 10.5, 14, 10, 2); cairo_stroke(cr);
    cairo_move_to(cr, 8, 10.5); cairo_line_to(cr, 8, 7.5); cairo_arc(cr, 12, 7.5, 4, M_PI, 2 * M_PI); cairo_line_to(cr, 16, 10.5);
    cairo_stroke(cr); ie(cr);
}
void ic_text_size(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 2.5, 19); cairo_line_to(cr, 8.5, 5); cairo_line_to(cr, 14.5, 19);
    cairo_move_to(cr, 5, 14); cairo_line_to(cr, 12, 14);
    cairo_move_to(cr, 14.5, 19); cairo_line_to(cr, 18, 10.5); cairo_line_to(cr, 21.5, 19);
    cairo_move_to(cr, 16, 16); cairo_line_to(cr, 20, 16);
    cairo_stroke(cr); ie(cr);
}
void ic_bookmark(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 6, 3.5); cairo_line_to(cr, 18, 3.5); cairo_line_to(cr, 18, 20.5); cairo_line_to(cr, 12, 16);
    cairo_line_to(cr, 6, 20.5); cairo_close_path(cr);
    cairo_stroke(cr); ie(cr);
}
void ic_image(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    rrect(cr, 3, 4, 18, 16, 2); cairo_stroke(cr);
    cairo_move_to(cr, 3.5, 17); cairo_line_to(cr, 9, 11.5); cairo_line_to(cr, 13, 15.5); cairo_line_to(cr, 15.5, 13);
    cairo_line_to(cr, 20.5, 18);
    cairo_stroke(cr);
    cairo_arc(cr, 15.5, 8.5, 1.6, 0, 2 * M_PI); cairo_stroke(cr);
    ie(cr);
}
void ic_trash(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3.5, 6.5); cairo_line_to(cr, 20.5, 6.5);
    cairo_move_to(cr, 9, 6.5); cairo_line_to(cr, 9, 3.5); cairo_line_to(cr, 15, 3.5); cairo_line_to(cr, 15, 6.5);
    cairo_move_to(cr, 5.5, 6.5); cairo_line_to(cr, 6.8, 20.5); cairo_line_to(cr, 17.2, 20.5); cairo_line_to(cr, 18.5, 6.5);
    cairo_move_to(cr, 10, 10.5); cairo_line_to(cr, 10, 16.5);
    cairo_move_to(cr, 14, 10.5); cairo_line_to(cr, 14, 16.5);
    cairo_stroke(cr); ie(cr);
}
void ic_doc(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 5, 2.5); cairo_line_to(cr, 14, 2.5); cairo_line_to(cr, 19, 7.5); cairo_line_to(cr, 19, 21.5);
    cairo_line_to(cr, 5, 21.5); cairo_close_path(cr);
    cairo_move_to(cr, 14, 2.5); cairo_line_to(cr, 14, 7.5); cairo_line_to(cr, 19, 7.5);
    cairo_move_to(cr, 8.5, 12.5); cairo_line_to(cr, 15.5, 12.5);
    cairo_move_to(cr, 8.5, 16.5); cairo_line_to(cr, 15.5, 16.5);
    cairo_stroke(cr); ie(cr);
}
void ic_crossfade(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 2.5, 6); cairo_curve_to(cr, 10, 6, 14, 18, 21.5, 18);
    cairo_move_to(cr, 2.5, 18); cairo_curve_to(cr, 10, 18, 14, 6, 21.5, 6);
    cairo_stroke(cr); ie(cr);
}
void ic_play_next(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, 3.5, 4); cairo_line_to(cr, 10.5, 8.5); cairo_line_to(cr, 3.5, 13); cairo_close_path(cr);
    cairo_move_to(cr, 14, 6); cairo_line_to(cr, 21, 6);
    cairo_move_to(cr, 14, 11); cairo_line_to(cr, 21, 11);
    cairo_move_to(cr, 3.5, 17.5); cairo_line_to(cr, 21, 17.5);
    cairo_stroke(cr); ie(cr);
}
void ic_arrow_up(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 12, 20); cairo_line_to(cr, 12, 4.5);
    cairo_move_to(cr, 5.5, 11); cairo_line_to(cr, 12, 4.5); cairo_line_to(cr, 18.5, 11);
    cairo_stroke(cr); ie(cr);
}
void ic_arrow_down(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 12, 4); cairo_line_to(cr, 12, 19.5);
    cairo_move_to(cr, 5.5, 13); cairo_line_to(cr, 12, 19.5); cairo_line_to(cr, 18.5, 13);
    cairo_stroke(cr); ie(cr);
}
void ic_radio(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 2, 0, 2 * M_PI); cairo_fill(cr);
    for (int k = 0; k < 2; k++) {
        double r = k ? 9 : 5.5;
        cairo_new_sub_path(cr); cairo_arc(cr, 12, 12, r, -M_PI * 0.3, M_PI * 0.3);
        cairo_new_sub_path(cr); cairo_arc(cr, 12, 12, r, M_PI * 0.7, M_PI * 1.3);
    }
    cairo_stroke(cr); ie(cr);
}
void ic_power(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 13, 8, -M_PI * 0.32, M_PI * 1.32); cairo_stroke(cr);
    cairo_move_to(cr, 12, 3); cairo_line_to(cr, 12, 11.5);
    cairo_stroke(cr); ie(cr);
}
void ic_battery_row(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    rrect(cr, 2.5, 7.5, 17, 9, 1.5); cairo_stroke(cr);
    cairo_rectangle(cr, 20, 10.3, 1.8, 3.4); cairo_fill(cr);
    cairo_rectangle(cr, 4.5, 9.5, 8, 5); cairo_fill(cr);
    ie(cr);
}

/* Rows in settings, menus and lists. */
void ic_podcast(cairo_t *cr, Icon ic)   /* a microphone */
{
    ib(cr, ic, 1.6);
    rrect(cr, 9, 2.5, 6, 11.5, 3); cairo_stroke(cr);
    cairo_arc_negative(cr, 12, 11, 6.5, M_PI, 0); cairo_stroke(cr);
    cairo_move_to(cr, 12, 17.5); cairo_line_to(cr, 12, 21.5);
    cairo_move_to(cr, 8.5, 21.5); cairo_line_to(cr, 15.5, 21.5);
    cairo_stroke(cr); ie(cr);
}
void ic_speed(cairo_t *cr, Icon ic)     /* a gauge */
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 13.5, 9, M_PI * 0.85, M_PI * 2.15); cairo_stroke(cr);
    cairo_move_to(cr, 12, 13.5); cairo_line_to(cr, 16, 8.5); cairo_stroke(cr);
    cairo_arc(cr, 12, 13.5, 1.9, 0, 2 * M_PI); cairo_fill(cr);
    ie(cr);
}
static void round_arrow(cairo_t *cr, Icon ic, int fwd)
{
    ib(cr, ic, 1.6);
    if (fwd) { cairo_translate(cr, 24, 0); cairo_scale(cr, -1, 1); }
    cairo_arc(cr, 12, 13, 8, -M_PI * 0.5, M_PI * 1.08); cairo_stroke(cr);
    cairo_move_to(cr, 15, 1.8); cairo_line_to(cr, 11.5, 5); cairo_line_to(cr, 15, 8.2);
    cairo_stroke(cr); ie(cr);
}
void ic_back_secs(cairo_t *cr, Icon ic) { round_arrow(cr, ic, 0); }
void ic_fwd_secs(cairo_t *cr, Icon ic) { round_arrow(cr, ic, 1); }
void ic_globe(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 9, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_move_to(cr, 3, 12); cairo_line_to(cr, 21, 12);
    cairo_move_to(cr, 12, 3); cairo_curve_to(cr, 6.8, 8, 6.8, 16, 12, 21);
    cairo_move_to(cr, 12, 3); cairo_curve_to(cr, 17.2, 8, 17.2, 16, 12, 21);
    cairo_stroke(cr); ie(cr);
}
void ic_star(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    for (int i = 0; i < 10; i++) {
        double r = i % 2 ? 4.1 : 9.5, a = -M_PI / 2 + i * M_PI / 5;
        cairo_line_to(cr, 12 + r * cos(a), 12.6 + r * sin(a));
    }
    cairo_close_path(cr); cairo_stroke(cr); ie(cr);
}
void ic_sun(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 4.2, 0, 2 * M_PI); cairo_stroke(cr);
    for (int i = 0; i < 8; i++) {
        double a = i * M_PI / 4;
        cairo_move_to(cr, 12 + 7.2 * cos(a), 12 + 7.2 * sin(a));
        cairo_line_to(cr, 12 + 9.6 * cos(a), 12 + 9.6 * sin(a));
    }
    cairo_stroke(cr); ie(cr);
}
void ic_flame(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 12, 2.5);
    cairo_curve_to(cr, 13, 7, 18.5, 9, 18.5, 15);
    cairo_curve_to(cr, 18.5, 18.8, 15.6, 21.5, 12, 21.5);
    cairo_curve_to(cr, 8.4, 21.5, 5.5, 18.8, 5.5, 15);
    cairo_curve_to(cr, 5.5, 12.4, 7, 10.6, 8, 9.5);
    cairo_curve_to(cr, 8.4, 11, 9, 11.8, 10, 12.2);
    cairo_curve_to(cr, 9.6, 8.5, 10.2, 5, 12, 2.5);
    cairo_close_path(cr); cairo_stroke(cr); ie(cr);
}
void ic_computer(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    rrect(cr, 4.5, 5, 15, 10.5, 1.5); cairo_stroke(cr);
    cairo_move_to(cr, 2.5, 19); cairo_line_to(cr, 21.5, 19);
    cairo_stroke(cr); ie(cr);
}
void ic_send(cairo_t *cr, Icon ic)      /* a paper plane */
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 21, 3.5); cairo_line_to(cr, 2.5, 10.5); cairo_line_to(cr, 9.5, 13.8); cairo_line_to(cr, 13, 20.8);
    cairo_close_path(cr);
    cairo_move_to(cr, 21, 3.5); cairo_line_to(cr, 9.5, 13.8);
    cairo_stroke(cr); ie(cr);
}

/* The services' own marks, as line art at the weight of the other icons. */
void ic_spotify(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_arc(cr, 12, 12, 10.4, 0, 2 * M_PI); cairo_stroke(cr);
    cairo_set_line_width(cr, 1.9);
    cairo_move_to(cr, 5.4, 8.6); cairo_curve_to(cr, 9.4, 7.5, 14.8, 7.8, 18.7, 10); cairo_stroke(cr);
    cairo_set_line_width(cr, 1.7);
    cairo_move_to(cr, 6, 12.1); cairo_curve_to(cr, 9.6, 11.1, 14.2, 11.5, 17.6, 13.5); cairo_stroke(cr);
    cairo_set_line_width(cr, 1.5);
    cairo_move_to(cr, 6.6, 15.4); cairo_curve_to(cr, 10.2, 14.6, 13.6, 14.9, 16.4, 16.6); cairo_stroke(cr);
    ie(cr);
}
void ic_lastfm(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.9);
    cairo_move_to(cr, 9.9, 16.1);
    cairo_curve_to(cr, 9, 17, 7.8, 17.5, 6, 17.5);
    cairo_curve_to(cr, 3.1, 17.5, 1.45, 15.5, 1.45, 12.2);
    cairo_curve_to(cr, 1.45, 8.5, 3.4, 6.4, 6.5, 6.4);
    cairo_curve_to(cr, 9.3, 6.4, 10.6, 7.5, 11.5, 10.3);
    cairo_line_to(cr, 12.5, 13.3);
    cairo_curve_to(cr, 13.4, 16, 15.1, 17.5, 18.3, 17.5);
    cairo_curve_to(cr, 20.9, 17.5, 22.55, 16.8, 22.55, 14.9);
    cairo_curve_to(cr, 22.55, 13.2, 21.5, 12.5, 19.8, 12.05);
    cairo_line_to(cr, 17.9, 11.6);
    cairo_curve_to(cr, 16.2, 11.2, 15.3, 10.4, 15.3, 8.95);
    cairo_curve_to(cr, 15.3, 7.2, 16.6, 6.4, 18.5, 6.4);
    cairo_curve_to(cr, 20.6, 6.4, 21.8, 7.2, 22, 8.9);
    cairo_stroke(cr); ie(cr);
}
void ic_listenbrainz(cairo_t *cr, Icon ic)   /* a hexagon in two halves, one of them dark */
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 11.2, 1.8); cairo_line_to(cr, 2.6, 6.8); cairo_line_to(cr, 2.6, 17.2); cairo_line_to(cr, 11.2, 22.2);
    cairo_close_path(cr); cairo_stroke(cr);
    cairo_move_to(cr, 13.7, 1.8); cairo_line_to(cr, 21.4, 6.8); cairo_line_to(cr, 21.4, 17.2); cairo_line_to(cr, 13.7, 22.2);
    cairo_close_path(cr); cairo_stroke_preserve(cr); cairo_fill(cr);
    ie(cr);
}

/* Keyboard keys. */
void ic_shift(cairo_t *cr, Icon ic, int locked)
{
    ib(cr, ic, 1.6);
    double b = locked ? 16 : 19;
    cairo_move_to(cr, 12, 3.5); cairo_line_to(cr, 20, 11.5); cairo_line_to(cr, 15.5, 11.5); cairo_line_to(cr, 15.5, b);
    cairo_line_to(cr, 8.5, b); cairo_line_to(cr, 8.5, 11.5); cairo_line_to(cr, 4, 11.5);
    cairo_close_path(cr);
    if (locked) { cairo_stroke_preserve(cr); cairo_fill(cr); cairo_move_to(cr, 8.5, 20); cairo_line_to(cr, 15.5, 20); }
    cairo_stroke(cr); ie(cr);
}
void ic_backspace(cairo_t *cr, Icon ic)
{
    ib(cr, ic, 1.6);
    cairo_move_to(cr, 8.5, 5); cairo_line_to(cr, 21.5, 5); cairo_line_to(cr, 21.5, 19); cairo_line_to(cr, 8.5, 19);
    cairo_line_to(cr, 2.5, 12); cairo_close_path(cr);
    cairo_move_to(cr, 11.5, 9); cairo_line_to(cr, 17.5, 15);
    cairo_move_to(cr, 17.5, 9); cairo_line_to(cr, 11.5, 15);
    cairo_stroke(cr); ie(cr);
}
