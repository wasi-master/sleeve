/* The browser demo's cairo: the calls Sleeve makes, carried out by the page on
 * Canvas2D (web/sleeve.js). Only what is used is here. */
#ifndef WEB_CAIRO_H
#define WEB_CAIRO_H
#define JS(name) __attribute__((import_module("sleeve"), import_name(#name)))

typedef struct web_cairo cairo_t;            /* numbers the page gave out, not addresses */
typedef struct web_surface cairo_surface_t;
typedef enum { CAIRO_FORMAT_ARGB32, CAIRO_FORMAT_RGB24 } cairo_format_t;
typedef enum { CAIRO_LINE_CAP_BUTT, CAIRO_LINE_CAP_ROUND, CAIRO_LINE_CAP_SQUARE } cairo_line_cap_t;
typedef enum { CAIRO_LINE_JOIN_MITER, CAIRO_LINE_JOIN_ROUND, CAIRO_LINE_JOIN_BEVEL } cairo_line_join_t;
typedef enum { CAIRO_FILL_RULE_WINDING, CAIRO_FILL_RULE_EVEN_ODD } cairo_fill_rule_t;

#define F(name, ...) void name(__VA_ARGS__) JS(name)
cairo_t *cairo_create(cairo_surface_t *s) JS(cairo_create);
F(cairo_destroy, cairo_t *);
F(cairo_save, cairo_t *);
F(cairo_restore, cairo_t *);
F(cairo_translate, cairo_t *, double, double);
F(cairo_scale, cairo_t *, double, double);
F(cairo_identity_matrix, cairo_t *);
F(cairo_user_to_device, cairo_t *, double *, double *);
F(cairo_new_path, cairo_t *);
F(cairo_new_sub_path, cairo_t *);
F(cairo_close_path, cairo_t *);
F(cairo_move_to, cairo_t *, double, double);
F(cairo_line_to, cairo_t *, double, double);
F(cairo_curve_to, cairo_t *, double, double, double, double, double, double);
F(cairo_arc, cairo_t *, double, double, double, double, double);
F(cairo_arc_negative, cairo_t *, double, double, double, double, double);
F(cairo_rectangle, cairo_t *, double, double, double, double);
F(cairo_clip, cairo_t *);
F(cairo_fill, cairo_t *);
F(cairo_fill_preserve, cairo_t *);
F(cairo_stroke, cairo_t *);
F(cairo_stroke_preserve, cairo_t *);
F(cairo_paint, cairo_t *);
F(cairo_set_line_width, cairo_t *, double);
F(cairo_set_line_cap, cairo_t *, cairo_line_cap_t);
F(cairo_set_line_join, cairo_t *, cairo_line_join_t);
F(cairo_set_dash, cairo_t *, const double *, int, double);
F(cairo_set_fill_rule, cairo_t *, cairo_fill_rule_t);
F(cairo_set_source_rgb, cairo_t *, double, double, double);
F(cairo_set_source_rgba, cairo_t *, double, double, double, double);
F(cairo_set_source_surface, cairo_t *, cairo_surface_t *, double, double);
cairo_surface_t *cairo_image_surface_create(cairo_format_t, int, int) JS(cairo_image_surface_create);
cairo_surface_t *cairo_surface_reference(cairo_surface_t *) JS(cairo_surface_reference);
F(cairo_surface_destroy, cairo_surface_t *);
F(cairo_surface_flush, cairo_surface_t *);
F(cairo_surface_mark_dirty, cairo_surface_t *);
unsigned char *cairo_image_surface_get_data(cairo_surface_t *) JS(cairo_image_surface_get_data);
int cairo_image_surface_get_stride(cairo_surface_t *) JS(cairo_image_surface_get_stride);
#undef F

/* text: font is one of enum Font (gfx.h), len is in bytes */
double web_text_width(int font, double size, double tracking, int tabular, const char *s, int len) JS(web_text_width);
void web_text_draw(cairo_t *, int font, double size, double tracking, int tabular, const char *s, int len, double x, double y) JS(web_text_draw);
/* shows part of the frame the way the panel would; frame has one byte a pixel */
void web_epd(const unsigned char *frame, int stride, int x, int y, int w, int h, int wf, int full) JS(web_epd);
#endif
