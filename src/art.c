#include "art.h"
#include "common.h"
#include "gfx.h"

#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef SLEEVE_WEB
#define CALLER NULL
#else
#define CALLER __builtin_return_address(0)
#endif

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_FAILURE_USERMSG
#include "../third_party/stb/stb_image.h"

/* ---------- in-memory cache ---------- */

typedef struct {
    uint32_t key;
    int size, kind;
    cairo_surface_t *s;
    unsigned long tick;
} Slot;

#define SLOTS 40
static Slot slots[SLOTS];
static unsigned long tick_;

static cairo_surface_t *cache_get(uint32_t key, int size, int kind)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].s && slots[i].key == key && slots[i].size == size && slots[i].kind == kind) {
            slots[i].tick = ++tick_;
            return slots[i].s;
        }
    return NULL;
}

static cairo_surface_t *cache_put(uint32_t key, int size, int kind, cairo_surface_t *s)
{
    int victim = 0;
    for (int i = 0; i < SLOTS; i++) {
        if (!slots[i].s) { victim = i; break; }
        if (slots[i].tick < slots[victim].tick) victim = i;
    }
    if (slots[victim].s) cairo_surface_destroy(slots[victim].s);
    slots[victim] = (Slot){ key, size, kind, s, ++tick_ };
    return s;
}

void art_flush(void)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].s) { cairo_surface_destroy(slots[i].s); slots[i].s = NULL; }
}

void art_forget(uint32_t key)
{
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].s && slots[i].key == key) { cairo_surface_destroy(slots[i].s); slots[i].s = NULL; }
    char pre[16];
    snprintf(pre, sizeof pre, "%08x_", key);
    DIR *d = opendir(ART_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[700];
        if (strncmp(e->d_name, pre, strlen(pre))) continue;
        snprintf(p, sizeof p, ART_DIR "/%s", e->d_name);
        unlink(p);
    }
    closedir(d);
}

/* ---------- real covers ---------- */

/* Center-crop to a square and resample to size x size (box filter down, bilinear up). */
static Gray resample(const uint8_t *src, int w, int h, int size)
{
    int side = MIN(w, h), ox = (w - side) / 2, oy = (h - side) / 2;
    Gray g = { size, size, xmalloc((size_t)size * size) };
    double scale = (double)side / size;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            double fx0 = x * scale, fy0 = y * scale;
            if (scale >= 1) {
                int x0 = (int)fx0, y0 = (int)fy0;
                int x1 = MAX(x0 + 1, (int)((x + 1) * scale)), y1 = MAX(y0 + 1, (int)((y + 1) * scale));
                unsigned sum = 0, n = 0;
                for (int yy = y0; yy < y1 && yy < side; yy++)
                    for (int xx = x0; xx < x1 && xx < side; xx++) {
                        sum += src[(size_t)(oy + yy) * w + ox + xx];
                        n++;
                    }
                g.px[(size_t)y * size + x] = n ? sum / n : 255;
            } else {
                double sx = fx0 + scale / 2 - 0.5, sy = fy0 + scale / 2 - 0.5;
                int x0 = CLAMP((int)floor(sx), 0, side - 1), y0 = CLAMP((int)floor(sy), 0, side - 1);
                int x1 = MIN(x0 + 1, side - 1), y1 = MIN(y0 + 1, side - 1);
                double ax = CLAMP(sx - x0, 0, 1), ay = CLAMP(sy - y0, 0, 1);
                const uint8_t *r0 = src + (size_t)(oy + y0) * w + ox, *r1 = src + (size_t)(oy + y1) * w + ox;
                double v = (r0[x0] * (1 - ax) + r0[x1] * ax) * (1 - ay) + (r1[x0] * (1 - ax) + r1[x1] * ax) * ay;
                g.px[(size_t)y * size + x] = (uint8_t)CLAMP(v + 0.5, 0, 255);
            }
        }
    }
    return g;
}

/* E-ink prints a little dark: lift mid-tones, then Floyd-Steinberg to 16 levels. */
static void dither16(Gray *g)
{
    int n = g->w;
    float *err = xcalloc((size_t)(n + 2) * 2, sizeof(float));
    float *cur = err + 1, *nxt = err + n + 3;
    uint8_t lut[256];
    for (int i = 0; i < 256; i++) lut[i] = (uint8_t)(255.0 * pow(i / 255.0, 0.85) + 0.5);
    for (int y = 0; y < g->h; y++) {
        memset(nxt - 1, 0, sizeof(float) * (n + 2));
        uint8_t *row = g->px + (size_t)y * n;
        for (int x = 0; x < n; x++) {
            float v = lut[row[x]] + cur[x];
            int q = (int)((CLAMP(v, 0, 255) + 8.5f) / 17) * 17;
            if (q > 255) q = 255;
            float e = v - q;
            row[x] = (uint8_t)q;
            cur[x + 1] += e * 7 / 16;
            nxt[x - 1] += e * 3 / 16;
            nxt[x] += e * 5 / 16;
            nxt[x + 1] += e * 1 / 16;
        }
        float *t = cur; cur = nxt; nxt = t;
    }
    free(err);
}

static int load_cover(const Album *al, int size, Gray *out)
{
    char cpath[512];
    snprintf(cpath, sizeof cpath, ART_DIR "/%08x_%d.gray", al->key, size);
    char *data;
    size_t len;
    if (!read_file(cpath, &data, &len)) {
        if (len == (size_t)size * size) {
            *out = (Gray){ size, size, (uint8_t *)data };
            return 0;
        }
        free(data);
    }
    if (!al->art_path) return -1;
    uint8_t *raw = NULL;
    size_t rawlen = 0;
    if (al->art_embedded) {
        if (tags_art(al->art_path, &raw, &rawlen)) return -1;
    } else {
        if (read_file(al->art_path, (char **)&raw, &rawlen)) return -1;
    }
    int w, h, c;
    uint8_t *px = stbi_load_from_memory(raw, (int)rawlen, &w, &h, &c, 1);
    free(raw);
    if (!px) { logmsg("art: cannot decode %s: %s", al->art_path, stbi_failure_reason()); return -1; }
    *out = resample(px, w, h, size);
    stbi_image_free(px);
    dither16(out);
    mkdir_p(ART_DIR);
    FILE *f = fopen(cpath, "wb");
    if (f) { fwrite(out->px, 1, (size_t)size * size, f); fclose(f); }
    return 0;
}

/* ---------- drawn sleeves ---------- */

static void pattern(cairo_t *cr, int kind, double s)
{
    double u = s / 352.0; /* the mockup's grid covers were 352 px */
    switch (kind) {
    case 0: /* halftone sun */
        gray(cr, 0xee); cairo_paint(cr);
        gray(cr, 0x77);
        for (double y = 8 * u; y < s; y += 16 * u)
            for (double x = 8 * u; x < s; x += 16 * u) { cairo_new_sub_path(cr); cairo_arc(cr, x, y, 3.4 * u, 0, 2 * M_PI); }
        cairo_fill(cr);
        gray(cr, 0); cairo_arc(cr, s * .64, s * .38, s * .24, 0, 2 * M_PI); cairo_fill(cr);
        break;
    case 1: /* crescent over stripes */
        for (double y = 0; y < s; y += 16 * u) {
            gray(cr, 0x22); cairo_rectangle(cr, 0, y, s, 8 * u); cairo_fill(cr);
            gray(cr, 0x44); cairo_rectangle(cr, 0, y + 8 * u, s, 8 * u); cairo_fill(cr);
        }
        gray(cr, 0xff); cairo_arc(cr, s * .32, s * .38, s * .20, 0, 2 * M_PI); cairo_fill(cr);
        gray(cr, 0x22); cairo_arc(cr, s * .40, s * .34, s * .20, 0, 2 * M_PI); cairo_fill(cr);
        break;
    case 2: /* checkerboard with a window */
        for (int j = 0; j < 4; j++)
            for (int i = 0; i < 4; i++) {
                gray(cr, (i + j) % 2 ? 0xff : 0x00);
                cairo_rectangle(cr, i * s / 4, j * s / 4, s / 4 + 1, s / 4 + 1); cairo_fill(cr);
            }
        gray(cr, 0xff); cairo_rectangle(cr, s * .28, s * .28, s * .44, s * .44); cairo_fill(cr);
        break;
    case 3: /* diagonal stripes */
        gray(cr, 0xff); cairo_paint(cr);
        gray(cr, 0);
        cairo_set_line_width(cr, 12 * u);
        for (double d = -s; d < 2 * s; d += 34 * u) { cairo_move_to(cr, d, 0); cairo_line_to(cr, d + s, s); }
        cairo_stroke(cr);
        break;
    case 4: /* rings */
        gray(cr, 0xdd); cairo_paint(cr);
        gray(cr, 0);
        cairo_set_line_width(cr, 9 * u);
        for (double r = 4.5 * u; r < s * 0.75; r += 22 * u) { cairo_new_sub_path(cr); cairo_arc(cr, s / 2, s / 2, r, 0, 2 * M_PI); }
        cairo_stroke(cr);
        break;
    default: /* moon over a night horizon */
        gray(cr, 0x11); cairo_paint(cr);
        gray(cr, 0x55);
        for (double y = s * .72 + 10 * u; y < s; y += 12 * u)
            for (double x = 6 * u; x < s; x += 12 * u) { cairo_new_sub_path(cr); cairo_arc(cr, x, y, 2 * u, 0, 2 * M_PI); }
        cairo_fill(cr);
        gray(cr, 0xff);
        cairo_rectangle(cr, 0, s * .72, s, 3 * u); cairo_fill(cr);
        cairo_arc(cr, s * .68, s * .34, s * .11, 0, 2 * M_PI); cairo_fill(cr);
        break;
    }
}

static void label(cairo_t *cr, double s, const char *title, const char *artist)
{
    double pad = s * 0.035, x = s * 0.06, maxw = s * 0.88 - 2 * pad;
    Style by = { F_TEXT, s * 0.040, 0.18, 0 };
    Style ti = { F_DISPLAY_IT, s * 0.092, 0, 0 };
    double lh = ti.size * 1.02;
    int lines = text_w(&ti, title) > maxw ? 2 : 1;
    char caps[256];
    snprintf(caps, sizeof caps, "%s", artist);
    for (unsigned char *c = (unsigned char *)caps; *c; c++) {
        if (*c >= 'a' && *c <= 'z') *c -= 32;
        /* Latin-1 letters (é, ü, ø...) live at C3 A0..BE; uppercase is 0x20 lower */
        else if (*c == 0xC3 && c[1] >= 0xA0 && c[1] <= 0xBE && c[1] != 0xB7) { c[1] -= 0x20; c++; }
    }
    double wide = MAX(MIN(text_w(&ti, title), maxw), MIN(text_w(&by, caps), maxw));
    double bh = pad + by.size * 1.1 + s * 0.012 + lh * lines + pad * 0.7;
    double y = s - s * 0.06 - bh;
    gray(cr, 0xff); cairo_rectangle(cr, x, y, wide + 2 * pad, bh); cairo_fill(cr);
    gray(cr, 0); cairo_set_line_width(cr, MAX(2, s / 260));
    cairo_rectangle(cr, x, y, wide + 2 * pad, bh); cairo_stroke(cr);
    text(cr, &by, x + pad, y + pad + by.size * 0.85, LEFT, maxw, caps);
    text_wrap(cr, &ti, x + pad, y + pad + by.size * 1.1 + s * 0.012 + ti.size * 0.8, maxw, lh, 2, LEFT, title);
}

cairo_surface_t *art_drawn(uint32_t key, const char *title, const char *artist, int size, int with_label)
{
    if (!title) title = "";
    if (!artist) artist = "";
    int kind = 100 + with_label;
    cairo_surface_t *s = cache_get(key, size, kind);
    if (s) return s;
    s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, size, size);
    cairo_t *cr = cairo_create(s);
    pattern(cr, key % 6, size);
    if (with_label && size >= 240) label(cr, size, title, artist);
    cairo_destroy(cr);
    return cache_put(key, size, kind, s);
}

cairo_surface_t *art_album(Library *lib, int album, int size)
{
    if (album < 0 || album >= lib->nalbums_all) {
        logmsg("art: album %d out of range (%d albums) from %p", album, lib->nalbums_all, CALLER);
        return art_drawn(0, "", "", size, 1);
    }
    Album *al = &lib->albums[album];
    cairo_surface_t *s = cache_get(al->key, size, 1);
    if (s) return s;
    Gray g;
    if (load_cover(al, size, &g) == 0) {
        s = gray_surface(&g);
        gray_free(&g);
        return cache_put(al->key, size, 1, s);
    }
    /* No usable art: cache the drawn sleeve under this album too, so we
     * don't try to decode the broken or missing picture on every frame. */
    s = art_drawn(al->key, al->title, al->artist, size, 1);
    return cache_put(al->key, size, 1, cairo_surface_reference(s));
}

cairo_surface_t *art_image(const char *file, const char *title, const char *sub, int size)
{
    struct stat st;
    if (!file || stat(file, &st) || st.st_size <= 0)
        return art_drawn(fnv1a(title ? title : ""), title, sub, size, 1);
    /* the file's time is part of the key: a new picture replaces the old one */
    uint32_t key = fnv1a(file) ^ (uint32_t)st.st_mtime * 2654435761u;
    cairo_surface_t *s = cache_get(key, size, 2);
    if (s) return s;
    char cpath[512];
    snprintf(cpath, sizeof cpath, ART_DIR "/img_%08x_%d.gray", key, size);
    char *data;
    size_t len;
    Gray g = { 0 };
    if (!read_file(cpath, &data, &len)) {
        if (len == (size_t)size * size) g = (Gray){ size, size, (uint8_t *)data };
        else free(data);
    }
    if (!g.px) {
        char *raw;
        size_t rawlen;
        int w, h, c;
        uint8_t *px = NULL;
        if (!read_file(file, &raw, &rawlen)) {
            px = stbi_load_from_memory((uint8_t *)raw, (int)rawlen, &w, &h, &c, 1);
            free(raw);
        }
        if (!px) {   /* not a JPEG or PNG: draw one, and remember that */
            s = art_drawn(fnv1a(title ? title : ""), title, sub, size, 1);
            return cache_put(key, size, 2, cairo_surface_reference(s));
        }
        g = resample(px, w, h, size);
        stbi_image_free(px);
        dither16(&g);
        if (!strstr(file, "/spotify/")) {   /* Spotify's covers pass through: keeping each would fill the cache */
            mkdir_p(ART_DIR);
            FILE *f = fopen(cpath, "wb");
            if (f) { fwrite(g.px, 1, (size_t)size * size, f); fclose(f); }
        }
    }
    s = gray_surface(&g);
    gray_free(&g);
    return cache_put(key, size, 2, s);
}
