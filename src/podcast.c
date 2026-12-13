/* Podcasts. Files under POD_DIR:
 *   feeds.tsv       one feed a line: key url title author image added checked latest nep
 *   <key>.tsv       its episodes, newest first: id date dur size ext title url desc
 *   <key>.img       the show's picture
 *   played.txt      "<key>/<id>" of every episode heard to the end (or marked)
 *   dl/<key>/<id>.<ext>  downloaded episodes
 * RSS is read with a few string searches: feeds are simple, and a real XML
 * parser would be most of the code. */
#include "common.h"
#include "net.h"
#include "podcast.h"
#include "settings.h"

#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"

#define FEEDS_FILE POD_DIR "/feeds.tsv"
#define PLAYED_FILE POD_DIR "/played.txt"
#define MAX_EPISODES 300

/* ===================================================================== */
/* Text                                                                    */
/* ===================================================================== */

static void put_utf8(char **o, char *end, unsigned cp)
{
    char b[4];
    int n = cp < 0x80 ? (b[0] = (char)cp, 1)
          : cp < 0x800 ? (b[0] = (char)(0xC0 | cp >> 6), b[1] = (char)(0x80 | (cp & 0x3F)), 2)
          : cp < 0x10000 ? (b[0] = (char)(0xE0 | cp >> 12), b[1] = (char)(0x80 | (cp >> 6 & 0x3F)), b[2] = (char)(0x80 | (cp & 0x3F)), 3)
          : (b[0] = (char)(0xF0 | cp >> 18), b[1] = (char)(0x80 | (cp >> 12 & 0x3F)), b[2] = (char)(0x80 | (cp >> 6 & 0x3F)),
             b[3] = (char)(0x80 | (cp & 0x3F)), 4);
    if (*o + n < end) { memcpy(*o, b, (size_t)n); *o += n; }
}

/* XML text (with CDATA and entities) to plain one-line text. html: also drop
 * tags, which descriptions carry escaped inside CDATA or entities. */
static void xml_text(const char *a, const char *b, char *out, size_t cap, int html)
{
    /* first: undo CDATA and entities into a scratch copy */
    size_t n = (size_t)(b - a);
    char *t = xmalloc(n * 1 + 8), *o = t, *end = t + n + 4;
    for (const char *p = a; p < b;) {
        if (!strncmp(p, "<![CDATA[", 9)) {
            const char *e = strstr(p + 9, "]]>");
            if (!e || e > b) e = b;
            size_t k = (size_t)(e - p - 9);
            if (o + k < end) { memcpy(o, p + 9, k); o += k; }
            p = e + 3;
        } else if (*p == '&') {
            const char *semi = memchr(p, ';', (size_t)MIN(12, b - p));
            unsigned cp = 0;
            if (semi) {
                if (p[1] == '#') cp = p[2] == 'x' || p[2] == 'X' ? (unsigned)strtoul(p + 3, NULL, 16) : (unsigned)strtoul(p + 2, NULL, 10);
                else if (!strncmp(p, "&amp;", 5)) cp = '&';
                else if (!strncmp(p, "&lt;", 4)) cp = '<';
                else if (!strncmp(p, "&gt;", 4)) cp = '>';
                else if (!strncmp(p, "&quot;", 6)) cp = '"';
                else if (!strncmp(p, "&apos;", 6)) cp = '\'';
                else if (!strncmp(p, "&nbsp;", 6)) cp = ' ';
                else if (!strncmp(p, "&rsquo;", 7) || !strncmp(p, "&lsquo;", 7)) cp = 0x2019;
                else if (!strncmp(p, "&ldquo;", 7) || !strncmp(p, "&rdquo;", 7)) cp = '"';
                else if (!strncmp(p, "&hellip;", 8)) cp = 0x2026;
                else if (!strncmp(p, "&mdash;", 7) || !strncmp(p, "&ndash;", 7)) cp = 0x2013;
            }
            if (cp) { put_utf8(&o, end, cp); p = semi + 1; }
            else { if (o < end) *o++ = *p; p++; }
        } else { if (o < end) *o++ = *p; p++; }
    }
    *o = 0;
    /* then: drop tags (html), fold whitespace, cut to cap */
    size_t w = 0;
    int space = 1;
    for (char *p = t; *p && w + 1 < cap; p++) {
        if (html && *p == '<') {
            char *e = strchr(p, '>');
            if (e) {
                if (!strncasecmp(p, "<br", 3) || !strncasecmp(p, "<p", 2) || !strncasecmp(p, "</p", 3) || !strncasecmp(p, "<li", 3))
                    if (!space) { out[w++] = ' '; space = 1; }
                p = e;
                continue;
            }
        }
        unsigned char c = (unsigned char)*p;
        if (c == '\t' || c == '\n' || c == '\r' || c == ' ') { if (!space) { out[w++] = ' '; space = 1; } }
        else { out[w++] = (char)c; space = 0; }
    }
    while (w && out[w - 1] == ' ') w--;
    /* don't leave half a UTF-8 character at the cut */
    while (w && ((unsigned char)out[w - 1] & 0xC0) == 0x80) {
        size_t k = w;
        while (k && ((unsigned char)out[k - 1] & 0xC0) == 0x80) k--;
        if (k && (unsigned char)out[k - 1] >= 0xC0) {
            unsigned char lead = (unsigned char)out[k - 1];
            size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if (w - (k - 1) < need) w = k - 1;
        }
        break;
    }
    out[w] = 0;
    free(t);
}

/* The next <name ...> ... </name> in [p, end). Sets the tag's attribute part
 * and its inside. Returns a pointer past the element, or NULL. */
static const char *element(const char *p, const char *end, const char *name, const char **attrs, const char **in_a,
                           const char **in_b)
{
    size_t nl = strlen(name);
    while (p && p < end) {
        p = memchr(p, '<', (size_t)(end - p));
        if (!p) return NULL;
        if (!strncasecmp(p + 1, name, nl) && (p[nl + 1] == '>' || p[nl + 1] == ' ' || p[nl + 1] == '/' ||
                                             p[nl + 1] == '\t' || p[nl + 1] == '\n' || p[nl + 1] == '\r')) {
            const char *gt = memchr(p, '>', (size_t)(end - p));
            if (!gt) return NULL;
            if (attrs) *attrs = p + nl + 1;
            if (gt[-1] == '/') {   /* <tag ... /> */
                if (in_a) *in_a = *in_b = gt;
                return gt + 1;
            }
            const char *q = gt + 1, *close = NULL;
            /* the matching close; CDATA may hold a "</" */
            for (const char *s = q; s < end;) {
                if (!strncmp(s, "<![CDATA[", 9)) { const char *e = strstr(s, "]]>"); s = e ? e + 3 : end; continue; }
                if (s[0] == '<' && s[1] == '/' && !strncasecmp(s + 2, name, nl) && (s[nl + 2] == '>' || s[nl + 2] == ' ')) { close = s; break; }
                s++;
            }
            if (!close) return NULL;
            if (in_a) { *in_a = q; *in_b = close; }
            const char *gt2 = memchr(close, '>', (size_t)(end - close));
            return gt2 ? gt2 + 1 : end;
        }
        p++;
    }
    return NULL;
}

static void attr(const char *attrs, const char *end, const char *name, char *out, size_t cap)
{
    out[0] = 0;
    if (!attrs) return;
    const char *gt = memchr(attrs, '>', (size_t)(end - attrs));
    if (!gt) gt = end;
    size_t nl = strlen(name);
    for (const char *p = attrs; p + nl < gt; p++) {
        if (strncasecmp(p, name, nl) || (p > attrs && isalnum((unsigned char)p[-1])) || p[nl] != '=') continue;
        char q = p[nl + 1];
        if (q != '"' && q != '\'') continue;
        const char *v = p + nl + 2, *e = memchr(v, q, (size_t)(gt - v));
        if (!e) return;
        xml_text(v, e, out, cap, 0);
        return;
    }
}

static void child_text(const char *a, const char *b, const char *name, char *out, size_t cap, int html)
{
    const char *ia, *ib;
    out[0] = 0;
    if (element(a, b, name, NULL, &ia, &ib)) xml_text(ia, ib, out, cap, html);
}

/* ---- dates and durations ---- */

static long days_from_civil(long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

/* RFC 822 dates, as RSS has them: "Wed, 11 Dec 2024 10:00:00 +0000". */
static long parse_date(const char *s)
{
    static const char *const mon[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };
    const char *c = strchr(s, ',');
    if (c) s = c + 1;
    while (*s == ' ') s++;
    int d = 0, y = 0, hh = 0, mm = 0, ss = 0;
    char m[8] = "", zone[16] = "";
    if (sscanf(s, "%d %3s %d %d:%d:%d %15s", &d, m, &y, &hh, &mm, &ss, zone) < 5) return 0;
    int mi = -1;
    for (int i = 0; i < 12; i++) if (!strncasecmp(m, mon[i], 3)) mi = i;
    if (mi < 0 || d < 1 || d > 31) return 0;
    if (y < 100) y += 2000;
    long off = 0;
    if (zone[0] == '+' || zone[0] == '-') {
        int z = atoi(zone + 1);
        off = (z / 100) * 3600 + (z % 100) * 60;
        if (zone[0] == '-') off = -off;
    } else {
        static const struct { const char *n; int h; } zs[] = { { "EST", -5 }, { "EDT", -4 }, { "CST", -6 }, { "CDT", -5 },
                                                               { "MST", -7 }, { "MDT", -6 }, { "PST", -8 }, { "PDT", -7 } };
        for (size_t i = 0; i < ARRAY_LEN(zs); i++) if (!strcasecmp(zone, zs[i].n)) off = zs[i].h * 3600L;
    }
    return days_from_civil(y, (unsigned)mi + 1, (unsigned)d) * 86400 + hh * 3600 + mm * 60 + ss - off;
}

static int parse_duration(const char *s)
{
    int a = 0, b = 0, c = 0;
    int n = sscanf(s, "%d:%d:%d", &a, &b, &c);
    return n == 3 ? a * 3600 + b * 60 + c : n == 2 ? a * 60 + b : n == 1 ? a : 0;
}

static void clean(char *s)   /* no tabs or newlines in a TSV field */
{
    for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
}

static void ext_for(const char *url, const char *type, char *ext)
{
    char path[700];
    snprintf(path, sizeof path, "%.*s", (int)strcspn(url, "?#"), url);
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    static const char *const ok[] = { "mp3", "m4a", "m4b", "aac", "ogg", "oga", "opus", "flac", "wav", NULL };
    if (dot && (!slash || dot > slash))
        for (int i = 0; ok[i]; i++) if (!strcasecmp(dot + 1, ok[i])) { snprintf(ext, 8, "%s", ok[i]); return; }
    snprintf(ext, 8, "%s", strstr(type, "mp4") || strstr(type, "m4a") ? "m4a" : strstr(type, "aac") ? "aac"
                         : strstr(type, "ogg") ? "ogg" : strstr(type, "opus") ? "opus" : "mp3");
}

/* ===================================================================== */
/* Reading a feed                                                          */
/* ===================================================================== */

typedef struct {
    char title[200], author[160], image[512];
    PodEp *eps; int n;
} Parsed;

static int parse_feed(const char *xml, size_t len, Parsed *out, char *err, int cap)
{
    memset(out, 0, sizeof *out);
    const char *end = xml + len, *ca, *cb;
    if (!element(xml, end, "channel", NULL, &ca, &cb)) {
        snprintf(err, (size_t)cap, strstr(xml, "<html") || strstr(xml, "<HTML") ? "That's a web page, not a podcast feed"
                                                                                : "That address isn't a podcast feed");
        return -1;
    }
    /* the channel's own fields come before the first item; leave <image> out of the title search */
    const char *first_item = ca;
    const char *ia, *ib;
    if (element(ca, cb, "item", NULL, &ia, &ib)) {
        const char *p = ca;
        for (;;) { const char *q = memchr(p, '<', (size_t)(cb - p)); if (!q) break; if (!strncasecmp(q, "<item", 5) && (q[5] == '>' || q[5] == ' ')) { first_item = q; break; } p = q + 1; }
    } else first_item = cb;
    const char *head_b = first_item;
    const char *img_a = NULL, *img_b = NULL, *img_end;
    if ((img_end = element(ca, head_b, "image", NULL, &img_a, &img_b))) {
        char u[512];
        child_text(img_a, img_b, "url", u, sizeof u, 0);
        if (u[0]) snprintf(out->image, sizeof out->image, "%s", u);
    }
    /* title: the first <title> that isn't inside <image> */
    for (const char *p = ca; p < head_b;) {
        const char *ta, *tb, *nx = element(p, head_b, "title", NULL, &ta, &tb);
        if (!nx) break;
        if (img_a && ta > img_a && ta < img_b) { p = nx; continue; }
        xml_text(ta, tb, out->title, sizeof out->title, 1);
        break;
    }
    child_text(ca, head_b, "itunes:author", out->author, sizeof out->author, 1);
    if (!out->author[0]) child_text(ca, head_b, "managingEditor", out->author, sizeof out->author, 1);
    const char *at;
    if (element(ca, head_b, "itunes:image", &at, NULL, NULL)) {
        char h[512];
        attr(at, head_b, "href", h, sizeof h);
        if (h[0]) snprintf(out->image, sizeof out->image, "%s", h);
    }
    clean(out->title); clean(out->author);

    int cap_eps = 0;
    for (const char *p = first_item; p < cb && out->n < MAX_EPISODES;) {
        const char *a, *b;
        const char *nx = element(p, cb, "item", NULL, &a, &b);
        if (!nx) break;
        p = nx;
        const char *enc;
        char url[700] = "", type[64] = "", len_s[32] = "";
        if (element(a, b, "enclosure", &enc, NULL, NULL)) {
            attr(enc, b, "url", url, sizeof url);
            attr(enc, b, "type", type, sizeof type);
            attr(enc, b, "length", len_s, sizeof len_s);
        }
        if (!url[0] || !strncasecmp(type, "video/", 6)) continue;   /* audio only */
        PodEp e = { 0 };
        snprintf(e.url, sizeof e.url, "%s", url);
        e.size = atoll(len_s);
        ext_for(url, type, e.ext);
        child_text(a, b, "title", e.title, sizeof e.title, 1);
        char guid[700], date[80], dur[32];
        child_text(a, b, "guid", guid, sizeof guid, 0);
        if (!guid[0]) snprintf(guid, sizeof guid, "%s", url);
        snprintf(e.id, sizeof e.id, "%08x%08x", fnv1a(guid), fnv1a(e.title) ^ 0x5bd1e995u);
        child_text(a, b, "pubDate", date, sizeof date, 0);
        e.date = parse_date(date);
        child_text(a, b, "itunes:duration", dur, sizeof dur, 0);
        e.dur = parse_duration(dur);
        child_text(a, b, "description", e.desc, sizeof e.desc, 1);
        if (!e.desc[0]) child_text(a, b, "itunes:summary", e.desc, sizeof e.desc, 1);
        if (!e.title[0]) snprintf(e.title, sizeof e.title, "%s", e.desc[0] ? e.desc : "Episode");
        clean(e.title); clean(e.desc); clean(e.url);
        if (out->n == cap_eps) { cap_eps = cap_eps ? cap_eps * 2 : 64; out->eps = xrealloc(out->eps, sizeof(PodEp) * cap_eps); }
        out->eps[out->n++] = e;
    }
    if (!out->n) { snprintf(err, (size_t)cap, "That feed has no episodes to play"); free(out->eps); out->eps = NULL; return -1; }
    /* newest first (most feeds are already) */
    for (int i = 1; i < out->n; i++) {
        PodEp x = out->eps[i];
        int j = i - 1;
        while (j >= 0 && out->eps[j].date < x.date) { out->eps[j + 1] = out->eps[j]; j--; }
        out->eps[j + 1] = x;
    }
    return 0;
}

/* ===================================================================== */
/* Files                                                                   */
/* ===================================================================== */

static pthread_mutex_t fmu_ = PTHREAD_MUTEX_INITIALIZER;   /* feeds.tsv and played.txt */

static char *field(char **p)
{
    char *s = *p, *t = s ? strchr(s, '\t') : NULL;
    if (t) { *t = 0; *p = t + 1; } else *p = s ? s + strlen(s) : NULL;
    return s ? s : "";
}

static int load_feeds(PodFeed **out)
{
    *out = NULL;
    char *d;
    if (read_file(FEEDS_FILE, &d, NULL)) return 0;
    int n = 0, cap = 0;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *p = line;
        PodFeed f = { 0 };
        snprintf(f.key, sizeof f.key, "%s", field(&p));
        snprintf(f.url, sizeof f.url, "%s", field(&p));
        snprintf(f.title, sizeof f.title, "%s", field(&p));
        snprintf(f.author, sizeof f.author, "%s", field(&p));
        snprintf(f.image, sizeof f.image, "%s", field(&p));
        f.added = atol(field(&p));
        f.checked = atol(field(&p));
        f.latest = atol(field(&p));
        f.nep = atoi(field(&p));
        if (f.key[0] && f.url[0]) {
            if (n == cap) { cap = cap ? cap * 2 : 16; *out = xrealloc(*out, sizeof(PodFeed) * cap); }
            (*out)[n++] = f;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
    return n;
}

static int save_feeds(const PodFeed *f, int n)
{
    mkdir_p(POD_DIR);
    FILE *o = fopen(FEEDS_FILE ".tmp", "w");
    if (!o) return -1;
    for (int i = 0; i < n; i++)
        fprintf(o, "%s\t%s\t%s\t%s\t%s\t%ld\t%ld\t%ld\t%d\n", f[i].key, f[i].url, f[i].title, f[i].author, f[i].image,
                f[i].added, f[i].checked, f[i].latest, f[i].nep);
    return commit_file(o, FEEDS_FILE ".tmp", FEEDS_FILE);
}

static int cmp_latest(const void *a, const void *b)
{
    const PodFeed *x = a, *y = b;
    return x->latest < y->latest ? 1 : x->latest > y->latest ? -1 : strcasecmp(x->title, y->title);
}

int pod_feeds(PodFeed **out)
{
    pthread_mutex_lock(&fmu_);
    int n = load_feeds(out);
    pthread_mutex_unlock(&fmu_);
    if (n > 1) qsort(*out, (size_t)n, sizeof(PodFeed), cmp_latest);
    return n;
}

int pod_feed(const char *key, PodFeed *out)
{
    PodFeed *f;
    int n = pod_feeds(&f), rc = -1;
    for (int i = 0; i < n; i++) if (!strcmp(f[i].key, key)) { *out = f[i]; rc = 0; break; }
    free(f);
    return rc;
}

static void eps_path(const char *key, char *out, int cap) { snprintf(out, (size_t)cap, "%s/%s.tsv", POD_DIR, key); }

int pod_episodes(const char *key, PodEp **out)
{
    *out = NULL;
    char p[300], *d;
    eps_path(key, p, sizeof p);
    if (read_file(p, &d, NULL)) return 0;
    int n = 0, cap = 0;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *q = line;
        PodEp e = { 0 };
        snprintf(e.id, sizeof e.id, "%s", field(&q));
        e.date = atol(field(&q));
        e.dur = atoi(field(&q));
        e.size = atoll(field(&q));
        snprintf(e.ext, sizeof e.ext, "%s", field(&q));
        snprintf(e.title, sizeof e.title, "%s", field(&q));
        snprintf(e.url, sizeof e.url, "%s", field(&q));
        snprintf(e.desc, sizeof e.desc, "%s", field(&q));
        if (e.id[0]) {
            if (n == cap) { cap = cap ? cap * 2 : 64; *out = xrealloc(*out, sizeof(PodEp) * cap); }
            (*out)[n++] = e;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
    return n;
}

static void save_episodes(const char *key, const PodEp *e, int n)
{
    char p[300], t[310];
    eps_path(key, p, sizeof p);
    snprintf(t, sizeof t, "%s.tmp", p);
    FILE *o = fopen(t, "w");
    if (!o) return;
    for (int i = 0; i < n; i++)
        fprintf(o, "%s\t%ld\t%d\t%lld\t%s\t%s\t%s\t%s\n", e[i].id, e[i].date, e[i].dur, e[i].size, e[i].ext, e[i].title,
                e[i].url, e[i].desc);
    commit_file(o, t, p);
}

void pod_cover(const char *key, char *out, int cap) { snprintf(out, (size_t)cap, "%s/%s.img", POD_DIR, key); }

static void fetch_cover(const char *key, const char *url)
{
    if (!url[0]) return;
    char p[300], err[200];
    pod_cover(key, p, sizeof p);
    /* a 600 px picture is plenty; Apple's art URLs say their size in the name */
    if (net_download(url, p, NULL, NULL, err, sizeof err)) logmsg("podcast: cover %s: %s", url, err);
}

/* Fetches and writes one feed. f: the feed as known (key and url set). */
static int update_feed(PodFeed *f, int *nnew, char *err, int cap)
{
    char *body = NULL;
    size_t len = 0;
    long st = net_get(f->url, NULL, NULL, NULL, &body, &len, 24 << 20, 60, err, cap);
    if (st < 200 || st >= 300 || !body) { free(body); if (st >= 200 && st < 300) snprintf(err, (size_t)cap, "The feed was empty"); return -1; }
    Parsed pf;
    int rc = parse_feed(body, len, &pf, err, cap);
    free(body);
    if (rc) return -1;
    PodEp *old;
    int nold = pod_episodes(f->key, &old), fresh = 0;
    for (int i = 0; i < pf.n; i++) {
        int seen = 0;
        for (int k = 0; k < nold && !seen; k++) seen = !strcmp(old[k].id, pf.eps[i].id);
        fresh += !seen;
    }
    free(old);
    mkdir_p(POD_DIR);
    save_episodes(f->key, pf.eps, pf.n);
    if (pf.title[0]) snprintf(f->title, sizeof f->title, "%s", pf.title);
    if (pf.author[0]) snprintf(f->author, sizeof f->author, "%s", pf.author);
    char cp[300];
    pod_cover(f->key, cp, sizeof cp);
    struct stat sb;
    if (pf.image[0] && (strcmp(pf.image, f->image) || stat(cp, &sb))) {
        snprintf(f->image, sizeof f->image, "%s", pf.image);
        fetch_cover(f->key, f->image);
    }
    f->checked = time(NULL);
    f->latest = pf.eps[0].date;
    f->nep = pf.n;
    if (nnew) *nnew = nold ? fresh : 0;
    free(pf.eps);
    return 0;
}

static void feed_key(const char *url, char key[12])
{
    snprintf(key, 12, "%08x", fnv1a(url));
}

int pod_subscribe(const char *url_in, char key[12], char *err, int cap)
{
    char url[512];
    snprintf(url, sizeof url, "%s", url_in);
    str_trim(url);
    if (!strncasecmp(url, "feed://", 7) || !strncasecmp(url, "itpc://", 7) || !strncasecmp(url, "pcast://", 8)) {
        char rest[512];
        snprintf(rest, sizeof rest, "%s", strstr(url, "://") + 3);
        snprintf(url, sizeof url, "https://%s", rest);
    }
    if (strncasecmp(url, "http://", 7) && strncasecmp(url, "https://", 8)) {
        char rest[512];
        snprintf(rest, sizeof rest, "%s", url);
        snprintf(url, sizeof url, "https://%s", rest);
    }
    PodFeed f = { 0 };
    feed_key(url, f.key);
    snprintf(f.url, sizeof f.url, "%s", url);
    PodFeed have;
    if (!pod_feed(f.key, &have)) { snprintf(key, 12, "%s", f.key); return 0; }   /* already there */
    if (update_feed(&f, NULL, err, cap)) return -1;
    f.added = time(NULL);
    pthread_mutex_lock(&fmu_);
    PodFeed *all;
    int n = load_feeds(&all);
    all = xrealloc(all, sizeof(PodFeed) * (n + 1));
    all[n++] = f;
    int bad = save_feeds(all, n);
    pthread_mutex_unlock(&fmu_);
    free(all);
    if (bad) { snprintf(err, (size_t)cap, "The Kindle's storage is full"); return -1; }
    snprintf(key, 12, "%s", f.key);
    logmsg("podcast: subscribed to %s (%s, %d episodes)", f.title, f.url, f.nep);
    return 0;
}

int pod_refresh(const char *key, char *err, int cap)
{
    PodFeed f;
    if (pod_feed(key, &f)) { snprintf(err, (size_t)cap, "Not subscribed"); return -1; }
    int nnew = 0;
    if (update_feed(&f, &nnew, err, cap)) return -1;
    pthread_mutex_lock(&fmu_);
    PodFeed *all;
    int n = load_feeds(&all);
    for (int i = 0; i < n; i++) if (!strcmp(all[i].key, key)) all[i] = f;
    save_feeds(all, n);
    pthread_mutex_unlock(&fmu_);
    free(all);
    return nnew;
}

static void rm_dir(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    closedir(d);
    rmdir(dir);
}

void pod_unsubscribe(const char *key)
{
    pthread_mutex_lock(&fmu_);
    PodFeed *all;
    int n = load_feeds(&all), w = 0;
    for (int i = 0; i < n; i++) if (strcmp(all[i].key, key)) all[w++] = all[i];
    save_feeds(all, w);
    pthread_mutex_unlock(&fmu_);
    free(all);
    char p[300];
    eps_path(key, p, sizeof p);
    unlink(p);
    pod_cover(key, p, sizeof p);
    unlink(p);
    snprintf(p, sizeof p, "%s/dl/%s", POD_DIR, key);
    rm_dir(p);
}

int pod_opml(const char *xml, char (**urls)[512])
{
    *urls = NULL;
    int n = 0;
    const char *end = xml + strlen(xml);
    for (const char *p = xml; p < end;) {
        const char *at;
        const char *nx = element(p, end, "outline", &at, NULL, NULL);
        if (!nx) {   /* outlines that hold others have no </outline> right after: step past the tag */
            const char *q = strstr(p, "<outline");
            if (!q) break;
            at = q + 8;
            nx = strchr(q, '>');
            if (!nx) break;
            nx++;
        }
        char u[512];
        attr(at, end, "xmlUrl", u, sizeof u);
        if (u[0]) { *urls = xrealloc(*urls, sizeof **urls * (n + 1)); snprintf((*urls)[n++], 512, "%s", u); }
        p = at;
    }
    return n;
}

/* ---- episode paths ---- */

int pod_is_path(const char *p) { return p && !strncmp(p, "pod:", 4); }

int pod_parse_path(const char *path, char key[12], char id[20])
{
    if (!pod_is_path(path)) return -1;
    const char *slash = strchr(path + 4, '/');
    if (!slash || slash - path - 4 >= 12 || strlen(slash + 1) >= 20) return -1;
    snprintf(key, 12, "%.*s", (int)(slash - path - 4), path + 4);
    snprintf(id, 20, "%s", slash + 1);
    return 0;
}

void pod_path(const char *key, const char *id, char *out, int cap) { snprintf(out, (size_t)cap, "pod:%s/%s", key, id); }

int pod_lookup(const char *path, PodFeed *f, PodEp *e)
{
    char key[12], id[20];
    if (pod_parse_path(path, key, id)) return -1;
    PodFeed ff;
    if (pod_feed(key, &ff)) return -1;
    PodEp *eps;
    int n = pod_episodes(key, &eps), rc = -1;
    for (int i = 0; i < n; i++)
        if (!strcmp(eps[i].id, id)) { if (e) *e = eps[i]; rc = 0; break; }
    free(eps);
    if (!rc && f) *f = ff;
    return rc;
}

static void dl_file(const char *key, const char *id, const char *ext, char *out, int cap)
{
    snprintf(out, (size_t)cap, "%s/dl/%s/%s.%s", POD_DIR, key, id, ext);
}

int pod_downloaded(const char *path, char *file, int cap)
{
    char key[12], id[20];
    if (pod_parse_path(path, key, id)) return 0;
    static const char *const exts[] = { "mp3", "m4a", "m4b", "aac", "ogg", "oga", "opus", "flac", "wav" };
    for (size_t i = 0; i < ARRAY_LEN(exts); i++) {
        dl_file(key, id, exts[i], file, cap);
        struct stat st;
        if (!stat(file, &st) && st.st_size > 0) return 1;
    }
    return 0;
}

static __thread volatile int *pct_tls;
static void dl_progress(long long got, long long total)
{
    if (pct_tls && total > 0) *pct_tls = (int)(got * 100 / total);
}

/* Two threads of one process may want the same episode: one fetches. */
static pthread_mutex_t imu_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t icv_ = PTHREAD_COND_INITIALIZER;
static char inflight_[4][40];

int pod_fetch(const char *path, char *file, int cap, volatile int *cancel, volatile int *pct, char *err, int errcap)
{
    pthread_mutex_lock(&imu_);
    for (;;) {
        int busy = 0;
        for (int i = 0; i < 4; i++) if (!strcmp(inflight_[i], path)) busy = 1;
        if (!busy) break;
        pthread_cond_wait(&icv_, &imu_);
    }
    if (pod_downloaded(path, file, cap)) { pthread_mutex_unlock(&imu_); return 0; }
    int slot = -1;
    for (int i = 0; i < 4 && slot < 0; i++) if (!inflight_[i][0]) slot = i;
    if (slot >= 0) snprintf(inflight_[slot], sizeof inflight_[slot], "%s", path);
    pthread_mutex_unlock(&imu_);

    int rc = -1;
    PodEp e;
    char key[12], id[20];
    if (pod_lookup(path, NULL, &e) || pod_parse_path(path, key, id)) {
        snprintf(err, (size_t)errcap, "That episode isn't in the feed any more");
    } else {
        dl_file(key, id, e.ext, file, cap);
        pct_tls = pct;
        if (pct) *pct = 0;
        rc = net_download(e.url, file, cancel, dl_progress, err, errcap);
        pct_tls = NULL;
        if (rc) logmsg("podcast: download %s: %s", e.url, err);
    }
    pthread_mutex_lock(&imu_);
    if (slot >= 0) inflight_[slot][0] = 0;
    pthread_cond_broadcast(&icv_);
    pthread_mutex_unlock(&imu_);
    return rc;
}

void pod_remove_download(const char *path)
{
    char f[400];
    while (pod_downloaded(path, f, sizeof f)) if (unlink(f)) break;
}

/* ---- played ---- */

static char *played_;            /* the file's contents, "\n"-wrapped for searching */
static time_t played_mtime_;
static long played_size_;

static void played_load(void)    /* fmu_ held */
{
    struct stat st;
    if (stat(PLAYED_FILE, &st)) { free(played_); played_ = xstrdup("\n"); played_mtime_ = 0; played_size_ = 0; return; }
    if (played_ && st.st_mtime == played_mtime_ && st.st_size == played_size_) return;
    char *d = NULL;
    size_t n = 0;
    if (read_file(PLAYED_FILE, &d, &n)) d = xstrdup(""), n = 0;
    free(played_);
    played_ = xmalloc(n + 3);
    played_[0] = '\n';
    memcpy(played_ + 1, d, n);
    played_[n + 1] = n && d[n - 1] != '\n' ? '\n' : 0;
    played_[n + 2] = 0;
    free(d);
    played_mtime_ = st.st_mtime;
    played_size_ = st.st_size;
}

int pod_played(const char *path)
{
    if (!pod_is_path(path)) return 0;
    char k[48];
    snprintf(k, sizeof k, "\n%s\n", path + 4);
    pthread_mutex_lock(&fmu_);
    played_load();
    int on = strstr(played_, k) != NULL;
    pthread_mutex_unlock(&fmu_);
    return on;
}

void pod_set_played(const char *path, int on)
{
    if (!pod_is_path(path) || pod_played(path) == !!on) return;
    pthread_mutex_lock(&fmu_);
    mkdir_p(POD_DIR);
    if (on) {
        FILE *f = fopen(PLAYED_FILE, "a");
        if (f) { fprintf(f, "%s\n", path + 4); fclose(f); }
    } else {
        played_load();
        char k[48];
        snprintf(k, sizeof k, "\n%s\n", path + 4);
        char *at = strstr(played_, k);
        if (at) {
            FILE *f = fopen(PLAYED_FILE ".tmp", "w");
            if (f) {
                fwrite(played_ + 1, 1, (size_t)(at - played_), f);
                fputs(at + strlen(k), f);
                commit_file(f, PLAYED_FILE ".tmp", PLAYED_FILE);
            }
        }
    }
    played_mtime_ = 0;   /* read it again next time */
    free(played_);
    played_ = NULL;
    pthread_mutex_unlock(&fmu_);
}

int pod_unplayed_new(const PodFeed *f)
{
    PodEp *e;
    int n = pod_episodes(f->key, &e), c = 0;
    long since = f->added - 14 * 86400;   /* what came out just before subscribing counts too */
    for (int i = 0; i < n && e[i].date >= since; i++) {
        char p[48];
        pod_path(f->key, e[i].id, p, sizeof p);
        if (!pod_played(p)) c++;
    }
    free(e);
    return c;
}

static long long du(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    long long sum = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        sum += S_ISDIR(st.st_mode) ? du(p) : (long long)st.st_size;
    }
    closedir(d);
    return sum;
}

long long pod_storage(void) { return du(POD_DIR "/dl"); }

void pod_clear_downloads(void)
{
    DIR *d = opendir(POD_DIR "/dl");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[600];
        snprintf(p, sizeof p, "%s/dl/%s", POD_DIR, e->d_name);
        rm_dir(p);
    }
    closedir(d);
}

/* ===================================================================== */
/* Background work                                                         */
/* ===================================================================== */

static pthread_mutex_t jmu_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jcv_ = PTHREAD_COND_INITIALIZER;
static PodStatus st_;
static int job_kind_, job_force_, job_started_;
static char job_arg_[512], job_title_[200];
static char (*dlq_)[40];
static int ndlq_;
static volatile int stop_;

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

static int itunes_hits(const cJSON *results, PodHit **out)
{
    int n = 0;
    *out = NULL;
    const cJSON *r;
    cJSON_ArrayForEach(r, results) {
        const char *feed = jstr(r, "feedUrl");
        if (!feed[0]) continue;
        *out = xrealloc(*out, sizeof(PodHit) * (n + 1));
        PodHit *h = &(*out)[n++];
        memset(h, 0, sizeof *h);
        snprintf(h->title, sizeof h->title, "%s", jstr(r, "collectionName"));
        snprintf(h->author, sizeof h->author, "%s", jstr(r, "artistName"));
        snprintf(h->url, sizeof h->url, "%s", feed);
        snprintf(h->genre, sizeof h->genre, "%s", jstr(r, "primaryGenreName"));
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(r, "trackCount");
        h->count = cJSON_IsNumber(c) ? c->valueint : 0;
    }
    return n;
}

static void do_search(int kind, const char *term)
{
    char err[200] = "", url[1200];
    PodHit *hits = NULL;
    int n = 0;
    char *body = NULL;
    if (kind == PJ_SEARCH) {
        char *q = net_escape(term);
        snprintf(url, sizeof url, "https://itunes.apple.com/search?media=podcast&entity=podcast&limit=40&term=%s", q);
        free(q);
        long code = net_get(url, NULL, NULL, NULL, &body, NULL, 4 << 20, 30, err, sizeof err);
        cJSON *j = code == 200 && body ? cJSON_Parse(body) : NULL;
        if (j) n = itunes_hits(cJSON_GetObjectItemCaseSensitive(j, "results"), &hits);
        else if (!err[0]) snprintf(err, sizeof err, "The podcast directory didn't answer");
        cJSON_Delete(j);
    } else {   /* the charts give ids; a lookup turns them into feeds */
        long code = net_get("https://itunes.apple.com/us/rss/toppodcasts/limit=40/json", NULL, NULL, NULL, &body, NULL,
                            4 << 20, 30, err, sizeof err);
        cJSON *j = code == 200 && body ? cJSON_Parse(body) : NULL;
        char ids[1000] = "";
        const cJSON *e;
        cJSON *entries = j ? cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(j, "feed"), "entry") : NULL;
        cJSON_ArrayForEach(e, entries) {
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(e, "id"), "attributes");
            const char *v = jstr(id, "im:id");
            if (v[0] && strlen(ids) + strlen(v) + 2 < sizeof ids) { if (ids[0]) strcat(ids, ","); strcat(ids, v); }
        }
        cJSON_Delete(j);
        free(body);
        body = NULL;
        if (ids[0]) {
            snprintf(url, sizeof url, "https://itunes.apple.com/lookup?entity=podcast&id=%s", ids);
            code = net_get(url, NULL, NULL, NULL, &body, NULL, 4 << 20, 30, err, sizeof err);
            j = code == 200 && body ? cJSON_Parse(body) : NULL;
            if (j) n = itunes_hits(cJSON_GetObjectItemCaseSensitive(j, "results"), &hits);
            cJSON_Delete(j);
        }
        if (!n && !err[0]) snprintf(err, sizeof err, "The podcast directory didn't answer");
    }
    free(body);
    pthread_mutex_lock(&jmu_);
    free(st_.hits);
    st_.hits = hits;
    st_.nhits = n;
    st_.ok = n > 0 || !err[0];
    snprintf(st_.err, sizeof st_.err, "%s", n ? "" : err);
    pthread_mutex_unlock(&jmu_);
}

static void queue_download(const char *path)   /* jmu_ held */
{
    for (int i = 0; i < ndlq_; i++) if (!strcmp(dlq_[i], path)) return;
    if (!strcmp(st_.dl_path, path)) return;
    dlq_ = xrealloc(dlq_, sizeof *dlq_ * (ndlq_ + 1));
    snprintf(dlq_[ndlq_++], 40, "%s", path);
    st_.dl_queued = ndlq_ + (st_.dl_path[0] != 0);
    pthread_cond_broadcast(&jcv_);
}

static void do_refresh(int force)
{
    PodFeed *f;
    int n = pod_feeds(&f), total = 0, failed = 0;
    char err[200] = "";
    for (int i = 0; i < n && !stop_; i++) {
        if (!force && time(NULL) - f[i].checked < 3 * 3600) continue;
        char e[200];
        int k = pod_refresh(f[i].key, e, sizeof e);
        if (k < 0) { failed++; snprintf(err, sizeof err, "%s: %s", f[i].title, e); continue; }
        total += k;
        if (cfg.pod_autodl) {   /* the newest episode, if it hasn't been heard */
            PodEp *eps;
            int ne = pod_episodes(f[i].key, &eps);
            if (ne) {
                char p[48], file[400];
                pod_path(f[i].key, eps[0].id, p, sizeof p);
                if (!pod_played(p) && !pod_downloaded(p, file, sizeof file) && (k > 0 || force)) {
                    pthread_mutex_lock(&jmu_);
                    queue_download(p);
                    pthread_mutex_unlock(&jmu_);
                }
            }
            free(eps);
        }
    }
    free(f);
    pthread_mutex_lock(&jmu_);
    st_.nnew = total;
    st_.ok = !failed || failed < n;
    snprintf(st_.err, sizeof st_.err, "%s", failed ? err : "");
    pthread_mutex_unlock(&jmu_);
}

static void *job_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&jmu_);
    while (!stop_) {
        if (!job_kind_) { pthread_cond_wait(&jcv_, &jmu_); continue; }
        int kind = job_kind_, force = job_force_;
        char a[512], title[200];
        snprintf(a, sizeof a, "%s", job_arg_);
        snprintf(title, sizeof title, "%s", job_title_);
        job_kind_ = 0;
        st_.busy = 1;
        st_.kind = kind;
        st_.err[0] = 0;
        snprintf(st_.what, sizeof st_.what, "%s", kind == PJ_SUBSCRIBE ? title : a);
        pthread_mutex_unlock(&jmu_);
        if (kind == PJ_SEARCH || kind == PJ_TOP) do_search(kind, a);
        else if (kind == PJ_REFRESH) do_refresh(force);
        else if (kind == PJ_SUBSCRIBE) {
            char key[12] = "", err[200] = "";
            int rc = pod_subscribe(a, key, err, sizeof err);
            if (!rc && cfg.pod_autodl) {
                PodEp *eps;
                if (pod_episodes(key, &eps) > 0) {
                    char p[48];
                    pod_path(key, eps[0].id, p, sizeof p);
                    pthread_mutex_lock(&jmu_);
                    queue_download(p);
                    pthread_mutex_unlock(&jmu_);
                }
                free(eps);
            }
            pthread_mutex_lock(&jmu_);
            st_.ok = !rc;
            snprintf(st_.key, sizeof st_.key, "%s", rc ? "" : key);
            snprintf(st_.err, sizeof st_.err, "%s", err);
            pthread_mutex_unlock(&jmu_);
        }
        pthread_mutex_lock(&jmu_);
        st_.busy = 0;
        st_.gen++;
    }
    pthread_mutex_unlock(&jmu_);
    return NULL;
}

static void *dl_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&jmu_);
    while (!stop_) {
        if (!ndlq_) { pthread_cond_wait(&jcv_, &jmu_); continue; }
        char path[40];
        snprintf(path, sizeof path, "%s", dlq_[0]);
        memmove(dlq_, dlq_ + 1, sizeof *dlq_ * (ndlq_ - 1));
        ndlq_--;
        snprintf(st_.dl_path, sizeof st_.dl_path, "%s", path);
        st_.dl_pct = 0;
        st_.dl_queued = ndlq_ + 1;
        pthread_mutex_unlock(&jmu_);
        char file[400], err[200] = "";
        /* the percentage goes straight into the status: one int, read under the lock */
        int rc = pod_fetch(path, file, sizeof file, &stop_, (volatile int *)&st_.dl_pct, err, sizeof err);
        pthread_mutex_lock(&jmu_);
        st_.dl_path[0] = 0;
        st_.dl_pct = 0;
        st_.dl_queued = ndlq_;
        snprintf(st_.dl_err, sizeof st_.dl_err, "%s", rc ? err : "");
        st_.dl_gen++;
    }
    pthread_mutex_unlock(&jmu_);
    return NULL;
}

static void start_threads(void)   /* jmu_ held */
{
    if (job_started_) return;
    job_started_ = 1;
    pthread_t a, b;
    pthread_create(&a, NULL, job_thread, NULL);
    pthread_detach(a);
    pthread_create(&b, NULL, dl_thread, NULL);
    pthread_detach(b);
}

static void submit(int kind, const char *arg, const char *title, int force)
{
    pthread_mutex_lock(&jmu_);
    start_threads();
    job_kind_ = kind;
    job_force_ = force;
    snprintf(job_arg_, sizeof job_arg_, "%s", arg ? arg : "");
    snprintf(job_title_, sizeof job_title_, "%s", title ? title : "");
    st_.busy = 1;   /* shows at once, before the thread wakes */
    st_.kind = kind;
    pthread_cond_broadcast(&jcv_);
    pthread_mutex_unlock(&jmu_);
}

void pod_search(const char *term) { submit(term && term[0] ? PJ_SEARCH : PJ_TOP, term, NULL, 0); }
void pod_job_subscribe(const char *url, const char *title) { submit(PJ_SUBSCRIBE, url, title, 0); }
void pod_job_refresh(int force) { submit(PJ_REFRESH, NULL, NULL, force); }

void pod_job_download(const char *path)
{
    pthread_mutex_lock(&jmu_);
    start_threads();
    queue_download(path);
    pthread_mutex_unlock(&jmu_);
}

int pod_job_downloading(const char *path)
{
    pthread_mutex_lock(&jmu_);
    int on = !strcmp(st_.dl_path, path);
    for (int i = 0; i < ndlq_ && !on; i++) on = !strcmp(dlq_[i], path);
    pthread_mutex_unlock(&jmu_);
    return on;
}

void pod_status_lock(PodStatus **s) { pthread_mutex_lock(&jmu_); *s = &st_; }
void pod_status_unlock(void) { pthread_mutex_unlock(&jmu_); }

void pod_stop(void)
{
    pthread_mutex_lock(&jmu_);
    ndlq_ = 0;
    stop_ = 1;
    pthread_cond_broadcast(&jcv_);
    pthread_mutex_unlock(&jmu_);
}
