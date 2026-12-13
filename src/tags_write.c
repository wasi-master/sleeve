/* Changing tags in MP3, FLAC, Ogg Vorbis, Opus and M4A/M4B files. Included by
 * tags.c, whose readers it shares.
 *
 * A change writes a whole new copy of the file and then swaps it in, so a
 * crash or an empty battery never leaves half a song. Whatever the editor
 * doesn't know (other frames, comments, atoms, chapters) is carried over. */
#include <errno.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <unistd.h>

#define TAG_TMP DATA_DIR "/tag.tmp"   /* the same drive as the music, so it can be renamed into place */
#define TAG_PAD 4096
#define TAG_MAX (64u << 20)

static void add(Buf *b, const void *p, size_t n)
{
    b->d = xrealloc(b->d, b->n + n + 1);
    if (n) memcpy(b->d + b->n, p, n);
    b->n += n;
}
static void add_be32(Buf *b, uint32_t v) { uint8_t x[4] = { v >> 24, v >> 16, v >> 8, v }; add(b, x, 4); }
static void add_le32(Buf *b, uint32_t v) { uint8_t x[4] = { v, v >> 8, v >> 16, v >> 24 }; add(b, x, 4); }
static void set_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void set_le32(uint8_t *p, uint32_t v) { p[3] = v >> 24; p[2] = v >> 16; p[1] = v >> 8; p[0] = v; }

static int is_jpeg(const uint8_t *p, size_t n) { return n > 3 && p[0] == 0xFF && p[1] == 0xD8; }

typedef struct {
    FILE *in, *out;
    long size;
    const TagEdit *e;
    char *err;
    size_t cap;
    void (*step)(double);
} Job;

static int no(Job *j, const char *why) { if (!j->err[0]) snprintf(j->err, j->cap, "%s", why); return -1; }
static int put(Job *j, const void *p, size_t n)
{
    return !n || fwrite(p, 1, n, j->out) == n ? 0 : no(j, errno == ENOSPC ? "The Kindle's storage is full" : "Couldn't write the file");
}
static int copy(Job *j, long from, long to)
{
    static const size_t N = 256 << 10;
    uint8_t *b = xmalloc(N);
    int bad = fseek(j->in, from, SEEK_SET) ? no(j, "Couldn't read the file") : 0;
    while (!bad && from < to) {
        size_t n = fread(b, 1, MIN(N, (size_t)(to - from)), j->in);
        if (!n) { bad = no(j, "Couldn't read the file"); break; }
        bad = put(j, b, n);
        from += (long)n;
        if (j->step) j->step((double)from / j->size);
    }
    free(b);
    return bad;
}

/* Several values in one field are shown and typed as "A; B". */
static int multi(int f) { return f == TF_ARTIST || f == TF_GENRE; }
static void join(char *to, const char *v)
{
    size_t n = strlen(to);
    if (!*v) return;
    snprintf(to + n, TF_CAP - n, "%s%s", n ? "; " : "", v);
}
/* Steps through them: the next value into out, 0 at the end. */
static int next_value(const char **p, int f, char *out, size_t cap)
{
    if (!**p) return 0;
    const char *e = multi(f) ? strstr(*p, "; ") : NULL;
    size_t n = e ? (size_t)(e - *p) : strlen(*p);
    snprintf(out, cap, "%.*s", (int)MIN(n, cap - 1), *p);
    str_trim(out);
    *p += n + (e ? 2 : 0);
    return 1;
}

/* ---------- ID3v2 (MP3; some FLAC files have one too) ---------- */

typedef struct { char id[5]; uint8_t flags[2]; uint8_t *d; size_t n; } Frame;

/* 2.2's three-letter names, for turning such a tag into 2.3 */
static const char *const id3_22[][2] = {
    { "BUF", "RBUF" }, { "CNT", "PCNT" }, { "COM", "COMM" }, { "ETC", "ETCO" }, { "GEO", "GEOB" }, { "IPL", "IPLS" }, { "MCI", "MCDI" },
    { "MLL", "MLLT" }, { "PIC", "APIC" }, { "POP", "POPM" }, { "REV", "RVRB" }, { "SLT", "SYLT" }, { "STC", "SYTC" }, { "TAL", "TALB" },
    { "TBP", "TBPM" }, { "TCM", "TCOM" }, { "TCO", "TCON" }, { "TCP", "TCMP" }, { "TCR", "TCOP" }, { "TDA", "TDAT" }, { "TDY", "TDLY" },
    { "TEN", "TENC" }, { "TFT", "TFLT" }, { "TIM", "TIME" }, { "TKE", "TKEY" }, { "TLA", "TLAN" }, { "TLE", "TLEN" }, { "TMT", "TMED" },
    { "TOA", "TOPE" }, { "TOF", "TOFN" }, { "TOL", "TOLY" }, { "TOR", "TORY" }, { "TOT", "TOAL" }, { "TP1", "TPE1" }, { "TP2", "TPE2" },
    { "TP3", "TPE3" }, { "TP4", "TPE4" }, { "TPA", "TPOS" }, { "TPB", "TPUB" }, { "TRC", "TSRC" }, { "TRD", "TRDA" }, { "TRK", "TRCK" },
    { "TS2", "TSO2" }, { "TSA", "TSOA" }, { "TSC", "TSOC" }, { "TSI", "TSIZ" }, { "TSP", "TSOP" }, { "TSS", "TSSE" }, { "TST", "TSOT" },
    { "TT1", "TIT1" }, { "TT2", "TIT2" }, { "TT3", "TIT3" }, { "TXT", "TEXT" }, { "TXX", "TXXX" }, { "TYE", "TYER" }, { "UFI", "UFID" },
    { "ULT", "USLT" }, { "WAF", "WOAF" }, { "WAR", "WOAR" }, { "WAS", "WOAS" }, { "WCM", "WCOM" }, { "WCP", "WCOP" }, { "WPB", "WPUB" },
    { "WXX", "WXXX" },
};

static void frames_free(Frame *f, int n)
{
    for (int i = 0; i < n; i++) free(f[i].d);
    free(f);
}

/* Takes the tag apart. -1 if it doesn't add up: better not to touch that. */
static int frames_split(const Buf *t, int ver, int all_unsync, Frame **out, int *count)
{
    Frame *fr = NULL;
    int n = 0;
    size_t i = 0, idl = ver == 2 ? 3 : 4, hl = ver == 2 ? 6 : 10;
    while (i < t->n && t->d[i]) {
        if (i + hl > t->n) goto bad;
        const uint8_t *h = t->d + i;
        for (size_t k = 0; k < idl; k++)
            if (!((h[k] >= 'A' && h[k] <= 'Z') || (h[k] >= '0' && h[k] <= '9') || (h[k] == ' ' && k == idl - 1))) goto bad;
        uint32_t sz = frame_size(t, i, ver);
        if (sz > t->n - i - hl) goto bad;
        Frame f = { { 0 }, { 0, 0 }, xmalloc(sz + 8), sz };
        memcpy(f.id, h, idl);
        memcpy(f.d, h + hl, sz);
        if (ver > 2) { f.flags[0] = h[8]; f.flags[1] = h[9]; }
        if (ver == 4 && (all_unsync || (h[9] & 2))) { f.n = unsync(f.d, f.n); f.flags[1] &= (uint8_t)~2; }
        if (ver == 4 && (f.flags[1] & 0x4D) == 1 && f.n >= 4) {   /* its length once more, which nothing needs now */
            memmove(f.d, f.d + 4, f.n -= 4);
            f.flags[1] = 0;
        }
        if (ver == 2) {
            const char *id = NULL;
            for (int k = 0; k < (int)ARRAY_LEN(id3_22); k++) if (!strcmp(f.id, id3_22[k][0])) id = id3_22[k][1];
            if (!strcmp(f.id, "PIC") && f.n > 5) {   /* "JPG" becomes "image/jpeg" */
                const char *mime = !memcmp(f.d + 1, "PNG", 3) ? "image/png" : "image/jpeg";
                Buf b = { 0 };
                add(&b, f.d, 1);
                add(&b, mime, strlen(mime) + 1);
                add(&b, f.d + 4, f.n - 4);
                free(f.d);
                f.d = b.d;
                f.n = b.n;
            }
            if (id) strcpy(f.id, id);
        }
        if (strlen(f.id) == 4 && f.n) {
            fr = xrealloc(fr, sizeof *fr * (size_t)(n + 1));
            fr[n++] = f;
        } else free(f.d);
        i += hl + sz;
    }
    for (; i < t->n; i++) if (t->d[i]) goto bad;   /* only padding may follow */
    *out = fr;
    *count = n;
    return 0;
bad:
    frames_free(fr, n);
    return -1;
}

static void frame_add(Buf *b, int ver, const char *id, const uint8_t flags[2], const uint8_t *d, size_t n)
{
    uint8_t h[10] = { 0 };
    memcpy(h, id, 4);
    if (ver == 4) { h[4] = n >> 21 & 127; h[5] = n >> 14 & 127; h[6] = n >> 7 & 127; h[7] = n & 127; }
    else set_be32(h + 4, (uint32_t)n);
    if (flags) { h[8] = flags[0]; h[9] = flags[1]; }
    add(b, h, 10);
    add(b, d, n);
}

/* Text as 2.3 and 2.4 want it: plain when it can be, else UTF-16 or UTF-8. */
static void text_frame(Buf *b, int ver, const char *id, int field, const char *v)
{
    char one[TF_CAP];
    const char *p = v;
    Buf t = { 0 };
    int wide = 0;
    for (const char *s = v; *s; s++) if (*s & 0x80) wide = 1;
    uint8_t enc = !wide ? 0 : ver == 4 ? 3 : 1;
    add(&t, &enc, 1);
    if (ver == 4) {
        for (int k = 0; next_value(&p, field, one, sizeof one); k++) {
            if (k) add(&t, "", 1);
            add(&t, one, strlen(one));
        }
    } else if (!wide) add(&t, v, strlen(v));
    else {
        add(&t, "\xff\xfe", 2);
        for (const uint8_t *s = (const uint8_t *)v; *s; ) {
            uint32_t c = *s++;
            int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            if (more) c &= 0x3f >> more;
            for (; more && (*s & 0xC0) == 0x80; more--) c = c << 6 | (*s++ & 63);
            uint8_t u[4];
            if (c >= 0x10000) {
                uint32_t hi = 0xD800 + ((c - 0x10000) >> 10), lo = 0xDC00 + ((c - 0x10000) & 0x3ff);
                u[0] = hi; u[1] = hi >> 8; u[2] = lo; u[3] = lo >> 8;
                add(&t, u, 4);
            } else { u[0] = c; u[1] = c >> 8; add(&t, u, 2); }
        }
    }
    frame_add(b, ver, id, NULL, t.d, t.n);
    free(t.d);
}

static int id3_ids(int field, int ver, const char *ids[4])   /* [0] is written; all are replaced */
{
    static const char *const one[] = { "TIT2", "TPE1", "TALB", "TPE2", "TCON", NULL, "TRCK", "TPOS" };
    if (field != TF_YEAR) { ids[0] = one[field]; return 1; }
    ids[0] = ver == 4 ? "TDRC" : "TYER";
    ids[1] = ver == 4 ? "TYER" : "TDRC";
    ids[2] = "TDAT";
    ids[3] = "TDOR";
    return 4;
}

static int pic_type(const Frame *f)   /* an APIC's: 3 is the front cover */
{
    size_t i = 1;
    while (i < f->n && f->d[i]) i++;
    return i + 1 < f->n ? f->d[i + 1] : 0;
}

/* The new tag, header and padding included; empty when there's nothing to say. */
static int id3_build(Job *j, Buf *out, long *audio_start)
{
    Buf tag = { 0 }, body = { 0 };
    int ver = 3, n = 0;
    uint8_t h[10] = { 0 };
    Frame *fr = NULL;
    *audio_start = 0;
    read_at(j->in, 0, h, 10);
    if (id3v2_load(j->in, &tag, &ver, audio_start) == 0) {
        int bad = ver < 2 || ver > 4 || *audio_start > j->size || frames_split(&tag, ver, ver == 4 && (h[5] & 0x80), &fr, &n);
        free(tag.d);
        if (bad) return no(j, "Its tag is damaged");
    } else if (!memcmp(h, "ID3", 3)) return no(j, "Its tag is damaged");
    if (ver == 2) ver = 3;
    for (int f = 0; f < TF_N; f++) {
        const char *ids[4];
        if (!j->e->v[f]) continue;
        int k = id3_ids(f, ver, ids);
        for (int i = 0; i < n; i++)
            for (int m = 0; m < k; m++) if (!strcmp(fr[i].id, ids[m])) fr[i].id[0] = 0;
        if (j->e->v[f][0]) text_frame(&body, ver, ids[0], f, j->e->v[f]);
    }
    for (int i = 0; i < n; i++) {
        if (!fr[i].id[0]) continue;
        if (!strcmp(fr[i].id, "APIC") && (j->e->art == 2 || (j->e->art == 1 && (pic_type(&fr[i]) == 3 || !pic_type(&fr[i]))))) continue;
        frame_add(&body, ver, fr[i].id, fr[i].flags, fr[i].d, fr[i].n);
    }
    frames_free(fr, n);
    if (j->e->art == 1) {
        Buf p = { 0 };
        const char *mime = is_jpeg(j->e->pic, j->e->npic) ? "image/jpeg" : "image/png";
        add(&p, "", 1);
        add(&p, mime, strlen(mime) + 1);
        add(&p, "\3", 2);   /* front cover, no description */
        add(&p, j->e->pic, j->e->npic);
        frame_add(&body, ver, "APIC", NULL, p.d, p.n);
        free(p.d);
    }
    if (body.n) {
        uint8_t pad[TAG_PAD] = { 0 };
        size_t sz = body.n + sizeof pad;
        if (sz >= 1u << 28) { free(body.d); return no(j, "Its tag is too big"); }
        uint8_t nh[10] = { 'I', 'D', '3', (uint8_t)ver, 0, 0, sz >> 21 & 127, sz >> 14 & 127, sz >> 7 & 127, sz & 127 };
        add(out, nh, 10);
        add(out, body.d, body.n);
        add(out, pad, sizeof pad);
    }
    free(body.d);
    return 0;
}

static void v1_text(uint8_t *to, int cap, const char *v)
{
    int n = 0;
    memset(to, 0, (size_t)cap);
    for (const uint8_t *s = (const uint8_t *)v; *s && n < cap; ) {
        uint32_t c = *s++;
        if (c >= 0xC0) {
            c = c < 0xC4 ? (c & 3) << 6 | (*s & 63) : '?';
            while ((*s & 0xC0) == 0x80) s++;
        }
        to[n++] = (uint8_t)c;
    }
}

static int mp3_rewrite(Job *j)
{
    Buf head = { 0 };
    long start, end = j->size;
    uint8_t m[12] = { 0 }, v1[128];
    if (id3_build(j, &head, &start)) return -1;
    read_at(j->in, start, m, sizeof m);
    int bad = 0;
    if (!memcmp(m, "fLaC", 4) || !memcmp(m, "OggS", 4) || !memcmp(m, "RIFF", 4) || !memcmp(m + 4, "ftyp", 4))
        bad = no(j, "It isn't really an MP3 file");
    int has_v1 = j->size - start > 128 && !read_at(j->in, j->size - 128, v1, 128) && !memcmp(v1, "TAG", 3);
    if (has_v1) {   /* the old short tag at the end: keep it in step */
        const char *const *v = j->e->v;
        end -= 128;
        if (v[TF_TITLE]) v1_text(v1 + 3, 30, v[TF_TITLE]);
        if (v[TF_ARTIST]) v1_text(v1 + 33, 30, v[TF_ARTIST]);
        if (v[TF_ALBUM]) v1_text(v1 + 63, 30, v[TF_ALBUM]);
        if (v[TF_YEAR]) v1_text(v1 + 93, 4, v[TF_YEAR]);
        if (v[TF_TRACK]) { int t = atoi(v[TF_TRACK]); v1[125] = 0; v1[126] = t > 0 && t < 256 ? (uint8_t)t : 0; }
        if (v[TF_GENRE]) {
            const char *p = v[TF_GENRE];
            char g[TF_CAP] = "";
            next_value(&p, TF_GENRE, g, sizeof g);
            v1[127] = 255;
            for (int i = 0; i < (int)ARRAY_LEN(id3_genres); i++) if (!strcasecmp(g, id3_genres[i])) v1[127] = (uint8_t)i;
        }
    }
    bad = bad || put(j, head.d, head.n) || copy(j, start, end) || (has_v1 && put(j, v1, 128));
    free(head.d);
    return bad ? -1 : 0;
}

/* ---------- Vorbis comments (FLAC, Ogg Vorbis, Opus) ---------- */

static const char *const vc_keys[TF_N][3] = {
    { "TITLE" }, { "ARTIST" }, { "ALBUM" }, { "ALBUMARTIST", "ALBUM ARTIST" }, { "GENRE" }, { "DATE", "YEAR" }, { "TRACKNUMBER" }, { "DISCNUMBER" },
};

static int vc_field(const char *kv, size_t n)
{
    const char *eq = memchr(kv, '=', n);
    if (!eq) return -1;
    for (int f = 0; f < TF_N; f++)
        for (int k = 0; k < 3 && vc_keys[f][k]; k++)
            if (strlen(vc_keys[f][k]) == (size_t)(eq - kv) && !strncasecmp(kv, vc_keys[f][k], (size_t)(eq - kv))) return f;
    return -1;
}

static void b64_add(Buf *b, const uint8_t *p, size_t n)
{
    static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    b->d = xrealloc(b->d, b->n + (n + 2) / 3 * 4 + 1);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        b->d[b->n++] = a[v >> 18];
        b->d[b->n++] = a[v >> 12 & 63];
        b->d[b->n++] = i + 1 < n ? a[v >> 6 & 63] : '=';
        b->d[b->n++] = i + 2 < n ? a[v & 63] : '=';
    }
}

static int be16(const uint8_t *p) { return p[0] << 8 | p[1]; }

/* A FLAC picture block's contents. Some programs want the size filled in. */
static void picture_block(Buf *b, const uint8_t *pic, size_t n)
{
    int jpeg = is_jpeg(pic, n);
    const char *mime = jpeg ? "image/jpeg" : "image/png";
    uint32_t w = 0, h = 0;
    if (!jpeg && n > 24) { w = be32(pic + 16); h = be32(pic + 20); }
    for (size_t i = 2; jpeg && i + 9 < n && pic[i] == 0xFF; i += 2 + (size_t)be16(pic + i + 2)) {
        int m = pic[i + 1];
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) { h = (uint32_t)be16(pic + i + 5); w = (uint32_t)be16(pic + i + 7); break; }
    }
    add_be32(b, 3);
    add_be32(b, (uint32_t)strlen(mime));
    add(b, mime, strlen(mime));
    add_be32(b, 0);
    add_be32(b, w);
    add_be32(b, h);
    add_be32(b, 24);
    add_be32(b, 0);
    add_be32(b, (uint32_t)n);
    add(b, pic, n);
}

/* The comments from c with the change made. used: where they end in c. */
static int comments_build(Job *j, const uint8_t *c, size_t n, int ogg, Buf *out, size_t *used)
{
    static const char pic[] = "METADATA_BLOCK_PICTURE=", old[] = "COVERART";
    uint32_t vl = n >= 8 ? le32(c) : 0;
    if (n < 8 || vl > n - 8) return no(j, "Its tag is damaged");
    uint32_t cnt = le32(c + 4 + vl), kept = 0;
    size_t p = 8 + vl, at;
    add(out, c, 4 + vl);
    at = out->n;
    add_le32(out, 0);
    for (int f = 0; f < TF_N; f++) {
        char one[TF_CAP], kv[TF_CAP + 20];
        const char *v = j->e->v[f];
        while (v && next_value(&v, f, one, sizeof one)) {
            snprintf(kv, sizeof kv, "%s=%s", vc_keys[f][0], one);
            add_le32(out, (uint32_t)strlen(kv));
            add(out, kv, strlen(kv));
            kept++;
        }
    }
    for (uint32_t k = 0; k < cnt; k++) {
        if (p + 4 > n || le32(c + p) > n - p - 4) return no(j, "Its tag is damaged");
        uint32_t l = le32(c + p);
        const char *kv = (const char *)c + p + 4;
        int f = vc_field(kv, l), drop = f >= 0 && j->e->v[f];
        if (j->e->art && l >= sizeof old - 1 && !strncasecmp(kv, old, sizeof old - 1)) drop = 1;   /* COVERART and COVERARTMIME */
        if (j->e->art && l >= sizeof pic - 1 && !strncasecmp(kv, pic, sizeof pic - 1)) {
            uint8_t t[16] = { 0 };
            b64_decode(kv + sizeof pic - 1, MIN(8, l - (sizeof pic - 1)), t);
            drop = j->e->art == 2 || be32(t) == 3 || be32(t) == 0;
        }
        if (!drop) { add(out, c + p, 4 + l); kept++; }
        p += 4 + l;
    }
    if (ogg && j->e->art == 1) {
        Buf raw = { 0 }, kv = { 0 };
        picture_block(&raw, j->e->pic, j->e->npic);
        add(&kv, pic, sizeof pic - 1);
        b64_add(&kv, raw.d, raw.n);
        add_le32(out, (uint32_t)kv.n);
        add(out, kv.d, kv.n);
        kept++;
        free(raw.d);
        free(kv.d);
    }
    set_le32(out->d + at, kept);
    *used = p;
    return 0;
}

/* ---------- FLAC ---------- */

static void flac_block(Buf *b, int type, const uint8_t *d, size_t n)
{
    uint8_t h[4] = { (uint8_t)type, n >> 16, n >> 8, n };
    add(b, h, 4);
    add(b, d, n);
}

static int flac_rewrite(Job *j)
{
    Buf out = { 0 }, vc = { 0 };
    static const uint8_t blank[] = { 6, 0, 0, 0, 'S', 'l', 'e', 'e', 'v', 'e', 0, 0, 0, 0 };
    static const uint8_t pad[TAG_PAD];
    long start;
    uint8_t h[4];
    size_t used;
    int last = 0, seen = 0, bad = 0;
    if (id3_build(j, &out, &start)) return -1;
    if (!start) { free(out.d); out = (Buf){ 0 }; }   /* it had no ID3 tag, and shouldn't */
    if (read_at(j->in, start, h, 4) || memcmp(h, "fLaC", 4)) { free(out.d); return no(j, "It isn't really a FLAC file"); }
    add(&out, h, 4);
    for (long off = start + 4; !bad; ) {
        if (read_at(j->in, off, h, 4)) { bad = no(j, "Its tag is damaged"); break; }
        uint32_t len = be24(h + 1);
        int type = h[0] & 0x7f;
        last = h[0] & 0x80;
        uint8_t *d = xmalloc(len + 1);
        if (type == 127 || read_at(j->in, off + 4, d, len)) bad = no(j, "Its tag is damaged");
        else if (type == 4 && !seen) {
            seen = 1;
            bad = comments_build(j, d, len, 0, &vc, &used);
            if (!bad) flac_block(&out, 4, vc.d, vc.n);
        } else if (type == 6 && (j->e->art == 2 || (j->e->art == 1 && len > 4 && (be32(d) == 3 || be32(d) == 0)))) {
            /* the old cover */
        } else if (type != 1) flac_block(&out, type, d, len);
        free(d);
        off += 4 + (long)len;
        start = off;
        if (last) break;
    }
    if (!bad && !seen) {
        bad = comments_build(j, blank, sizeof blank, 0, &vc, &used);
        if (!bad) flac_block(&out, 4, vc.d, vc.n);
    }
    if (!bad && j->e->art == 1) {
        Buf p = { 0 };
        picture_block(&p, j->e->pic, j->e->npic);
        flac_block(&out, 6, p.d, p.n);
        free(p.d);
    }
    if (!bad && vc.n >= 1u << 24) bad = no(j, "Its tag is too big");
    if (!bad) flac_block(&out, 0x80 | 1, pad, sizeof pad);   /* the last block */
    bad = bad || put(j, out.d, out.n) || copy(j, start, j->size);
    free(out.d);
    free(vc.d);
    return bad ? -1 : 0;
}

/* ---------- Ogg ---------- */

static uint32_t ogg_crc(const uint8_t *p, size_t n)
{
    static uint32_t t[256];
    if (!t[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t r = i << 24;
            for (int k = 0; k < 8; k++) r = r & 0x80000000 ? r << 1 ^ 0x04c11db7 : r << 1;
            t[i] = r;
        }
    uint32_t c = 0;
    for (size_t i = 0; i < n; i++) c = c << 8 ^ t[(c >> 24 ^ p[i]) & 255];
    return c;
}

#define OGG_PAGE (27 + 255 + 255 * 255)

/* The next page into pg; its length, 0 at the end, -1 when it isn't one. */
static long ogg_page(FILE *f, uint8_t *pg)
{
    size_t n = fread(pg, 1, 27, f), body = 0;
    if (!n) return 0;
    if (n < 27 || memcmp(pg, "OggS", 4) || fread(pg + 27, 1, pg[26], f) != pg[26]) return -1;
    for (int i = 0; i < pg[26]; i++) body += pg[27 + i];
    return fread(pg + 27 + pg[26], 1, body, f) == body ? (long)(27 + pg[26] + body) : -1;
}

static int ogg_put(Job *j, uint8_t *pg, size_t n, uint32_t seq)
{
    set_le32(pg + 18, seq);
    set_le32(pg + 22, 0);
    set_le32(pg + 22, ogg_crc(pg, n));
    return put(j, pg, n);
}

static int ogg_rewrite(Job *j)
{
    uint8_t *pg = xmalloc(OGG_PAGE), serial[4], type = 0;
    Buf pk[2] = { { 0 }, { 0 } }, nc = { 0 };
    int want = 0, have = 0, bad = 0;
    uint32_t old_seq = 0, seq = 1;
    long n;
    rewind(j->in);
    n = ogg_page(j->in, pg);
    if (n < 0 || !n) bad = no(j, "It isn't really an Ogg file");
    else {
        const uint8_t *d = pg + 27 + pg[26];
        size_t body = (size_t)n - 27 - pg[26];
        if (body >= 7 && !memcmp(d, "\x01vorbis", 7)) want = 2;         /* comments, then the codec's tables */
        else if (body >= 8 && !memcmp(d, "OpusHead", 8)) want = 1;
        else bad = no(j, "Only Vorbis and Opus sound can be changed");
        memcpy(serial, pg + 14, 4);
        if (!bad) bad = ogg_put(j, pg, (size_t)n, 0);
    }
    while (!bad && have < want) {
        n = ogg_page(j->in, pg);
        if (n <= 0) { bad = no(j, "The file is damaged"); break; }
        if (memcmp(serial, pg + 14, 4) || (pg[5] & 2)) { bad = no(j, "It has more in it than sound"); break; }
        old_seq = le32(pg + 18);
        const uint8_t *d = pg + 27 + pg[26];
        for (int i = 0; i < pg[26]; i++) {
            if (have == want) { bad = no(j, "The file is laid out oddly"); break; }
            add(&pk[have], d, pg[27 + i]);
            d += pg[27 + i];
            if (pg[27 + i] < 255) have++;
        }
        if (pk[0].n > TAG_MAX) bad = no(j, "Its tag is too big");
    }
    if (!bad) {
        size_t skip = want == 2 ? 7 : 8, used = 0;
        if (pk[0].n < skip || memcmp(pk[0].d, want == 2 ? "\x03vorbis" : "OpusTags", skip)) bad = no(j, "Its tag is damaged");
        else {
            add(&nc, pk[0].d, skip);
            bad = comments_build(j, pk[0].d + skip, pk[0].n - skip, 1, &nc, &used);
            used += skip;
            if (want == 2) add(&nc, "\1", 1);
            else if (used < pk[0].n && (pk[0].d[used] & 1)) add(&nc, pk[0].d + used, pk[0].n - used);   /* Opus: marked as worth keeping */
        }
    }
    /* the header packets on new pages */
    Buf all = { 0 }, lace = { 0 };
    for (int k = 0; !bad && k < want; k++) {
        const Buf *b = k ? &pk[1] : &nc;
        size_t left = b->n;
        add(&all, b->d, b->n);
        for (;;) {
            uint8_t l = left >= 255 ? 255 : (uint8_t)left;
            add(&lace, &l, 1);
            if (l < 255) break;
            left -= 255;
        }
    }
    const uint8_t *d = all.d;
    for (size_t i = 0; !bad && i < lace.n; ) {
        size_t k = MIN(255, lace.n - i), body = 0;
        int ends = 0;
        memset(pg, 0, 27);
        memcpy(pg, "OggS", 4);
        pg[5] = type;
        memcpy(pg + 14, serial, 4);
        pg[26] = (uint8_t)k;
        memcpy(pg + 27, lace.d + i, k);
        for (size_t m = 0; m < k; m++) { body += lace.d[i + m]; if (lace.d[i + m] < 255) ends = 1; }
        if (!ends) memset(pg + 6, 0xff, 8);
        memcpy(pg + 27 + k, d, body);
        d += body;
        type = lace.d[i + k - 1] == 255;   /* the next page goes on with this packet */
        i += k;
        bad = ogg_put(j, pg, 27 + k + body, seq++);
    }
    /* the sound, its pages numbered on from there */
    uint32_t shift = seq - (old_seq + 1);
    double told = 0;
    while (!bad) {
        long at = ftell(j->in);
        n = ogg_page(j->in, pg);
        if (!n) break;
        if (n < 0) { bad = copy(j, at, j->size); break; }   /* something else at the end */
        if (pg[5] & 2) shift = 0, memcpy(serial, pg + 14, 4);   /* another song joined on: its numbers are its own */
        bad = !memcmp(serial, pg + 14, 4) && shift ? ogg_put(j, pg, (size_t)n, le32(pg + 18) + shift) : put(j, pg, (size_t)n);
        double done = (double)at / j->size;
        if (j->step && done - told > 0.02) j->step(told = done);
    }
    free(pg); free(pk[0].d); free(pk[1].d); free(nc.d); free(all.d); free(lace.d);
    return bad ? -1 : 0;
}

/* ---------- M4A, M4B ---------- */

typedef struct { uint32_t type; const uint8_t *d; size_t n; const uint8_t *whole; size_t nwhole; } Atom;
#define FCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static int atom_next(const uint8_t **p, const uint8_t *end, Atom *a)   /* 1 got one, 0 at the end, -1 nonsense */
{
    size_t left = (size_t)(end - *p);
    if (left <= 8) {   /* QuickTime ends some lists with a few zeros */
        size_t i = 0;
        while (i < left && !(*p)[i]) i++;
        if (i == left) return 0;
        if (left < 8) return -1;
    }
    uint32_t n = be32(*p);
    if (n < 8 || n > left) return -1;
    *a = (Atom){ be32(*p + 4), *p + 8, n - 8, *p, n };
    *p += n;
    return 1;
}

static size_t atom_open(Buf *b, uint32_t type) { size_t at = b->n; add_be32(b, 0); add_be32(b, type); return at; }
static void atom_close(Buf *b, size_t at) { set_be32(b->d + at, (uint32_t)(b->n - at)); }

static uint32_t mp4_key(int f)
{
    static const uint32_t k[] = { FCC(0xa9, 'n', 'a', 'm'), FCC(0xa9, 'A', 'R', 'T'), FCC(0xa9, 'a', 'l', 'b'), FCC('a', 'A', 'R', 'T'),
                                  FCC(0xa9, 'g', 'e', 'n'), FCC(0xa9, 'd', 'a', 'y'), FCC('t', 'r', 'k', 'n'), FCC('d', 'i', 's', 'k') };
    return k[f];
}

static void mp4_item(Buf *b, uint32_t key, uint32_t type, const void *d, size_t n)
{
    size_t at = atom_open(b, key), da = atom_open(b, FCC('d', 'a', 't', 'a'));
    add_be32(b, type);
    add_be32(b, 0);
    add(b, d, n);
    atom_close(b, da);
    atom_close(b, at);
}

static int mp4_ilst(Job *j, Buf *out, const Atom *old)
{
    size_t at = atom_open(out, FCC('i', 'l', 's', 't'));
    const TagEdit *e = j->e;
    const uint8_t *p = old ? old->d : NULL, *end = old ? old->d + old->n : NULL;
    Atom a;
    int r;
    while (p && (r = atom_next(&p, end, &a))) {
        int drop = e->art && a.type == FCC('c', 'o', 'v', 'r');
        if (r < 0) return no(j, "Its tag is damaged");
        for (int f = 0; f < TF_N; f++) if (e->v[f] && a.type == mp4_key(f)) drop = 1;
        if (e->v[TF_GENRE] && a.type == FCC('g', 'n', 'r', 'e')) drop = 1;
        if (!drop) add(out, a.whole, a.nwhole);
    }
    for (int f = 0; f < TF_N; f++) {
        const char *v = e->v[f];
        if (!v || !*v) continue;
        if (f == TF_TRACK || f == TF_DISC) {
            const char *sl = strchr(v, '/');
            int n = CLAMP(atoi(v), 0, 65535), of = sl ? CLAMP(atoi(sl + 1), 0, 65535) : 0;
            uint8_t d[8] = { 0, 0, n >> 8, n, of >> 8, of, 0, 0 };
            if (n || of) mp4_item(out, mp4_key(f), 0, d, f == TF_TRACK ? 8 : 6);
        } else mp4_item(out, mp4_key(f), 1, v, strlen(v));
    }
    if (e->art == 1) mp4_item(out, FCC('c', 'o', 'v', 'r'), is_jpeg(e->pic, e->npic) ? 13 : 14, e->pic, e->npic);
    atom_close(out, at);
    return 0;
}

static int mp4_meta(Job *j, Buf *out, const Atom *old)
{
    size_t at = atom_open(out, FCC('m', 'e', 't', 'a'));
    static const uint8_t hdlr[] = { 0, 0, 0, 33, 'h', 'd', 'l', 'r', 0, 0, 0, 0, 0, 0, 0, 0, 'm', 'd', 'i', 'r', 'a', 'p', 'p', 'l',
                                    0, 0, 0, 0, 0, 0, 0, 0, 0 };
    int had = 0, r;
    if (!old) { add_be32(out, 0); add(out, hdlr, sizeof hdlr); }
    else {
        const uint8_t *p = old->d, *end = old->d + old->n;
        Atom a;
        if (old->n < 8 || memcmp(p + 4, "hdlr", 4)) { if (old->n < 4) return no(j, "Its tag is damaged"); add(out, p, 4); p += 4; }
        while ((r = atom_next(&p, end, &a))) {
            if (r < 0) return no(j, "Its tag is damaged");
            if (a.type == FCC('i', 'l', 's', 't') && !had) { had = 1; if (mp4_ilst(j, out, &a)) return -1; }
            else if (a.type != FCC('f', 'r', 'e', 'e')) add(out, a.whole, a.nwhole);
        }
    }
    if (!had && mp4_ilst(j, out, NULL)) return -1;
    atom_close(out, at);
    return 0;
}

static int mp4_udta(Job *j, Buf *out, const Atom *old)
{
    size_t at = atom_open(out, FCC('u', 'd', 't', 'a'));
    const uint8_t *p = old ? old->d : NULL, *end = old ? old->d + old->n : NULL;
    Atom a;
    int had = 0, r;
    while (p && (r = atom_next(&p, end, &a))) {
        if (r < 0) return no(j, "Its tag is damaged");
        if (a.type == FCC('m', 'e', 't', 'a') && !had) { had = 1; if (mp4_meta(j, out, &a)) return -1; }
        else add(out, a.whole, a.nwhole);
    }
    if (!had && mp4_meta(j, out, NULL)) return -1;
    atom_close(out, at);
    return 0;
}

/* The index of where the sound is holds places in the file: those after the
 * part that changed size move along with it. */
static int mp4_shift(Job *j, uint8_t *d, size_t n, uint64_t after, int64_t by)
{
    const uint8_t *p = d, *end = d + n;
    Atom a;
    int r;
    while ((r = atom_next(&p, end, &a))) {
        if (r < 0) return no(j, "The file is damaged");
        uint8_t *q = d + (a.d - d);
        if (a.type == FCC('t', 'r', 'a', 'k') || a.type == FCC('m', 'd', 'i', 'a') || a.type == FCC('m', 'i', 'n', 'f') || a.type == FCC('s', 't', 'b', 'l')) {
            if (mp4_shift(j, q, a.n, after, by)) return -1;
        } else if (a.type == FCC('s', 't', 'c', 'o') || a.type == FCC('c', 'o', '6', '4')) {
            size_t w = a.type == FCC('s', 't', 'c', 'o') ? 4 : 8;
            if (a.n < 8 || be32(q + 4) > (a.n - 8) / w) return no(j, "The file is damaged");
            for (uint32_t i = 0, cnt = be32(q + 4); i < cnt; i++) {
                uint8_t *o = q + 8 + i * w;
                uint64_t v = w == 4 ? be32(o) : (uint64_t)be32(o) << 32 | be32(o + 4);
                if (v < after) continue;
                v = (uint64_t)((int64_t)v + by);
                if (w == 4) { if (v > 0xffffffffu) return no(j, "The file is too big to change"); set_be32(o, (uint32_t)v); }
                else { set_be32(o, (uint32_t)(v >> 32)); set_be32(o + 4, (uint32_t)v); }
            }
        }
    }
    return 0;
}

static int mp4_rewrite(Job *j)
{
    long moov = -1, nmoov = 0;
    for (long off = 0; off < j->size; ) {
        uint8_t h[16];
        if (read_at(j->in, off, h, 8)) break;
        uint64_t n = be32(h);
        uint32_t t = be32(h + 4);
        if (!off && t != FCC('f', 't', 'y', 'p')) return no(j, "It isn't really an M4A file");
        if (n == 1) { if (read_at(j->in, off + 8, h + 8, 8)) break; n = (uint64_t)be32(h + 8) << 32 | be32(h + 12); if (t == FCC('m', 'o', 'o', 'v')) return no(j, "The file is laid out oddly"); }
        if (n == 0) n = (uint64_t)(j->size - off);
        if (n < 8 || n > (uint64_t)(j->size - off)) { if (moov < 0) return no(j, "The file is damaged"); break; }
        if (t == FCC('m', 'o', 'o', 'f') || t == FCC('m', 'f', 'r', 'a')) return no(j, "This kind of M4A can't be changed");
        if (t == FCC('m', 'o', 'o', 'v') && moov < 0) { moov = off; nmoov = (long)n; }
        off += (long)n;
    }
    if (moov < 0 || nmoov > (long)TAG_MAX) return no(j, "The file is damaged");
    uint8_t *old = xmalloc((size_t)nmoov);
    Buf out = { 0 };
    int bad = read_at(j->in, moov, old, (size_t)nmoov) ? no(j, "Couldn't read the file") : 0, had = 0, r = 0;
    const uint8_t *p = old + 8, *end = old + nmoov;
    Atom a;
    size_t at = atom_open(&out, FCC('m', 'o', 'o', 'v'));
    while (!bad && (r = atom_next(&p, end, &a)) > 0) {
        if (a.type == FCC('m', 'v', 'e', 'x')) bad = no(j, "This kind of M4A can't be changed");
        else if (a.type == FCC('u', 'd', 't', 'a') && !had) { had = 1; bad = mp4_udta(j, &out, &a); }
        else add(&out, a.whole, a.nwhole);
    }
    if (!bad && r < 0) bad = no(j, "The file is damaged");
    if (!bad && !had) bad = mp4_udta(j, &out, NULL);
    if (!bad) {
        atom_close(&out, at);
        bad = mp4_shift(j, out.d + 8, out.n - 8, (uint64_t)(moov + nmoov), (int64_t)out.n - nmoov);
    }
    bad = bad || copy(j, 0, moov) || put(j, out.d, out.n) || copy(j, moov + nmoov, j->size);
    free(old);
    free(out.d);
    return bad ? -1 : 0;
}

/* ---------- reading them whole ---------- */

static void field_frame(const char *id, const uint8_t *p, size_t n, void *ud)
{
    static const char *const ids[TF_N][4] = {
        { "TIT2", "TT2" }, { "TPE1", "TP1" }, { "TALB", "TAL" }, { "TPE2", "TP2" }, { "TCON", "TCO" }, { "TDRC", "TYER", "TYE" }, { "TRCK", "TRK" }, { "TPOS", "TPA" },
    };
    TagFields *tf = ud;
    if (n < 2) return;
    for (int f = 0; f < TF_N; f++)
        for (int k = 0; k < 4 && ids[f][k]; k++) {
            if (strcmp(id, ids[f][k]) || tf->v[f][0]) continue;
            for (size_t i = 1; i < n; i += enc_strlen(p[0], p + i, n - i)) {
                char one[TF_CAP];
                id3_text(p[0], p + i, n - i, one, sizeof one);
                if (f == TF_GENRE && (one[0] == '(' || all_digits(one))) {   /* by number */
                    TagInfo ti = { 0 };
                    genre_set(&ti, one);
                    snprintf(one, sizeof one, "%s", ti.genre);
                }
                join(tf->v[f], one);
            }
            return;
        }
}

static void field_comments(const uint8_t *c, size_t n, TagFields *tf)
{
    TagFields got = { 0 };
    uint32_t vl = n >= 8 ? le32(c) : 0;
    if (n < 8 || vl > n - 8) return;
    uint32_t cnt = le32(c + 4 + vl);
    size_t p = 8 + vl;
    for (uint32_t k = 0; k < cnt && p + 4 <= n; k++) {
        uint32_t l = le32(c + p);
        if (l > n - p - 4) break;
        const char *kv = (const char *)c + p + 4;
        int f = vc_field(kv, l);
        if (f >= 0 && (multi(f) || !got.v[f][0])) {
            char one[TF_CAP];
            size_t kl = (size_t)((const char *)memchr(kv, '=', l) - kv) + 1;
            id3_text(3, (const uint8_t *)kv + kl, l - kl, one, sizeof one);
            join(got.v[f], one);
        }
        p += 4 + l;
    }
    for (int f = 0; f < TF_N; f++) if (!tf->v[f][0]) memcpy(tf->v[f], got.v[f], TF_CAP);
}

static void field_mp4(FILE *f, TagFields *tf)
{
    faam_demuxer *d = mp4_open(f);
    uint32_t n = 0;
    if (!d) return;
    faam_demuxer_get_num_metadata(d, &n);
    for (uint32_t i = 0; i < n; i++) {
        faam_metadata_entry e;
        memset(&e, 0, sizeof e);
        e.struct_size = sizeof e;
        if (faam_demuxer_get_metadata_entry(d, i, &e) != FAAM_OK || !e.data) continue;
        const uint8_t *b = e.data;
        if (e.key == FCC('g', 'n', 'r', 'e') && e.data_bytes >= 2 && !tf->v[TF_GENRE][0]) join(tf->v[TF_GENRE], id3_genre_name(be16(b) - 1));
        for (int k = 0; k < TF_N; k++) {
            char one[TF_CAP] = "";
            if (e.key != mp4_key(k)) continue;
            if (k == TF_TRACK || k == TF_DISC) {
                int of = e.data_bytes >= 6 ? be16(b + 4) : 0;
                if (e.data_bytes >= 4 && (be16(b + 2) || of)) snprintf(one, sizeof one, of ? "%d/%d" : "%d", be16(b + 2), of);
            } else mp4_text(&e, one, sizeof one);
            if (multi(k) || !tf->v[k][0]) join(tf->v[k], one);
        }
    }
    faam_demuxer_close(&d);
}

int tags_can_edit(const char *path)
{
    const char *e = ext_of(path);
    return path[0] == '/' && (!strcasecmp(e, "mp3") || !strcasecmp(e, "flac") || is_ogg_ext(e) || is_mp4_ext(e));
}

int tags_fields(const char *path, TagFields *tf)
{
    const char *ext = ext_of(path);
    memset(tf, 0, sizeof *tf);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Buf tag = { 0 };
    int ver = 0;
    long off = 0;
    if (!id3v2_load(f, &tag, &ver, &off)) { id3v2_frames(&tag, ver, field_frame, tf); free(tag.d); }
    else off = 0;
    if (!strcasecmp(ext, "flac")) {
        uint8_t h[4];
        for (off += 4; !read_at(f, off, h, 4); off += 4 + (long)be24(h + 1)) {
            if ((h[0] & 0x7f) == 4) {
                uint32_t n = be24(h + 1);
                uint8_t *c = xmalloc(n + 1);
                if (!read_at(f, off + 4, c, n)) field_comments(c, n, tf);
                free(c);
            }
            if (h[0] & 0x80) break;
        }
    } else if (is_ogg_ext(ext)) {
        size_t n = 0;
        uint8_t *c = ogg_packet2(f, &n);
        if (c && n > 8) { size_t s = c[0] == 3 ? 7 : 8; field_comments(c + s, n - s, tf); }
        free(c);
    } else if (is_mp4_ext(ext)) field_mp4(f, tf);
    fclose(f);
    if (!strcasecmp(ext, "mp3")) {   /* what only the short tag at the end has */
        TagInfo ti;
        tags_read(path, &ti);
        const char *const t[] = { ti.title, ti.artist, ti.album, ti.albumartist, ti.genre };
        const int num[] = { ti.year, ti.track, ti.disc };
        for (int k = 0; k < TF_N; k++) {
            if (tf->v[k][0]) continue;
            if (k <= TF_GENRE) snprintf(tf->v[k], TF_CAP, "%s", t[k]);
            else if (num[k - TF_YEAR]) snprintf(tf->v[k], TF_CAP, "%d", num[k - TF_YEAR]);
        }
    }
    return 0;
}

/* ---------- writing ---------- */

/* Reads the new copy back: what was asked for is there, what wasn't is as it
 * was, and it's as long as before. */
static int tags_check(const char *path, const char *tmp, const TagEdit *e)
{
    static TagFields a, b;   /* one change at a time */
    TagInfo ia, ib;
    char ln[sizeof TAG_TMP + 8];
    snprintf(ln, sizeof ln, "%s", tmp);
    if (tags_fields(path, &a) || tags_fields(ln, &b) || tags_read(path, &ia) || tags_read(ln, &ib)) return -1;
    for (int f = 0; f < TF_N; f++) {
        char want[TF_CAP];
        snprintf(want, sizeof want, "%s", e->v[f] ? e->v[f] : a.v[f]);
        if (e->v[f] && (f == TF_TRACK || f == TF_DISC)) { if (atoi(want) != atoi(b.v[f])) return -1; }
        else if (f == TF_GENRE && e->v[f] && (want[0] == '(' || all_digits(want))) continue;   /* a number: read back as its name */
        else if (strcmp(want, b.v[f])) { logmsg("tags: %s: field %d is \"%s\", not \"%s\"", path, f, b.v[f], want); return -1; }
    }
    double d = ia.dur - ib.dur;
    if (d > 0.5 || d < -0.5) { logmsg("tags: %s: %.2f s became %.2f s", path, ia.dur, ib.dur); return -1; }
    if (e->art && ib.has_art != (e->art == 1)) return -1;
    return ia.has_rg == ib.has_rg ? 0 : -1;
}

int tags_write(const char *path, const TagEdit *want, char *err, size_t cap, void (*step)(double))
{
    TagEdit e = *want;
    char clean[TF_N][TF_CAP], tmp[sizeof TAG_TMP + 8];
    struct stat st;
    struct statvfs vs;
    const char *ext = ext_of(path);
    err[0] = 0;
    for (int f = 0; f < TF_N; f++) {
        if (!e.v[f]) continue;
        snprintf(clean[f], TF_CAP, "%.*s", TF_CAP - 8, e.v[f]);
        for (char *s = clean[f]; *s; s++) if ((unsigned char)*s < 32) *s = ' ';
        int n = (int)strlen(clean[f]);
        if (strlen(e.v[f]) >= TF_CAP - 8) { while (n > 0 && ((unsigned char)clean[f][n - 1] & 0xC0) == 0x80) n--; if (n > 0) n--; clean[f][n] = 0; }
        str_trim(clean[f]);
        if (multi(f)) {   /* "A;  B;" becomes "A; B" */
            char all[TF_CAP] = "", one[TF_CAP];
            const char *p = clean[f];
            while (next_value(&p, f, one, sizeof one)) {
                size_t l = strlen(one);
                while (l && (one[l - 1] == ';' || one[l - 1] == ' ')) one[--l] = 0;
                join(all, one);
            }
            strcpy(clean[f], all);
        }
        e.v[f] = clean[f];
    }
    Job j = { .size = 0, .e = &e, .err = err, .cap = cap, .step = step };
    if (!tags_can_edit(path)) return no(&j, "Tags in this kind of file can't be changed");
    if (e.art == 1 && (e.npic < 16 || e.npic > 8u << 20)) return no(&j, "That picture is too big");
    if (stat(path, &st)) return no(&j, "The file is gone");
    j.size = (long)st.st_size;
    mkdir_p(DATA_DIR);
    if (!statvfs(DATA_DIR, &vs) && (double)vs.f_bavail * vs.f_frsize < (double)st.st_size + e.npic * 2.0 + (4 << 20))
        return no(&j, "Not enough room: a copy is made first");
    snprintf(tmp, sizeof tmp, TAG_TMP ".%s", ext);   /* the readers go by the name */
    if (!(j.in = fopen(path, "rb"))) return no(&j, "Couldn't read the file");
    if (!(j.out = fopen(tmp, "wb"))) { fclose(j.in); return no(&j, "Couldn't write the file"); }
    int bad = !strcasecmp(ext, "mp3") ? mp3_rewrite(&j) : !strcasecmp(ext, "flac") ? flac_rewrite(&j) : is_ogg_ext(ext) ? ogg_rewrite(&j) : mp4_rewrite(&j);
    fclose(j.in);
    if (fflush(j.out) || fsync(fileno(j.out))) bad = no(&j, "Couldn't write the file");
    if (fclose(j.out)) bad = no(&j, "Couldn't write the file");
    if (!bad && tags_check(path, tmp, &e)) bad = no(&j, "The new file didn't check out, so the old one stays");
    if (!bad) {
        /* as old as it was, so "Recently added" stays right, but the library
         * must see a change: the drive keeps times in steps of two seconds */
        struct timeval tv[2] = { { st.st_mtime + 2, 0 }, { st.st_mtime + 2, 0 } };
        chmod(tmp, st.st_mode & 0777);
        utimes(tmp, tv);
        if (rename(tmp, path)) bad = no(&j, "Couldn't replace the file");
        else utimes(path, tv);
    }
    if (bad) unlink(tmp);
    if (bad) logmsg("tags: %s: %s", path, err);
    return bad ? -1 : 0;
}

/* ---------- from the command line ---------- */

/* sleeve tag <file> [title=... artist=... album=... albumartist=... genre=...
 * year=... track=... disc=... cover=<picture>]: shows or changes its tags.
 * Nothing after the = removes it. */
int tags_main(int argc, char **argv)
{
    static const char *const names[TF_N] = { "title", "artist", "album", "albumartist", "genre", "year", "track", "disc" };
    TagFields tf;
    TagEdit e = { 0 };
    char err[120], *pic = NULL;
    int any = 0;
    for (int i = 3; i < argc; i++) {
        char *eq = strchr(argv[i], '=');
        int f = 0;
        if (!eq) return 2;
        *eq = 0;
        while (f < TF_N && strcmp(argv[i], names[f])) f++;
        if (f < TF_N) e.v[f] = eq + 1;
        else if (strcmp(argv[i], "cover")) { printf("no such field: %s\n", argv[i]); return 2; }
        else if (!eq[1]) e.art = 2;
        else if (read_file(eq + 1, &pic, &e.npic)) { printf("cannot read %s\n", eq + 1); return 1; }
        else { e.art = 1; e.pic = (uint8_t *)pic; }
        any = 1;
    }
    if (any && tags_write(argv[2], &e, err, sizeof err, NULL)) { printf("%s\n", err); return 1; }
    free(pic);
    if (tags_fields(argv[2], &tf)) { printf("cannot read %s\n", argv[2]); return 1; }
    for (int f = 0; f < TF_N; f++) printf("%s=%s\n", names[f], tf.v[f]);
    uint8_t *art = NULL; size_t n = 0;
    tags_art(argv[2], &art, &n);
    printf("cover=%zu\n", n);
    free(art);
    return 0;
}
