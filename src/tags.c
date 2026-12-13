/* Minimal tag readers: ID3v2.2-2.4 and ID3v1 for MP3, Vorbis comments and
 * PICTURE blocks for FLAC, Ogg Vorbis and Opus, and iTunes atoms for
 * M4A/M4B (through libfaam). Also fast durations from MP3 frame headers
 * (Xing/Info/VBRI or CBR estimate) and FLAC STREAMINFO. */
#include "common.h"
#include "library.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <faam.h>

typedef struct { uint8_t *d; size_t n; } Buf;

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t be24(const uint8_t *p) { return (uint32_t)p[0] << 16 | p[1] << 8 | p[2]; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }
static uint32_t syncsafe(const uint8_t *p) { return (p[0] & 0x7f) << 21 | (p[1] & 0x7f) << 14 | (p[2] & 0x7f) << 7 | (p[3] & 0x7f); }

static int read_at(FILE *f, long off, void *dst, size_t n)
{
    if (fseek(f, off, SEEK_SET)) return -1;
    return fread(dst, 1, n, f) == n ? 0 : -1;
}

/* ---------- text decoding to UTF-8 ---------- */

static size_t put_utf8(char *o, size_t cap, size_t at, uint32_t c)
{
    char tmp[4];
    size_t k;
    if (c < 0x80) { tmp[0] = (char)c; k = 1; }
    else if (c < 0x800) { tmp[0] = 0xC0 | c >> 6; tmp[1] = 0x80 | (c & 63); k = 2; }
    else if (c < 0x10000) { tmp[0] = 0xE0 | c >> 12; tmp[1] = 0x80 | (c >> 6 & 63); tmp[2] = 0x80 | (c & 63); k = 3; }
    else { tmp[0] = 0xF0 | c >> 18; tmp[1] = 0x80 | (c >> 12 & 63); tmp[2] = 0x80 | (c >> 6 & 63); tmp[3] = 0x80 | (c & 63); k = 4; }
    if (at + k >= cap) return at;
    memcpy(o + at, tmp, k);
    return at + k;
}

/* Decodes an ID3 text payload; stops at the first terminator (first value only).
 * Lines are flattened unless keep_lines (lyrics). */
static void id3_text_ex(int enc, const uint8_t *p, size_t n, char *out, size_t cap, int keep_lines)
{
    size_t o = 0;
    if (enc == 0) {
        for (size_t i = 0; i < n && p[i]; i++) o = put_utf8(out, cap, o, p[i]);
    } else if (enc == 3) {
        for (size_t i = 0; i < n && p[i] && o + 1 < cap; i++) out[o++] = (char)p[i];
    } else {
        int be = enc == 2;
        size_t i = 0;
        if (enc == 1 && n >= 2) {
            if (p[0] == 0xFE && p[1] == 0xFF) { be = 1; i = 2; }
            else if (p[0] == 0xFF && p[1] == 0xFE) { be = 0; i = 2; }
        }
        for (; i + 1 < n; i += 2) {
            uint32_t c = be ? (p[i] << 8 | p[i + 1]) : (p[i + 1] << 8 | p[i]);
            if (!c) break;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {
                uint32_t c2 = be ? (p[i + 2] << 8 | p[i + 3]) : (p[i + 3] << 8 | p[i + 2]);
                c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
                i += 2;
            }
            o = put_utf8(out, cap, o, c);
        }
    }
    out[o] = 0;
    if (keep_lines) return;
    str_trim(out);
    /* tabs and newlines would break the cache file */
    for (char *s = out; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
}
static void id3_text(int enc, const uint8_t *p, size_t n, char *out, size_t cap) { id3_text_ex(enc, p, n, out, cap, 0); }

/* tags_lyrics() points this at its result while it reads the tags */
static __thread char **lyr_out;   /* the tag editor reads in the background */
static void lyr_set(const char *s, size_t n)
{
    if (!lyr_out || *lyr_out || !n) return;
    *lyr_out = xmalloc(n + 1);
    memcpy(*lyr_out, s, n);
    (*lyr_out)[n] = 0;
}

static int first_int(const char *s) { return atoi(s); }

/* Length of an encoded, terminated string at p (including terminator). */
static size_t enc_strlen(int enc, const uint8_t *p, size_t n)
{
    if (enc == 1 || enc == 2) {
        for (size_t i = 0; i + 1 < n; i += 2) if (!p[i] && !p[i + 1]) return i + 2;
        return n;
    }
    for (size_t i = 0; i < n; i++) if (!p[i]) return i + 1;
    return n;
}

/* ---------- genres ---------- */

/* ID3v1 genres: 0..79 from the spec, then Winamp's additions */
static const char *const id3_genres[] = {
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal",
    "New Age", "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial",
    "Alternative", "Ska", "Death Metal", "Pranks", "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk",
    "Fusion", "Trance", "Classical", "Instrumental", "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise",
    "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop", "Instrumental Rock", "Ethnic", "Gothic",
    "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream", "Southern Rock", "Comedy", "Cult", "Gangsta",
    "Top 40", "Christian Rap", "Pop/Funk", "Jungle", "Native American", "Cabaret", "New Wave", "Psychedelic", "Rave", "Showtunes",
    "Trailer", "Lo-Fi", "Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock",
    /* Winamp */
    "Folk", "Folk-Rock", "National Folk", "Swing", "Fast Fusion", "Bebop", "Latin", "Revival", "Celtic", "Bluegrass",
    "Avantgarde", "Gothic Rock", "Progressive Rock", "Psychedelic Rock", "Symphonic Rock", "Slow Rock", "Big Band", "Chorus", "Easy Listening", "Acoustic",
    "Humour", "Speech", "Chanson", "Opera", "Chamber Music", "Sonata", "Symphony", "Booty Bass", "Primus", "Porn Groove",
    "Satire", "Slow Jam", "Club", "Tango", "Samba", "Folklore", "Ballad", "Power Ballad", "Rhythmic Soul", "Freestyle",
    "Duet", "Punk Rock", "Drum Solo", "A Cappella", "Euro-House", "Dance Hall", "Goa", "Drum & Bass", "Club-House", "Hardcore",
    "Terror", "Indie", "Britpop", "Afro-Punk", "Polsk Punk", "Beat", "Christian Gangsta Rap", "Heavy Metal", "Black Metal", "Crossover",
    "Contemporary Christian", "Christian Rock", "Merengue", "Salsa", "Thrash Metal", "Anime", "J-Pop", "Synthpop", "Abstract", "Art Rock",
    "Baroque", "Bhangra", "Big Beat", "Breakbeat", "Chillout", "Downtempo", "Dub", "EBM", "Eclectic", "Electro",
    "Electroclash", "Emo", "Experimental", "Garage", "Global", "IDM", "Illbient", "Industro-Goth", "Jam Band", "Krautrock",
    "Leftfield", "Lounge", "Math Rock", "New Romantic", "Nu-Breakz", "Post-Punk", "Post-Rock", "Psytrance", "Shoegaze", "Space Rock",
    "Trop Rock", "World Music", "Neoclassical", "Audiobook", "Audio Theatre", "Neue Deutsche Welle", "Podcast", "Indie Rock", "G-Funk", "Dubstep",
    "Garage Rock", "Psybient",
};

static const char *id3_genre_name(int n)
{
    return n >= 0 && n < (int)ARRAY_LEN(id3_genres) ? id3_genres[n] : "";
}

static int all_digits(const char *s)
{
    if (!*s) return 0;
    for (; *s; s++) if (*s < '0' || *s > '9') return 0;
    return 1;
}

/* Stores a genre value in ti->genre unless one is there: keeps the first of
 * several ('/' or ';' between them), turns ID3 numbers ("13", "(13)",
 * "(13)Pop") into names, and drops the "(n)" in front of a name. */
static void genre_set(TagInfo *ti, const char *raw)
{
    if (ti->genre[0]) return;
    char v[256];
    snprintf(v, sizeof v, "%s", raw);
    for (char *s = v; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
    str_trim(v);
    char *s = v;
    const char *mapped = NULL;
    /* ID3v2.3: "(n)" references, maybe several, maybe followed by a refinement */
    while (s[0] == '(' && s[1] != '(') {
        char *close = strchr(s, ')');
        if (!close) break;
        *close = 0;
        if (!mapped) {
            if (all_digits(s + 1)) mapped = id3_genre_name(atoi(s + 1));
            else if (!strcmp(s + 1, "RX")) mapped = "Remix";
            else if (!strcmp(s + 1, "CR")) mapped = "Cover";
        }
        s = close + 1;
    }
    if (s[0] == '(' && s[1] == '(') s++;   /* "((" escapes a literal "(" */
    s[strcspn(s, "/;")] = 0;
    str_trim(s);
    if (all_digits(s)) s = (char *)id3_genre_name(atoi(s));
    if (!*s && mapped) s = (char *)mapped;
    snprintf(ti->genre, sizeof ti->genre, "%s", s);
}

/* ---------- ID3v2 ---------- */

static size_t unsync(uint8_t *d, size_t n)   /* undoes it, in place */
{
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        d[o++] = d[i];
        if (d[i] == 0xFF && i + 1 < n && d[i + 1] == 0) i++;
    }
    return o;
}

/* Reads the whole tag into memory (undoing v2.3 unsynchronisation). */
static int id3v2_load(FILE *f, Buf *tag, int *ver, long *end)
{
    uint8_t h[10];
    if (read_at(f, 0, h, 10) || memcmp(h, "ID3", 3)) return -1;
    *ver = h[3];
    uint32_t size = syncsafe(h + 6);
    *end = 10 + size + ((h[5] & 0x10) ? 10 : 0);
    if (size > 64u << 20) return -1;
    tag->d = xmalloc(size + 1);
    tag->n = fread(tag->d, 1, size, f);
    if ((h[5] & 0x80) && *ver < 4) {
        tag->n = unsync(tag->d, tag->n);
    }
    size_t start = 0;
    if (h[5] & 0x40) { /* extended header */
        if (tag->n < 4) return 0;
        start = *ver >= 4 ? syncsafe(tag->d) : be32(tag->d) + 4;
        if (start > tag->n) start = tag->n;
        memmove(tag->d, tag->d + start, tag->n - start);
        tag->n -= start;
    }
    return 0;
}

/* ReplayGain from any tag format: "REPLAYGAIN_TRACK_GAIN" = "-6.48 dB" and
 * friends, and Opus's R128_*_GAIN (Q7.8 dB against -23 LUFS; ReplayGain
 * aims at -18, hence the +5). */
static void rg_kv(TagInfo *ti, const char *k, const char *v)
{
    if (!strncasecmp(k, "REPLAYGAIN_", 11)) {
        k += 11;
        float f = (float)atof(v);
        if (!strcasecmp(k, "TRACK_GAIN")) { ti->rg_track = f; ti->has_rg |= 1; }
        else if (!strcasecmp(k, "ALBUM_GAIN")) { ti->rg_album = f; ti->has_rg |= 2; }
        else if (!strcasecmp(k, "TRACK_PEAK")) ti->rg_tpeak = f;
        else if (!strcasecmp(k, "ALBUM_PEAK")) ti->rg_apeak = f;
    } else if (!strcasecmp(k, "R128_TRACK_GAIN")) { ti->rg_track = atoi(v) / 256.0f + 5; ti->has_rg |= 1; }
    else if (!strcasecmp(k, "R128_ALBUM_GAIN")) { ti->rg_album = atoi(v) / 256.0f + 5; ti->has_rg |= 2; }
}

typedef void (*FrameFn)(const char *id, const uint8_t *p, size_t n, void *ud);

static int frame_at(const Buf *tag, size_t i)   /* could a 2.4 frame, the padding or the end be here? */
{
    if (i == tag->n) return 1;
    if (i + 10 > tag->n) return i < tag->n && !tag->d[i];
    if (!tag->d[i]) return 1;
    for (int k = 0; k < 4; k++) {
        uint8_t c = tag->d[i + k];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return 0;
    }
    return 1;
}

/* A frame's size. Old versions of iTunes wrote 2.4 sizes the 2.3 way. */
static uint32_t frame_size(const Buf *tag, size_t i, int ver)
{
    const uint8_t *h = tag->d + i;
    if (ver == 2) return be24(h + 3);
    uint32_t plain = be32(h + 4), safe = syncsafe(h + 4);
    if (ver < 4) return plain;
    if (plain != safe && plain <= tag->n && ((plain & 0x80808080) || !frame_at(tag, i + 10 + safe)) && frame_at(tag, i + 10 + plain)) return plain;
    return safe;
}

static void id3v2_frames(Buf *tag, int ver, FrameFn fn, void *ud)
{
    size_t i = 0, idl = ver == 2 ? 3 : 4, hl = ver == 2 ? 6 : 10;
    while (i + hl <= tag->n) {
        const uint8_t *h = tag->d + i;
        if (!h[0]) break; /* padding */
        uint32_t sz = frame_size(tag, i, ver), n = sz, skip = 0;
        if (sz == 0 || i + hl + sz > tag->n) break;
        char id[5] = { 0 };
        memcpy(id, h, idl);
        if (ver >= 4 && (h[9] & 2)) {
            n = (uint32_t)unsync(tag->d + i + hl, sz);
            tag->d[i + 9] &= (uint8_t)~2;   /* done; the next walk must not do it again */
            memset(tag->d + i + hl + n, 0, sz - n);
        }
        if (ver >= 4 && (h[9] & 1)) skip = MIN(4, n);   /* the length once more */
        fn(id, h + hl + skip, n - skip, ud);
        i += hl + sz;
    }
}

static void tag_frame(const char *id, const uint8_t *p, size_t n, void *ud)
{
    TagInfo *ti = ud;
    if (id[0] == 'T' && n > 1) {
        char v[256];
        id3_text(p[0], p + 1, n - 1, v, sizeof v);
        if (!strcmp(id, "TIT2") || !strcmp(id, "TT2")) snprintf(ti->title, sizeof ti->title, "%s", v);
        else if (!strcmp(id, "TPE1") || !strcmp(id, "TP1")) snprintf(ti->artist, sizeof ti->artist, "%s", v);
        else if (!strcmp(id, "TALB") || !strcmp(id, "TAL")) snprintf(ti->album, sizeof ti->album, "%s", v);
        else if (!strcmp(id, "TPE2") || !strcmp(id, "TP2")) snprintf(ti->albumartist, sizeof ti->albumartist, "%s", v);
        else if (!strcmp(id, "TRCK") || !strcmp(id, "TRK")) ti->track = first_int(v);
        else if (!strcmp(id, "TPOS") || !strcmp(id, "TPA")) ti->disc = first_int(v);
        else if (!strcmp(id, "TCON") || !strcmp(id, "TCO")) genre_set(ti, v);
        else if (!strcmp(id, "TYER") || !strcmp(id, "TYE") || !strcmp(id, "TDRC") || !strcmp(id, "TDOR")) {
            if (!ti->year) ti->year = first_int(v);
        } else if (!strcmp(id, "TXXX") || !strcmp(id, "TXX")) {
            char val[64];
            size_t dl = enc_strlen(p[0], p + 1, n - 1);
            if (1 + dl < n) {
                id3_text(p[0], p + 1 + dl, n - 1 - dl, val, sizeof val);
                rg_kv(ti, v, val);
            }
        }
    } else if ((!strcmp(id, "USLT") || !strcmp(id, "ULT")) && lyr_out && n > 5) {
        int enc = p[0];
        size_t dl = enc_strlen(enc, p + 4, n - 4);   /* after language, skip the description */
        if (4 + dl < n) {
            size_t cap = (n - 4 - dl) * 3 + 4;
            char *out = xmalloc(cap);
            id3_text_ex(enc, p + 4 + dl, n - 4 - dl, out, cap, 1);
            lyr_set(out, strlen(out));
            free(out);
        }
    } else if (!strcmp(id, "APIC") || !strcmp(id, "PIC")) {
        ti->has_art = 1;
    }
}

typedef struct { const uint8_t *best; size_t n; int type; } ArtPick;

static void art_frame(const char *id, const uint8_t *p, size_t n, void *ud)
{
    ArtPick *a = ud;
    size_t i;
    int type;
    if (!strcmp(id, "APIC")) {
        if (n < 4) return;
        int enc = p[0];
        i = 1;
        while (i < n && p[i]) i++; /* mime */
        i++;
        if (i >= n) return;
        type = p[i++];
        i += enc_strlen(enc, p + i, n - i);
    } else if (!strcmp(id, "PIC")) {
        if (n < 6) return;
        int enc = p[0];
        type = p[4];
        i = 5;
        i += enc_strlen(enc, p + i, n - i);
    } else return;
    if (i >= n) return;
    /* prefer the front cover (3), then whatever came first */
    if (!a->best || (type == 3 && a->type != 3)) { a->best = p + i; a->n = n - i; a->type = type; }
}

/* ---------- MP3 duration ---------- */

static const int br_v1l3[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
static const int br_v2l3[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };
static const int sr_v1[4] = { 44100, 48000, 32000, 0 };

static double mp3_duration(FILE *f, long start, long file_size)
{
    uint8_t buf[4096];
    for (long off = start; off < start + 65536; off += sizeof buf - 4) {
        if (fseek(f, off, SEEK_SET)) return 0;
        size_t n = fread(buf, 1, sizeof buf, f);
        if (n < 4) return 0;
        for (size_t i = 0; i + 4 <= n; i++) {
            if (buf[i] != 0xFF || (buf[i + 1] & 0xE0) != 0xE0) continue;
            int vbits = (buf[i + 1] >> 3) & 3, layer = (buf[i + 1] >> 1) & 3;
            int bri = buf[i + 2] >> 4, sri = (buf[i + 2] >> 2) & 3, mode = buf[i + 3] >> 6;
            if (vbits == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) continue; /* Layer III only */
            int v1 = vbits == 3;
            int sr = sr_v1[sri] >> (v1 ? 0 : vbits == 2 ? 1 : 2);
            int kbps = v1 ? br_v1l3[bri] : br_v2l3[bri];
            int spf = v1 ? 1152 : 576;
            long frame = off + (long)i;
            uint8_t x[160];
            if (read_at(f, frame, x, sizeof x) == 0) {
                int side = v1 ? (mode == 3 ? 17 : 32) : (mode == 3 ? 9 : 17);
                const uint8_t *xing = x + 4 + side;
                if (!memcmp(xing, "Xing", 4) || !memcmp(xing, "Info", 4)) {
                    if (be32(xing + 4) & 1) return (double)be32(xing + 8) * spf / sr;
                }
                if (!memcmp(x + 36, "VBRI", 4)) return (double)be32(x + 36 + 14) * spf / sr;
            }
            long audio = file_size - frame;
            return kbps ? audio * 8.0 / (kbps * 1000.0) : 0;
        }
    }
    return 0;
}

static void picture_pick(const uint8_t *c, uint32_t len, uint8_t **art, size_t *artlen, int *best_type);

/* ---------- FLAC ---------- */

typedef struct { TagInfo *ti; uint8_t **art; size_t *artlen; } FlacCtx;

static void vorbis_comment(TagInfo *ti, const char *kv, size_t n)
{
    const char *eq = memchr(kv, '=', n);
    if (!eq) return;
    size_t kl = eq - kv, vl = n - kl - 1;
    if ((kl == 6 && !strncasecmp(kv, "LYRICS", 6)) || (kl == 14 && !strncasecmp(kv, "UNSYNCEDLYRICS", 14))) {
        lyr_set(eq + 1, vl);
        return;
    }
    char v[256];
    if (vl >= sizeof v) vl = sizeof v - 1;
    memcpy(v, eq + 1, vl);
    v[vl] = 0;
    for (char *s = v; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
    str_trim(v);
#define K(name) (kl == strlen(name) && !strncasecmp(kv, name, kl))
    if (K("TITLE") && !ti->title[0]) snprintf(ti->title, sizeof ti->title, "%s", v);
    else if (K("ARTIST") && !ti->artist[0]) snprintf(ti->artist, sizeof ti->artist, "%s", v);
    else if (K("ALBUM") && !ti->album[0]) snprintf(ti->album, sizeof ti->album, "%s", v);
    else if ((K("ALBUMARTIST") || K("ALBUM ARTIST")) && !ti->albumartist[0]) snprintf(ti->albumartist, sizeof ti->albumartist, "%s", v);
    else if (K("TRACKNUMBER")) ti->track = atoi(v);
    else if (K("DISCNUMBER")) ti->disc = atoi(v);
    else if ((K("DATE") || K("YEAR")) && !ti->year) ti->year = atoi(v);
    else if (K("GENRE")) genre_set(ti, v);
    else if (kl < 32 && (!strncasecmp(kv, "REPLAYGAIN_", 11) || !strncasecmp(kv, "R128_", 5))) {
        char k[32];
        memcpy(k, kv, kl); k[kl] = 0;
        rg_kv(ti, k, v);
    }
#undef K
}

static int flac_read(FILE *f, long start, TagInfo *ti, uint8_t **art, size_t *artlen)
{
    uint8_t h[4];
    if (read_at(f, start, h, 4) || memcmp(h, "fLaC", 4)) return -1;
    long off = start + 4;
    int best_type = -1;
    for (;;) {
        uint8_t bh[4];
        if (read_at(f, off, bh, 4)) break;
        int last = bh[0] & 0x80, type = bh[0] & 0x7f;
        uint32_t len = be24(bh + 1);
        off += 4;
        if (type == 0 && ti && len >= 18) {
            uint8_t s[18];
            if (!read_at(f, off, s, 18)) {
                uint32_t sr = (uint32_t)s[10] << 12 | s[11] << 4 | s[12] >> 4;
                uint64_t total = ((uint64_t)(s[13] & 0x0F) << 32) | be32(s + 14);
                if (sr) ti->dur = (double)total / sr;
            }
        } else if (type == 4 && ti && len < (16u << 20)) {
            uint8_t *c = xmalloc(len);
            if (!read_at(f, off, c, len) && len >= 8) {
                uint32_t vl = le32(c), p = 4 + vl;
                if (p + 4 <= len) {
                    uint32_t cnt = le32(c + p);
                    p += 4;
                    for (uint32_t k = 0; k < cnt && p + 4 <= len; k++) {
                        uint32_t l = le32(c + p);
                        p += 4;
                        if (p + l > len) break;
                        vorbis_comment(ti, (char *)c + p, l);
                        p += l;
                    }
                }
            }
            free(c);
        } else if (type == 6) {
            if (ti) ti->has_art = 1;
            if (art && len < (32u << 20)) {
                uint8_t *c = xmalloc(len);
                if (!read_at(f, off, c, len)) picture_pick(c, len, art, artlen, &best_type);
                free(c);
            }
        }
        off += len;
        if (last) break;
    }
    return 0;
}

/* ---------- FLAC-style PICTURE (FLAC block 6, Ogg METADATA_BLOCK_PICTURE) ---------- */

static void picture_pick(const uint8_t *c, uint32_t len, uint8_t **art, size_t *artlen, int *best_type)
{
    if (len < 32) return;
    uint32_t ptype = be32(c), p = 4;
    p += 4 + be32(c + p);                       /* mime */
    if (p + 4 > len) return;
    p += 4 + be32(c + p);                       /* description */
    p += 16;
    if (p + 4 > len) return;
    uint32_t dl = be32(c + p);
    p += 4;
    if (p + dl > len || dl > len) return;
    if (*best_type < 0 || (ptype == 3 && *best_type != 3)) {
        free(*art);
        *art = xmalloc(dl);
        memcpy(*art, c + p, dl);
        *artlen = dl;
        *best_type = (int)ptype;
    }
}

static size_t b64_decode(const char *in, size_t n, uint8_t *out)
{
    static int8_t t[256];
    if (!t['B']) {
        memset(t, -1, sizeof t);
        const char *a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; i++) t[(uint8_t)a[i]] = (int8_t)i;
    }
    uint32_t acc = 0; int bits = 0; size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        int v = t[(uint8_t)in[i]];
        if (v < 0) continue;
        acc = acc << 6 | (uint32_t)v; bits += 6;
        if (bits >= 8) { bits -= 8; out[o++] = (uint8_t)(acc >> bits); }
    }
    return o;
}

/* ---------- Ogg (Vorbis, Opus) ---------- */

/* The comment header is the second packet of the first logical stream. */
static uint8_t *ogg_packet2(FILE *f, size_t *len)
{
    Buf pk = { 0 };
    size_t cap = 0;
    int packet = 0;
    long off = 0;
    for (int pages = 0; pages < 4096; pages++) {
        uint8_t h[27], lace[255];
        if (read_at(f, off, h, 27) || memcmp(h, "OggS", 4)) break;
        int nseg = h[26];
        if (read_at(f, off + 27, lace, nseg)) break;
        long data = off + 27 + nseg;
        for (int i = 0; i < nseg; i++) {
            if (packet == 1 && lace[i]) {
                if (pk.n + lace[i] > cap) { cap = (pk.n + lace[i]) * 2; pk.d = realloc(pk.d, cap); }
                if (read_at(f, data, pk.d + pk.n, lace[i])) goto out;
                pk.n += lace[i];
                if (pk.n > (24u << 20)) goto out;
            }
            data += lace[i];
            if (lace[i] < 255) {
                if (packet == 1) { *len = pk.n; return pk.d; }
                packet++;
            }
        }
        off = data;
    }
out:
    free(pk.d);
    return NULL;
}

static void ogg_read(FILE *f, TagInfo *ti, uint8_t **art, size_t *artlen)
{
    size_t n = 0;
    uint8_t *c = ogg_packet2(f, &n);
    if (!c) return;
    size_t p;
    if (n >= 7 && !memcmp(c, "\x03vorbis", 7)) p = 7;
    else if (n >= 8 && !memcmp(c, "OpusTags", 8)) p = 8;
    else { free(c); return; }
    int best = -1;
    if (p + 4 <= n) {
        p += 4 + le32(c + p);   /* vendor */
        if (p + 4 <= n) {
            uint32_t cnt = le32(c + p);
            p += 4;
            for (uint32_t k = 0; k < cnt && p + 4 <= n; k++) {
                uint32_t l = le32(c + p);
                p += 4;
                if (p + l > n) break;
                const char *kv = (char *)c + p;
                static const char pic[] = "METADATA_BLOCK_PICTURE=";
                if (l > sizeof pic - 1 && !strncasecmp(kv, pic, sizeof pic - 1)) {
                    if (ti) ti->has_art = 1;
                    if (art) {
                        uint8_t *raw = xmalloc(l);
                        size_t rn = b64_decode(kv + sizeof pic - 1, l - (sizeof pic - 1), raw);
                        picture_pick(raw, (uint32_t)rn, art, artlen, &best);
                        free(raw);
                    }
                } else if (ti) {
                    vorbis_comment(ti, kv, l);
                }
                p += l;
            }
        }
    }
    free(c);
}

/* ---------- MP4 / M4A / M4B (libfaam) ---------- */

static int32_t mp4_rd(void *u, void *buf, uint32_t n)
{
    size_t got = fread(buf, 1, n, (FILE *)u);
    return ferror((FILE *)u) ? -1 : (int32_t)got;
}
static bool mp4_seek(void *u, uint64_t off) { return fseeko((FILE *)u, (off_t)off, SEEK_SET) == 0; }

static faam_demuxer *mp4_open(FILE *f)
{
    faam_io io;
    if (faam_io_init(&io, sizeof io) != FAAM_OK) return NULL;
    io.user_data = f;
    io.read = mp4_rd;
    io.seek = mp4_seek;
    faam_demuxer *d = NULL;
    if (faam_demuxer_open(NULL, &io, &d) != FAAM_OK) return NULL;
    return d;
}

static void mp4_text(const faam_metadata_entry *e, char *out, size_t cap)
{
    size_t n = e->data_bytes < cap - 1 ? e->data_bytes : cap - 1;
    memcpy(out, e->data, n);
    out[n] = 0;
    for (char *s = out; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
    str_trim(out);
}

static void mp4_read(FILE *f, TagInfo *ti, uint8_t **art, size_t *artlen)
{
    faam_demuxer *d = mp4_open(f);
    if (!d) return;
    uint32_t n = 0;
    faam_demuxer_get_num_metadata(d, &n);
    int best_png = 1;
    for (uint32_t i = 0; i < n; i++) {
        faam_metadata_entry e;
        memset(&e, 0, sizeof e);
        e.struct_size = sizeof e;
        if (faam_demuxer_get_metadata_entry(d, i, &e) != FAAM_OK || !e.data) continue;
        const uint8_t *b = e.data;
        if (e.key == FAAM_FOURCC('c', 'o', 'v', 'r')) {
            if (ti) ti->has_art = 1;
            /* first JPEG wins over PNG: JPEG decodes faster on the Kindle */
            if (art && (!*art || (best_png && e.data_type == 13))) {
                free(*art);
                *art = xmalloc(e.data_bytes);
                memcpy(*art, b, e.data_bytes);
                *artlen = e.data_bytes;
                best_png = e.data_type != 13;
            }
            continue;
        }
        if (!ti) continue;
        if (e.key == FAAM_FOURCC('-', '-', '-', '-') && e.name) {
            char v[64];
            mp4_text(&e, v, sizeof v);
            rg_kv(ti, e.name, v);
            continue;
        }
        if (e.key == FAAM_FOURCC(0xa9, 'l', 'y', 'r')) { lyr_set(e.data, e.data_bytes); continue; }
        switch (e.key) {
        case FAAM_FOURCC(0xa9, 'n', 'a', 'm'): if (!ti->title[0]) mp4_text(&e, ti->title, sizeof ti->title); break;
        case FAAM_FOURCC(0xa9, 'A', 'R', 'T'): if (!ti->artist[0]) mp4_text(&e, ti->artist, sizeof ti->artist); break;
        case FAAM_FOURCC(0xa9, 'a', 'l', 'b'): if (!ti->album[0]) mp4_text(&e, ti->album, sizeof ti->album); break;
        case FAAM_FOURCC('a', 'A', 'R', 'T'): if (!ti->albumartist[0]) mp4_text(&e, ti->albumartist, sizeof ti->albumartist); break;
        case FAAM_FOURCC(0xa9, 'd', 'a', 'y'): { char y[16]; mp4_text(&e, y, sizeof y); if (!ti->year) ti->year = atoi(y); break; }
        case FAAM_FOURCC(0xa9, 'g', 'e', 'n'): { char g[256]; mp4_text(&e, g, sizeof g); genre_set(ti, g); break; }
        case FAAM_FOURCC('g', 'n', 'r', 'e'): if (e.data_bytes >= 2) genre_set(ti, id3_genre_name((b[0] << 8 | b[1]) - 1)); break;
        case FAAM_FOURCC('t', 'r', 'k', 'n'): if (e.data_bytes >= 4) ti->track = b[2] << 8 | b[3]; break;
        case FAAM_FOURCC('d', 'i', 's', 'k'): if (e.data_bytes >= 4) ti->disc = b[2] << 8 | b[3]; break;
        }
    }
    if (ti) {   /* duration from the first audio track */
        uint32_t held = 0;
        faam_demuxer_get_num_tracks(d, &held, NULL);
        for (uint32_t i = 0; i < held; i++) {
            faam_track_info t;
            memset(&t, 0, sizeof t);
            t.struct_size = sizeof t;
            if (faam_demuxer_get_track_info(d, i, &t) == FAAM_OK && t.track_type == FAAM_TRACK_AUDIO && t.timescale) {
                ti->dur = (double)t.total_duration / t.timescale;
                break;
            }
        }
    }
    faam_demuxer_close(&d);
}

static int is_mp4_ext(const char *e) { return !strcasecmp(e, "m4a") || !strcasecmp(e, "m4b") || !strcasecmp(e, "mp4"); }
static int is_ogg_ext(const char *e) { return !strcasecmp(e, "ogg") || !strcasecmp(e, "oga") || !strcasecmp(e, "opus"); }

/* ---------- public ---------- */

static const char *ext_of(const char *path)
{
    const char *d = strrchr(path, '.');
    return d ? d + 1 : "";
}

int tags_read(const char *path, TagInfo *ti)
{
    memset(ti, 0, sizeof *ti);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long audio_start = 0;
    Buf tag = { 0 };
    int ver = 0;
    if (id3v2_load(f, &tag, &ver, &audio_start) == 0) {
        id3v2_frames(&tag, ver, tag_frame, ti);
        free(tag.d);
    } else {
        audio_start = 0;
    }
    const char *ext = ext_of(path);
    if (!strcasecmp(ext, "flac")) {
        flac_read(f, audio_start, ti, NULL, NULL);
    } else if (!strcasecmp(ext, "mp3")) {
        long end = size;
        uint8_t v1[128];
        if (size > 128 && read_at(f, size - 128, v1, 128) == 0 && !memcmp(v1, "TAG", 3)) {
            end -= 128;
            if (!ti->title[0]) id3_text(0, v1 + 3, 30, ti->title, sizeof ti->title);
            if (!ti->artist[0]) id3_text(0, v1 + 33, 30, ti->artist, sizeof ti->artist);
            if (!ti->album[0]) id3_text(0, v1 + 63, 30, ti->album, sizeof ti->album);
            if (!ti->year) { char y[5] = { 0 }; memcpy(y, v1 + 93, 4); ti->year = atoi(y); }
            if (!ti->track && v1[125] == 0 && v1[126]) ti->track = v1[126];
            if (!ti->genre[0]) genre_set(ti, id3_genre_name(v1[127]));
        }
        ti->dur = mp3_duration(f, audio_start, end);
    } else if (is_ogg_ext(ext)) {
        ogg_read(f, ti, NULL, NULL);
    } else if (is_mp4_ext(ext)) {
        mp4_read(f, ti, NULL, NULL);
    }
    fclose(f);
    return 0;
}

int tags_art(const char *path, uint8_t **data, size_t *len)
{
    *data = NULL;
    *len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Buf tag = { 0 };
    int ver = 0;
    long audio_start = 0;
    if (id3v2_load(f, &tag, &ver, &audio_start) == 0) {
        ArtPick a = { 0 };
        id3v2_frames(&tag, ver, art_frame, &a);
        if (a.best) {
            *data = xmalloc(a.n);
            memcpy(*data, a.best, a.n);
            *len = a.n;
        }
        free(tag.d);
    } else {
        audio_start = 0;
    }
    const char *ext = ext_of(path);
    if (!*data && !strcasecmp(ext, "flac")) flac_read(f, audio_start, NULL, data, len);
    else if (!*data && is_ogg_ext(ext)) ogg_read(f, NULL, data, len);
    else if (!*data && is_mp4_ext(ext)) mp4_read(f, NULL, data, len);
    fclose(f);
    return *data ? 0 : -1;
}

char *tags_lyrics(const char *path)
{
    char *res = NULL;
    TagInfo ti;
    lyr_out = &res;
    tags_read(path, &ti);
    lyr_out = NULL;
    return res;
}

#include "tags_write.c"
