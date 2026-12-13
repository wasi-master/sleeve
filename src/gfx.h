/* Drawing: an offscreen Cairo canvas, text through HarfBuzz, and e-ink output. */
#ifndef SLEEVE_GFX_H
#define SLEEVE_GFX_H

#include <cairo.h>
#include <stdint.h>

typedef struct { int x, y, w, h; } Rect;

extern int W, H;               /* the page: the screen in pixels, less when text is enlarged */

/* ---- screen ---- */
int  screen_open(void);
void screen_close(void);
cairo_t *gfx_cr(void);         /* the canvas context; draw a whole frame, then present */

enum Present {
    P_NAV,      /* a new screen or page: GC16, with a flash every few turns */
    P_UPDATE,   /* small in-place change (progress, toggles): GL16 */
    P_FAST,     /* touch feedback: DU */
    P_FLASH,    /* force a full flashing refresh of the whole screen */
};
void gfx_present(enum Present kind);
/* These two take pixels: see gfx_rect_px(). */
void screen_feedback(Rect r);   /* invert a region on the panel at once (button press) */
void screen_mark_dirty(Rect r); /* panel no longer matches our copy here; repaint next present */
void screen_flash(void);   /* full flashing refresh of whatever the framebuffer holds */
void gfx_snapshot(const char *png_path); /* host build only: writes a PNG of the canvas */

/* ---- color ---- */
void gray(cairo_t *cr, int v);   /* 0 = ink, 255 = paper */
void gfx_set_theme(int dark);
void gfx_set_zoom(double z);      /* 1 and up; changes W and H */
int  gfx_px(double v);            /* page units to pixels on the panel */
double gfx_unpx(double v);
Rect gfx_rect_px(Rect r);
void gfx_paint(cairo_t *cr, cairo_surface_t *s, double x, double y);   /* a surface of gfx_px() size, at a place on the page */

/* ---- text ---- */
enum Font { F_DISPLAY, F_DISPLAY_IT, F_TEXT, F_INTER, F_INTER_MED, F_INTER_SEMI, F_INTER_BOLD, F_COUNT };
typedef struct {
    int font;
    double size;      /* px */
    double tracking;  /* extra advance per glyph, in em */
    int tabular;      /* tabular figures */
} Style;
enum Align { LEFT, CENTER, RIGHT };

int    fonts_load(const char *dir);
double text_w(const Style *st, const char *s);
/* Draws s at baseline y. If maxw > 0 and the text is wider, it is cut with an ellipsis. */
double text(cairo_t *cr, const Style *st, double x, double y, enum Align a, double maxw, const char *s);
/* Wraps into at most maxlines lines of width maxw, line height lh. Returns lines used. */
int    text_wrap(cairo_t *cr, const Style *st, double x, double y, double maxw, double lh,
                 int maxlines, enum Align a, const char *s);

/* ---- shapes ---- */
void rrect(cairo_t *cr, double x, double y, double w, double h, double r);
void pill(cairo_t *cr, double x, double y, double w, double h, int filled);

/* ---- icons, drawn on the 24-unit grid of the mockup's SVGs ---- */
typedef struct { double cx, cy, px; } Icon;
void ic_chevron_down(cairo_t *cr, Icon ic);
void ic_chevron_left(cairo_t *cr, Icon ic);
void ic_chevron_right(cairo_t *cr, Icon ic);
void ic_more(cairo_t *cr, Icon ic);
void ic_heart(cairo_t *cr, Icon ic, int filled);
void ic_shuffle(cairo_t *cr, Icon ic);
void ic_repeat(cairo_t *cr, Icon ic);
void ic_skip(cairo_t *cr, Icon ic, int next);
void ic_pause(cairo_t *cr, Icon ic);
void ic_play(cairo_t *cr, Icon ic);
void ic_headphones(cairo_t *cr, Icon ic);
void ic_volume(cairo_t *cr, Icon ic);
void ic_list(cairo_t *cr, Icon ic);
void ic_bars(cairo_t *cr, Icon ic);
void ic_close(cairo_t *cr, Icon ic);
void ic_search(cairo_t *cr, Icon ic);
void ic_sliders(cairo_t *cr, Icon ic);
void ic_plus(cairo_t *cr, Icon ic);
void ic_minus(cairo_t *cr, Icon ic);
void ic_refresh(cairo_t *cr, Icon ic);
void ic_cloud(cairo_t *cr, Icon ic);
void ic_download(cairo_t *cr, Icon ic);

/* ---- grayscale images ---- */
typedef struct { int w, h; uint8_t *px; } Gray;
cairo_surface_t *gray_surface(const Gray *g);       /* RGB24 copy */
void gray_free(Gray *g);

void ic_wifi(cairo_t *cr, Icon ic);
void ic_bluetooth(cairo_t *cr, Icon ic);
void ic_contrast(cairo_t *cr, Icon ic);
void ic_gear(cairo_t *cr, Icon ic);
void ic_check(cairo_t *cr, Icon ic);
void ic_chevron_wide_up(cairo_t *cr, Icon ic);
void ic_arrow_left(cairo_t *cr, Icon ic);

void ic_library(cairo_t *cr, Icon ic);
void ic_play_circle(cairo_t *cr, Icon ic);
void ic_storage(cairo_t *cr, Icon ic);
void ic_info(cairo_t *cr, Icon ic);

void ic_disc(cairo_t *cr, Icon ic);
void ic_person(cairo_t *cr, Icon ic);
void ic_note(cairo_t *cr, Icon ic);
void ic_folder(cairo_t *cr, Icon ic);
void ic_clock(cairo_t *cr, Icon ic);
void ic_tag(cairo_t *cr, Icon ic);
void ic_lock(cairo_t *cr, Icon ic);
void ic_text_size(cairo_t *cr, Icon ic);
void ic_bookmark(cairo_t *cr, Icon ic);
void ic_image(cairo_t *cr, Icon ic);
void ic_trash(cairo_t *cr, Icon ic);
void ic_doc(cairo_t *cr, Icon ic);
void ic_crossfade(cairo_t *cr, Icon ic);
void ic_play_next(cairo_t *cr, Icon ic);
void ic_arrow_up(cairo_t *cr, Icon ic);
void ic_arrow_down(cairo_t *cr, Icon ic);
void ic_radio(cairo_t *cr, Icon ic);
void ic_power(cairo_t *cr, Icon ic);

void ic_battery_row(cairo_t *cr, Icon ic);
void ic_podcast(cairo_t *cr, Icon ic);
void ic_speed(cairo_t *cr, Icon ic);
void ic_back_secs(cairo_t *cr, Icon ic);
void ic_fwd_secs(cairo_t *cr, Icon ic);
void ic_globe(cairo_t *cr, Icon ic);
void ic_star(cairo_t *cr, Icon ic);
void ic_sun(cairo_t *cr, Icon ic);
void ic_flame(cairo_t *cr, Icon ic);
void ic_computer(cairo_t *cr, Icon ic);
void ic_send(cairo_t *cr, Icon ic);
void ic_shift(cairo_t *cr, Icon ic, int locked);
void ic_backspace(cairo_t *cr, Icon ic);
void ic_spotify(cairo_t *cr, Icon ic);
void ic_lastfm(cairo_t *cr, Icon ic);
void ic_listenbrainz(cairo_t *cr, Icon ic);
typedef void (*IconFn)(cairo_t *, Icon);

#endif
