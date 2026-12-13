/* Backups (backup.h). The zip is written stored, so it opens anywhere and
 * needs no compressor here; one that was unpacked and zipped again on a
 * computer comes back compressed, so reading takes both kinds. */
#include "common.h"
#include "backup.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define NOTE "sleeve-backup.txt"   /* what says this zip is one of ours */
#define FORMAT 1
#define LISTS "Playlists/"

/* From stb_image (art.c): a raw deflate stream. Returns the size, or -1. */
int stbi_zlib_decode_noheader_buffer(char *out, int cap, const char *in, int len);

static const struct { const char *name; int signin; } keep_[] = {
    { "settings.conf" }, { "sound.tsv" }, { "sort.conf" }, { "favourites.m3u" }, { "bookmarks.tsv" }, { "speeds.tsv" },
    { "history.tsv" }, { "resume.tsv" }, { "plays.tsv" },
    { "podcasts/feeds.tsv" }, { "podcasts/played.txt" }, { "radio/stations.tsv" },
    { "servers.conf", 1 }, { "scrobble.conf", 1 },
};

/* ---------- writing ---------- */

typedef struct { unsigned char *d; size_t n, cap; } Buf;
static void put(Buf *b, const void *p, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = MAX(b->cap * 2, b->n + n + 4096);
        b->d = xrealloc(b->d, b->cap);
    }
    memcpy(b->d + b->n, p, n);
    b->n += n;
}
static void put16(Buf *b, unsigned v) { unsigned char c[2] = { (unsigned char)v, (unsigned char)(v >> 8) }; put(b, c, 2); }
static void put32(Buf *b, uint32_t v) { put16(b, v & 0xffff); put16(b, v >> 16); }
static unsigned get16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t get32(const unsigned char *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

static uint32_t crc32_of(const unsigned char *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

typedef struct { Buf out, dir; int n; unsigned date, time; } Zip;
static void zip_add(Zip *z, const char *name, const void *d, size_t n)
{
    uint32_t crc = crc32_of(d, n), at = (uint32_t)z->out.n;
    unsigned len = (unsigned)strlen(name);
    for (int dir = 0; dir < 2; dir++) {
        Buf *b = dir ? &z->dir : &z->out;
        put32(b, dir ? 0x02014b50 : 0x04034b50);
        if (dir) put16(b, 20);
        put16(b, 20); put16(b, 0x800); put16(b, 0);   /* names are UTF-8; stored */
        put16(b, z->time); put16(b, z->date);
        put32(b, crc); put32(b, (uint32_t)n); put32(b, (uint32_t)n);
        put16(b, len); put16(b, 0);
        if (dir) { put16(b, 0); put16(b, 0); put16(b, 0); put32(b, 0); put32(b, at); }
        put(b, name, len);
    }
    put(&z->out, d, n);
    z->n++;
}

/* A playlist's own file name: nothing that could lead elsewhere. */
static int list_name(const char *s)
{
    const char *d = strrchr(s, '.');
    return s[0] && s[0] != '.' && strlen(s) < 200 && !strpbrk(s, "/\\") && d && (!strcasecmp(d, ".m3u") || !strcasecmp(d, ".m3u8"));
}

int backup_bytes(int signins, unsigned char **out, size_t *len)
{
    Zip z = { 0 };
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    z.date = (unsigned)(MAX(t.tm_year - 80, 0) << 9 | (t.tm_mon + 1) << 5 | t.tm_mday);
    z.time = (unsigned)(t.tm_hour << 11 | t.tm_min << 5 | t.tm_sec / 2);
    char note[300], path[1200];
    int nl = snprintf(note, sizeof note, "Sleeve backup\nformat=%d\nversion=%s\nmade=%ld\nsignins=%d\n", FORMAT, SLEEVE_VERSION, (long)now, signins != 0);
    zip_add(&z, NOTE, note, (size_t)nl);
    char *d;
    size_t n;
    int bad = 0;
    for (size_t i = 0; i < ARRAY_LEN(keep_); i++) {
        if (keep_[i].signin && !signins) continue;
#ifdef SLEEVE_WEB   /* the demo's songs, shows and stations are made up: only how it's set up is worth taking along */
        if (strcmp(keep_[i].name, "settings.conf") && strcmp(keep_[i].name, "sound.tsv") && strcmp(keep_[i].name, "sort.conf")) continue;
#endif
        snprintf(path, sizeof path, "%s/%s", DATA_DIR, keep_[i].name);
        if (access(path, F_OK)) continue;
        if (read_file(path, &d, &n)) { bad = 1; continue; }
        zip_add(&z, keep_[i].name, d, n);
        free(d);
    }
#ifdef SLEEVE_WEB
    DIR *dir = NULL;
#else
    DIR *dir = opendir(MUSIC_DIR "/Playlists");
#endif
    for (struct dirent *e; dir && (e = readdir(dir));) {
        if (!list_name(e->d_name)) continue;
        snprintf(path, sizeof path, "%s/Playlists/%s", MUSIC_DIR, e->d_name);
        if (read_file(path, &d, &n)) { bad = 1; continue; }
        snprintf(path, sizeof path, LISTS "%s", e->d_name);
        zip_add(&z, path, d, n);
        free(d);
    }
    if (dir) closedir(dir);
    uint32_t at = (uint32_t)z.out.n;
    put(&z.out, z.dir.d, z.dir.n);
    put32(&z.out, 0x06054b50);
    put16(&z.out, 0); put16(&z.out, 0);
    put16(&z.out, (unsigned)z.n); put16(&z.out, (unsigned)z.n);
    put32(&z.out, (uint32_t)z.dir.n); put32(&z.out, at); put16(&z.out, 0);
    free(z.dir.d);
    if (bad || z.out.n > BACKUP_MAX || z.n > 0xffff) { free(z.out.d); return -1; }
    *out = z.out.d;
    *len = z.out.n;
    return 0;
}

static int store(const char *what, const unsigned char *d, size_t n, char *name, size_t cap)
{
    char path[1200];
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    mkdir_p(BACKUP_DIR);
    for (int k = 1; k < 100; k++) {   /* no colons: the drive is FAT */
        char nth[8] = "";
        if (k > 1) snprintf(nth, sizeof nth, " (%d)", k);
        snprintf(name, cap, "%s %04d-%02d-%02d %02d.%02d%s.zip", what, t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, nth);
        snprintf(path, sizeof path, "%s/%s", BACKUP_DIR, name);
        if (access(path, F_OK)) break;
    }
    FILE *f = fopen(BACKUP_DIR "/.new", "wb");
    if (!f) return -1;
    fwrite(d, 1, n, f);
    return commit_file(f, BACKUP_DIR "/.new", path);
}

int backup_make(const char *what, int signins, char *name, size_t cap)
{
    unsigned char *d;
    size_t n;
    if (backup_bytes(signins, &d, &n)) return -1;
    int rc = store(what, d, n, name, cap);
    free(d);
    return rc;
}

/* ---------- reading ---------- */

typedef struct { char name[260]; unsigned char *d; size_t n; } Entry;
typedef struct { Entry *e; int n; Backup info; } Pack;

static void pack_free(Pack *p)
{
    for (int i = 0; i < p->n; i++) free(p->e[i].d);
    free(p->e);
    memset(p, 0, sizeof *p);
}

static const char *const DAMAGED = "That backup is damaged";

static const Entry *entry(const Pack *p, const char *name)
{
    for (int i = 0; i < p->n; i++) if (!strcmp(p->e[i].name, name)) return &p->e[i];
    return NULL;
}

/* Every file in the zip that Sleeve keeps, unpacked and checked. Others are
 * left out, as computers like to add their own. */
static const char *pack_read(Pack *p, const unsigned char *d, size_t n)
{
    memset(p, 0, sizeof *p);
    size_t end = n, total = 0;
    if (n < 22) return "That isn't a Sleeve backup";
    for (size_t i = n - 22;; i--) {
        if (get32(d + i) == 0x06054b50) { end = i; break; }
        if (!i || n - i > 66000) break;
    }
    if (end == n) return "That isn't a Sleeve backup";
    int count = (int)get16(d + end + 10);
    size_t at = get32(d + end + 16);
    p->e = xcalloc((size_t)count + 1, sizeof *p->e);
    for (int i = 0; i < count; i++) {
        if (at > n || n - at < 46 || get32(d + at) != 0x02014b50) return DAMAGED;
        const unsigned char *h = d + at;
        unsigned method = get16(h + 10), nl = get16(h + 28);
        size_t clen = get32(h + 20), ulen = get32(h + 24), lh = get32(h + 42);
        if (n - at - 46 < nl) return DAMAGED;
        char name[260] = "";
        if (nl < sizeof name) { memcpy(name, h + 46, nl); name[nl] = 0; }
        at += 46 + (size_t)nl + get16(h + 30) + get16(h + 32);
        /* unpacked into a folder and zipped again: the folder's name comes first */
        const char *nm = name, *ls = strstr(name, LISTS), *note = strstr(name, NOTE);
        int ok = ls && list_name(ls + strlen(LISTS));
        if (ok) nm = ls;
        if (note && !strcmp(note, NOTE)) { nm = note; ok = 1; }
        for (size_t k = 0; k < ARRAY_LEN(keep_) && !ok; k++) {
            size_t a = strlen(name), b = strlen(keep_[k].name);
            if (a >= b && !strcmp(name + a - b, keep_[k].name) && (a == b || name[a - b - 1] == '/')) { nm = keep_[k].name; ok = 1; }
        }
        if (!ok || !strncmp(name, "__MACOSX/", 9) || entry(p, nm)) continue;
        if (lh > n || n - lh < 30 || get32(d + lh) != 0x04034b50) return DAMAGED;
        size_t body = lh + 30 + get16(d + lh + 26) + get16(d + lh + 28);
        if (body > n || clen > n - body || ulen > BACKUP_MAX || (total += ulen) > 2 * (size_t)BACKUP_MAX) return DAMAGED;
        if (method != 0 && method != 8) return "That zip is packed in a way Sleeve can't read";
        Entry *e = &p->e[p->n++];
        snprintf(e->name, sizeof e->name, "%s", nm);
        e->d = xmalloc(ulen + 1);
        e->n = ulen;
        if (method == 0 ? clen != ulen : ulen && stbi_zlib_decode_noheader_buffer((char *)e->d, (int)ulen, (const char *)d + body, (int)clen) != (int)ulen)
            return DAMAGED;
        if (method == 0) memcpy(e->d, d + body, ulen);
        e->d[ulen] = 0;
        if (crc32_of(e->d, ulen) != get32(h + 16)) return DAMAGED;
    }
    const Entry *nt = entry(p, NOTE);
    if (!nt || strncmp((char *)nt->d, "Sleeve backup", 13)) return "That isn't a Sleeve backup";
    const char *f = strstr((char *)nt->d, "\nformat="), *v = strstr((char *)nt->d, "\nversion="), *m = strstr((char *)nt->d, "\nmade=");
    if (!f || atoi(f + 8) < 1) return DAMAGED;
    if (atoi(f + 8) > FORMAT) return "That backup is from a newer Sleeve. Update first";
    if (v) snprintf(p->info.version, sizeof p->info.version, "%.*s", (int)MIN(strcspn(v + 9, "\r\n"), 15), v + 9);
    if (m) p->info.made = atol(m + 6);
    p->info.signins = entry(p, "servers.conf") || entry(p, "scrobble.conf");
    p->info.size = (long long)n;
    return NULL;
}

static const char *pack_open(Pack *p, const char *name, unsigned char **raw)
{
    char path[1200];
    struct stat st;
    size_t n;
    *raw = NULL;
    memset(p, 0, sizeof *p);
    snprintf(path, sizeof path, "%s/%s", BACKUP_DIR, name);
    if (stat(path, &st) || st.st_size > BACKUP_MAX || read_file(path, (char **)raw, &n)) return "Couldn't read that backup";
    return pack_read(p, *raw, n);
}

static int newest(const void *a, const void *b)
{
    const Backup *x = a, *y = b;
    return x->made < y->made ? 1 : x->made > y->made ? -1 : strcmp(y->name, x->name);
}

int backup_list(Backup *out, int max)
{
    Backup *all = NULL;
    int n = 0;
    DIR *d = opendir(BACKUP_DIR);
    for (struct dirent *e; d && (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        if (e->d_name[0] == '.' || !dot || strcasecmp(dot, ".zip") || strlen(e->d_name) >= sizeof out->name) continue;
        Pack p;
        unsigned char *raw;
        if (!pack_open(&p, e->d_name, &raw)) {
            all = xrealloc(all, sizeof *all * (size_t)(n + 1));
            all[n] = p.info;
            snprintf(all[n++].name, sizeof all->name, "%s", e->d_name);
        }
        pack_free(&p);
        free(raw);
    }
    if (d) closedir(d);
    if (n) qsort(all, (size_t)n, sizeof *all, newest);
    n = MIN(n, max);
    if (n) memcpy(out, all, sizeof *all * (size_t)n);
    free(all);
    return n;
}

const char *backup_keep(const unsigned char *d, size_t n, char *name, size_t cap)
{
    Pack p;
    const char *err = n > BACKUP_MAX ? "That file is too big to be a Sleeve backup" : pack_read(&p, d, n);
    if (n <= BACKUP_MAX) pack_free(&p);
    if (!err && store("Added", d, n, name, cap)) err = "Couldn't save it on the Kindle";
    return err;
}

/* Feeds come back as not looked at yet: their episode lists aren't in the
 * backup, so the Podcasts tab has to fetch them. The seventh field says when
 * a feed was last read. */
static void feeds_unread(Entry *e)
{
    Buf b = { 0 };
    for (char *s = (char *)e->d, *end = s + e->n; s < end;) {
        char *nl = memchr(s, '\n', (size_t)(end - s)), *stop = nl ? nl + 1 : end, *p = s;
        for (int tabs = 0; p < stop && tabs < 6; p++) tabs += *p == '\t';
        char *q = p;
        while (q < stop && *q >= '0' && *q <= '9') q++;
        put(&b, s, (size_t)(p - s));
        if (q > p) put(&b, "0", 1);
        put(&b, q, (size_t)(stop - q));
        s = stop;
    }
    free(e->d);
    e->d = b.d;
    e->n = b.n;
}

const char *backup_restore(const char *name)
{
    Pack p;
    unsigned char *raw;
    const char *err = pack_open(&p, name, &raw);
    char was[160];
    if (!err && backup_make("Before restoring", 1, was, sizeof was)) err = "Couldn't keep the present settings, so nothing was changed";
    /* everything onto the drive first, then all of it into place: running out of
     * room halfway changes nothing */
    int written = 0;
    char dst[600], tmp[620];
#define PLACE(i) do { \
        const char *nm_ = p.e[i].name; \
        int l_ = !strncmp(nm_, LISTS, strlen(LISTS)); \
        snprintf(dst, sizeof dst, "%s/%s", l_ ? MUSIC_DIR : DATA_DIR, nm_); \
        snprintf(tmp, sizeof tmp, "%s.back", dst); \
    } while (0)
    for (int i = 0; i < p.n && !err; i++, written = i) {
        if (!strcmp(p.e[i].name, NOTE)) continue;
        if (!strcmp(p.e[i].name, "podcasts/feeds.tsv")) feeds_unread(&p.e[i]);
        PLACE(i);
        char *dir = path_dir(dst);
        mkdir_p(dir);
        free(dir);
        FILE *f = fopen(tmp, "wb");
        if (f && p.e[i].n) fwrite(p.e[i].d, 1, p.e[i].n, f);
        int bad = !f || fflush(f) || ferror(f) || fsync(fileno(f));
        if (f && fclose(f)) bad = 1;
        if (bad) { if (f) unlink(tmp); err = "Couldn't write to the Kindle, so nothing was changed"; }
    }
    int lost = 0;
    for (int i = 0; i < written; i++) {
        if (!strcmp(p.e[i].name, NOTE)) continue;
        PLACE(i);
        if (err) unlink(tmp);
        else if (rename(tmp, dst)) { unlink(tmp); lost = 1; logmsg("restore: couldn't replace %s", dst); }
    }
#undef PLACE
    if (!err && lost) err = "Some of it couldn't be put back. The log says what";
    if (!err) logmsg("restored %s; the state before is in %s", name, was);
    pack_free(&p);
    free(raw);
    return err;
}
