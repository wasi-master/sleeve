/* Media server client. libcurl comes from the Kindle's own /usr/lib and is
 * loaded at run time, so Sleeve still starts on a system without it; JSON
 * is read with cJSON. Jellyfin and Emby share one API, Subsonic covers
 * Navidrome, Gonic, Airsonic and the rest, Plex signs in with a code typed
 * at plex.tv/link, and Sleeve Helper is a fifth server type speaking
 * Subsonic plus its own calls. */
#define CURL_DISABLE_TYPECHECK
#include "common.h"
#include "remote.h"

#include <curl/curl.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>

#include "cJSON.h"
#include "net.h"

#define PUSH(arr, n, cap, val) do { \
    if ((n) == (cap)) { (cap) = (cap) ? (cap) * 2 : 64; (arr) = xrealloc((arr), sizeof(*(arr)) * (cap)); } \
    (arr)[(n)++] = (val); } while (0)

#define COPY(dst, src) snprintf(dst, sizeof dst, "%s", src)

const char *const srv_type_names[SRV_NTYPES] = { "Jellyfin", "Emby", "Plex", "Navidrome / Subsonic", "Sleeve Helper" };
static const char *const type_keys[SRV_NTYPES] = { "jellyfin", "emby", "plex", "subsonic", "helper" };

/* ===================================================================== */
/* libcurl, loaded on demand                                               */
/* ===================================================================== */

static CURL *(*c_init)(void);
static CURLcode (*c_setopt)(CURL *, CURLoption, ...);
static CURLcode (*c_perform)(CURL *);
static void (*c_cleanup)(CURL *);
static CURLcode (*c_getinfo)(CURL *, CURLINFO, ...);
static const char *(*c_strerror)(CURLcode);
static struct curl_slist *(*c_slist_append)(struct curl_slist *, const char *);
static void (*c_slist_free)(struct curl_slist *);
static char *(*c_escape)(CURL *, const char *, int);
static void (*c_free)(void *);
static CURLcode (*c_global_init)(long);

#ifdef SLEEVE_WEB
#define NO_CURL "This demo has no internet"
#else
#define NO_CURL "libcurl is missing"
#endif
int remote_init(void)
{
    static int state = 0;   /* 0 untried, 1 ready, -1 missing */
    if (state) return state > 0 ? 0 : -1;
    static const char *names[] = { "libcurl.so.4", "libcurl.so", "/usr/lib/libcurl.4.dylib", "libcurl.dylib" };
    void *h = NULL;
    for (size_t i = 0; i < ARRAY_LEN(names) && !h; i++) h = dlopen(names[i], RTLD_NOW);
    if (!h) { logmsg("remote: no libcurl (%s)", dlerror()); state = -1; return -1; }
#define SYM(v, n) if (!(*(void **)&v = dlsym(h, n))) { logmsg("remote: libcurl lacks %s", n); state = -1; return -1; }
    SYM(c_init, "curl_easy_init");
    SYM(c_setopt, "curl_easy_setopt");
    SYM(c_perform, "curl_easy_perform");
    SYM(c_cleanup, "curl_easy_cleanup");
    SYM(c_getinfo, "curl_easy_getinfo");
    SYM(c_strerror, "curl_easy_strerror");
    SYM(c_slist_append, "curl_slist_append");
    SYM(c_slist_free, "curl_slist_free_all");
    SYM(c_escape, "curl_easy_escape");
    SYM(c_free, "curl_free");
    SYM(c_global_init, "curl_global_init");
#undef SYM
    c_global_init(CURL_GLOBAL_DEFAULT);
    state = 1;
    return 0;
}

/* ===================================================================== */
/* MD5, for Subsonic's token                                               */
/* ===================================================================== */

void net_md5_hex(const char *msg, char out[33])
{
    static const uint32_t K[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
    static const uint8_t R[64] = { 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                   5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
                                   4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                   6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
    size_t len = strlen(msg), total = ((len + 8) / 64 + 1) * 64;
    uint8_t *m = calloc(total, 1);
    memcpy(m, msg, len);
    m[len] = 0x80;
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) m[total - 8 + i] = (uint8_t)(bits >> (8 * i));
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[16];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[off + i * 4] | (uint32_t)m[off + i * 4 + 1] << 8 | (uint32_t)m[off + i * 4 + 2] << 16 |
                   (uint32_t)m[off + i * 4 + 3] << 24;
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        for (int i = 0; i < 64; i++) {
            uint32_t f;
            int g;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
            else { f = c ^ (b | ~d); g = (7 * i) % 16; }
            uint32_t t = d;
            d = c;
            c = b;
            uint32_t x = a + f + K[i] + w[g];
            b = b + (x << R[i] | x >> (32 - R[i]));
            a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    free(m);
    for (int i = 0; i < 16; i++) sprintf(out + i * 2, "%02x", (h[i / 4] >> (8 * (i % 4))) & 0xff);
}

/* ===================================================================== */
/* Saved servers                                                           */
/* ===================================================================== */

#define SERVERS_FILE DATA_DIR "/servers.conf"

/* One line each, tab separated: type name url user token uid salt [on|off [key [away
 * [rate every lib libname dir]]]].
 * key is written once a server has moved to another address (see servers_moved). */
int servers_load(Server *s, int max)
{
    FILE *f = fopen(SERVERS_FILE, "r");
    if (!f) return 0;
    char line[1700];
    int n = 0;
    while (n < max && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *fld[15] = { 0 };
        int k = 0;
        for (char *p = line; k < 15; k++) {
            fld[k] = p;
            char *t = strchr(p, '\t');
            if (!t) { k++; break; }
            *t = 0;
            p = t + 1;
        }
        if (k < 5) continue;
        Server x = { .type = -1 };
        for (int t = 0; t < SRV_NTYPES; t++) if (!strcmp(fld[0], type_keys[t])) x.type = t;
        if (x.type < 0) continue;
        snprintf(x.name, sizeof x.name, "%s", fld[1]);
        snprintf(x.url, sizeof x.url, "%s", fld[2]);
        snprintf(x.user, sizeof x.user, "%s", fld[3]);
        snprintf(x.token, sizeof x.token, "%s", fld[4]);
        if (k > 5) snprintf(x.uid, sizeof x.uid, "%s", fld[5]);
        if (k > 6) snprintf(x.salt, sizeof x.salt, "%s", fld[6]);
        if (k > 7) x.off = !strcmp(fld[7], "off");
        if (k > 8) snprintf(x.key, sizeof x.key, "%s", fld[8]);
        if (k > 9) snprintf(x.away, sizeof x.away, "%s", fld[9]);
        if (k > 10) x.rate = atoi(fld[10]);
        if (k > 11) x.every = atoi(fld[11]);
        if (k > 13) { COPY(x.lib, fld[12]); COPY(x.libname, fld[13]); }
        if (k > 14) COPY(x.dir, fld[14]);
        s[n++] = x;
    }
    fclose(f);
    return n;
}

int servers_save(const Server *s, int n)
{
    char tmp[300];
    snprintf(tmp, sizeof tmp, "%s.tmp%d", SERVERS_FILE, (int)getpid());   /* the player and the screen may both save */
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);   /* tokens: owner only */
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    for (int i = 0; i < n; i++)
        fprintf(f, "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%d\t%d\t%s\t%s\t%s\n", type_keys[s[i].type], s[i].name, s[i].url, s[i].user, s[i].token,
                s[i].uid, s[i].salt, s[i].off ? "off" : "on", s[i].key, s[i].away,
                s[i].rate, s[i].every, s[i].lib, s[i].libname, s[i].dir);
    return commit_file(f, tmp, SERVERS_FILE);
}

/* A server answers somewhere else now. Its key stays, so its songs, covers
 * and playlists on the Kindle still belong to it. */
static void servers_moved(const Server *was, const char *url)
{
    Server sv[MAX_SERVERS];
    int n = servers_load(sv, MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        if (sv[i].type != was->type || strcmp(sv[i].url, was->url) || strcmp(sv[i].user, was->user)) continue;
        char key[12];
        remote_server_key(&sv[i], key);
        COPY(sv[i].key, key);
        COPY(sv[i].url, url);
        servers_save(sv, n);
        return;
    }
}

/* What a helper says about itself: its id, and its address for away from home. */
static void servers_learn(Server *s, const HelperFound *h)
{
    if (!h->id[0] || (!strcmp(s->uid, h->id) && !strcmp(s->away, h->away))) return;
    COPY(s->uid, h->id);
    COPY(s->away, h->away);
    Server sv[MAX_SERVERS];
    int n = servers_load(sv, MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        if (sv[i].type != s->type || strcmp(sv[i].url, s->url) || strcmp(sv[i].user, s->user)) continue;
        COPY(sv[i].uid, h->id);
        COPY(sv[i].away, h->away);
        servers_save(sv, n);
        return;
    }
}

int servers_on(Server *s, int n)
{
    int m = 0;
    for (int i = 0; i < n; i++)
        if (!s[i].off) s[m++] = s[i];
    return m;
}

/* A stable id for this Kindle, for servers that list signed-in devices. */
static const char *client_id(void)
{
    static char id[40];
    if (id[0]) return id;
    FILE *f = fopen(DATA_DIR "/client-id", "r");
    if (f) { if (fgets(id, sizeof id, f)) id[strcspn(id, "\r\n")] = 0; fclose(f); }
    if (strlen(id) < 8) {
        unsigned char r[12];
        int u = open("/dev/urandom", O_RDONLY);
        if (u < 0 || read(u, r, sizeof r) != sizeof r) for (size_t i = 0; i < sizeof r; i++) r[i] = (unsigned char)rand();
        if (u >= 0) close(u);
        strcpy(id, "sleeve-");
        for (size_t i = 0; i < sizeof r; i++) sprintf(id + 7 + i * 2, "%02x", r[i]);
        mkdir_p(DATA_DIR);
        f = fopen(DATA_DIR "/client-id", "w");
        if (f) { fprintf(f, "%s\n", id); fclose(f); }
    }
    return id;
}

/* ===================================================================== */
/* HTTP                                                                    */
/* ===================================================================== */

/* Is there a network? Asked before every request, so that with Wi-Fi off the
 * answer comes at once and not after a timeout. */
int net_up(void)
{
#ifdef SLEEVE_HOST
    if (!access(DATA_DIR "/net-off", F_OK) || !access(DATA_DIR "/net-lost", F_OK)) return 0;   /* for tests */
#endif
    struct ifaddrs *ifa, *i;
    if (getifaddrs(&ifa)) return 1;   /* can't tell: let the request find out */
    int up = 0;
    for (i = ifa; i && !up; i = i->ifa_next) {
        if (!i->ifa_addr || (i->ifa_flags & IFF_LOOPBACK) || !(i->ifa_flags & IFF_UP) || !(i->ifa_flags & IFF_RUNNING)) continue;
        if (i->ifa_addr->sa_family == AF_INET)
            up = (ntohl(((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr) >> 16) != 0xa9fe;   /* 169.254: no address yet */
    }
    freeifaddrs(ifa);
    return up;
}

/* Wi-Fi switched on, though maybe not connected yet. */
int net_wanted(void)
{
#ifdef SLEEVE_HOST
    return access(DATA_DIR "/net-off", F_OK) != 0;
#else
    char b[32] = "";
    FILE *p = popen("lipc-get-prop com.lab126.cmd wirelessEnable 2>/dev/null", "r");
    if (!p) return 1;
    if (!fgets(b, sizeof b, p)) b[0] = 0;
    pclose(p);
    return b[0] != '0';
#endif
}

void net_turn_on(void)
{
#ifdef SLEEVE_HOST
    unlink(DATA_DIR "/net-off");
#else
    if (system("lipc-set-prop com.lab126.cmd wirelessEnable 1 2>/dev/null")) logmsg("couldn't turn Wi-Fi on");
#endif
}

static int stopped(volatile int *cancel) { return cancel && *cancel; }

static void nap(int ms, volatile int *cancel)
{
    for (; ms > 0 && !stopped(cancel); ms -= 100) usleep(100 * 1000);
}

int net_wait(int seconds, volatile int *cancel)
{
    if (net_up()) return 1;
    if (!net_wanted()) return 0;
    for (double end = now_ms() + seconds * 1000.0; now_ms() < end && !stopped(cancel); nap(500, cancel))
        if (net_up()) return 1;
    return net_up();
}

/* Home networks, Tailscale included: where plain http is normal. */
static int host_is_home(const char *host)
{
    unsigned a, b, c, d;
    char x;
    if (sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &x) == 4)
        return a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b < 32) || (a == 169 && b == 254) ||
               (a == 100 && b >= 64 && b < 128);
    if (!strchr(host, '.')) return 1;
    static const char *const ends[] = { ".local", ".lan", ".home", ".internal", ".home.arpa", ".localhost", ".fritz.box" };
    size_t n = strlen(host);
    for (size_t i = 0; i < ARRAY_LEN(ends); i++) {
        size_t e = strlen(ends[i]);
        if (n > e && !strcasecmp(host + n - e, ends[i])) return 1;
    }
    return 0;
}

static void host_of(const char *url, char *out, size_t cap)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    snprintf(out, cap, "%.*s", (int)strcspn(h, ":/ "), h);
}

/* Why this thread's last request got no answer. An HTTP error is an answer. */
enum { NF_NONE, NF_OFFLINE, NF_UNREACHED, NF_BROKE, NF_OTHER };
static __thread int net_fail_;

static int helper_info(const char *base, HelperFound *out, int timeout, char *err, int cap);
static int helper_refind(Server *s);

static int loopback_url(const char *url)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    return !strncmp(h, "127.", 4) || !strncmp(h, "localhost", 9);
}

typedef struct {
    char *buf;              /* memory body */
    size_t len, cap, max;
    FILE *file;             /* or straight to a file */
    size_t (*write)(const char *p, size_t n, void *ud);   /* or to a callback (radio streams) */
    void *wud;
    long long got;          /* bytes kept so far, over every try when a file is resumed */
    volatile int *cancel;
    void (*progress)(long long got, long long total);
    /* files only: what the server said about this answer */
    int status, refused, full;
    long long from, total;  /* where this answer starts; the whole file's size, 0 if not said */
    char etag[120];
} Sink;

/* Status, size and version of a file on its way, for resuming it. Each
 * redirect starts over with its own status line. */
static size_t on_file_header(char *p, size_t sz, size_t nm, void *ud)
{
    Sink *s = ud;
    size_t n = sz * nm;
    char l[300];
    snprintf(l, sizeof l, "%.*s", (int)MIN(n, sizeof l - 1), p);
    l[strcspn(l, "\r\n")] = 0;
    if (!strncmp(l, "HTTP/", 5)) {
        const char *sp = strchr(l, ' ');
        s->status = sp ? atoi(sp + 1) : 0;
        s->from = s->total = 0;
        s->refused = 0;
        if (s->status == 200) s->etag[0] = 0;
    } else if (!strncasecmp(l, "Content-Length:", 15)) {
        if (s->status == 200) s->total = atoll(l + 15);
    } else if (!strncasecmp(l, "Content-Range:", 14)) {
        long long a = -1, b = -1, t = 0;
        if (sscanf(l + 14, " bytes %lld-%lld/%lld", &a, &b, &t) >= 2) { s->from = a; s->total = t; }
    } else if (!strncasecmp(l, "ETag:", 5) && s->status == 200) {
        const char *v = l + 5;
        while (*v == ' ') v++;
        if (*v == '"') COPY(s->etag, v);   /* a weak one (W/) can't vouch for bytes */
    } else if (!strncasecmp(l, "Content-Type:", 13)) {
        const char *v = l + 13;
        while (*v == ' ') v++;
        /* Subsonic servers report a failed song as 200 with a message in it */
        s->refused = !strncasecmp(v, "application/json", 16) || !strncasecmp(v, "text/", 5) || !strncasecmp(v, "application/xml", 15);
    }
    return n;
}

/* Puts this answer's bytes where they belong; an error page is let past unsaved. */
static size_t file_body(Sink *s, const char *p, size_t n)
{
    if ((s->status != 200 && s->status != 206) || s->refused) return n;
    if (s->status == 200 && s->from == 0 && s->got) {   /* the server can't resume: from the top */
        if (fflush(s->file) || ftruncate(fileno(s->file), 0)) return 0;
        rewind(s->file);
        s->got = 0;
    }
    if (s->status == 206 && s->from >= 0) {
        if (s->from != s->got) return 0;
        s->from = -1;   /* checked */
    } else if (s->status == 200) s->from = -1;
    if (fwrite(p, 1, n, s->file) != n) { s->full = 1; return 0; }
    s->got += (long long)n;
    return n;
}

static size_t on_body(char *p, size_t sz, size_t nm, void *ud)
{
    Sink *s = ud;
    size_t n = sz * nm;
    if (s->cancel && *s->cancel) return 0;
    if (s->write) {
        if (s->write(p, n, s->wud) != n) return 0;
    } else if (s->file) {
        return file_body(s, p, n);
    } else {
        if (s->len + n + 1 > s->max) return 0;
        if (s->len + n + 1 > s->cap) {
            size_t c = MAX(s->cap * 2, s->len + n + 1);
            char *b = realloc(s->buf, c);
            if (!b) return 0;
            s->buf = b;
            s->cap = c;
        }
        memcpy(s->buf + s->len, p, n);
        s->len += n;
        s->buf[s->len] = 0;
    }
    s->got += (long long)n;
    return n;
}

static int on_progress(void *ud, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ult, curl_off_t uln)
{
    (void)ult; (void)uln;
    Sink *s = ud;
    if (s->progress && s->file) s->progress(s->got, s->total);
    else if (s->progress) s->progress((long long)dlnow, (long long)dltotal);
    return s->cancel && *s->cancel;
}

/* Fetches url. headers: NULL-terminated. body: POSTs it, as ctype (JSON when NULL).
 * on_header sees each response header line. Returns the HTTP status, or -1 with err filled. */
static long http_ex(const char *url, const char *const *headers, const char *body, const char *ctype, Sink *sink,
                    int timeout, size_t (*on_header)(char *, size_t, size_t, void *), void *hud, char *err, int cap)
{
    net_fail_ = NF_OTHER;
    if (remote_init()) { snprintf(err, (size_t)cap, NO_CURL); return -1; }
    if (!loopback_url(url) && !net_up()) {
        net_fail_ = NF_OFFLINE;
        snprintf(err, (size_t)cap, "%s", net_wanted() ? "Wi-Fi isn't connected" : "Wi-Fi is off");
        return -1;
    }
    CURL *c = c_init();
    if (!c) { snprintf(err, (size_t)cap, "Out of memory"); return -1; }
    struct curl_slist *hl = NULL;
    char ua[64];
    snprintf(ua, sizeof ua, "Sleeve/%s (Kindle)", SLEEVE_VERSION);
    for (int i = 0; headers && headers[i]; i++) hl = c_slist_append(hl, headers[i]);
    char ct[120];
    snprintf(ct, sizeof ct, "Content-Type: %s", ctype ? ctype : "application/json");
    if (body) hl = c_slist_append(hl, ct);
    char range[32], ifr[140];
    if (sink->file && sink->got > 0) {   /* carry on from what is already here, if it is still the same file */
        snprintf(range, sizeof range, "%lld-", sink->got);
        c_setopt(c, CURLOPT_RANGE, range);
        snprintf(ifr, sizeof ifr, "If-Range: %s", sink->etag);
        if (sink->etag[0]) hl = c_slist_append(hl, ifr);
    }
    char cerr[CURL_ERROR_SIZE] = "";
    c_setopt(c, CURLOPT_URL, url);
    c_setopt(c, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    c_setopt(c, CURLOPT_HTTPHEADER, hl);
    c_setopt(c, CURLOPT_USERAGENT, ua);
    c_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    c_setopt(c, CURLOPT_MAXREDIRS, 5L);
    c_setopt(c, CURLOPT_NOSIGNAL, 1L);
    char chost[200];
    host_of(url, chost, sizeof chost);
    c_setopt(c, CURLOPT_CONNECTTIMEOUT, host_is_home(chost) ? 5L : 10L);
    if (timeout) c_setopt(c, CURLOPT_TIMEOUT, (long)timeout);
    c_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);     /* a dead link gives up after 30 s */
    c_setopt(c, CURLOPT_LOW_SPEED_TIME, 30L);
    if (!sink->file) c_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    c_setopt(c, CURLOPT_ERRORBUFFER, cerr);
    c_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    c_setopt(c, CURLOPT_WRITEDATA, sink);
    c_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    c_setopt(c, CURLOPT_XFERINFODATA, sink);
    c_setopt(c, CURLOPT_NOPROGRESS, 0L);
    if (body) { c_setopt(c, CURLOPT_POST, 1L); c_setopt(c, CURLOPT_POSTFIELDS, body); }
    if (!on_header && sink->file) { on_header = on_file_header; hud = sink; }
    if (on_header) { c_setopt(c, CURLOPT_HEADERFUNCTION, on_header); c_setopt(c, CURLOPT_HEADERDATA, hud); }
#ifdef SLEEVE_HOST   /* tests reach an https helper on this computer: "host:443:127.0.0.1:port" */
    struct curl_slist *to = getenv("SLEEVE_TEST_CONNECT") ? c_slist_append(NULL, getenv("SLEEVE_TEST_CONNECT")) : NULL;
    if (to) { c_setopt(c, CURLOPT_CONNECT_TO, to); c_setopt(c, CURLOPT_CAINFO, getenv("SLEEVE_TEST_CA")); }
#endif
    CURLcode rc = c_perform(c);
    long status = -1;
    switch (rc) {
    case CURLE_OK: net_fail_ = NF_NONE; break;
    case CURLE_COULDNT_RESOLVE_HOST: case CURLE_COULDNT_CONNECT: net_fail_ = NF_UNREACHED; break;
    case CURLE_OPERATION_TIMEDOUT: net_fail_ = strstr(cerr, "onnect") ? NF_UNREACHED : NF_BROKE; break;
    case CURLE_RECV_ERROR: case CURLE_SEND_ERROR: case CURLE_PARTIAL_FILE: case CURLE_GOT_NOTHING: case CURLE_HTTP2:
    case CURLE_HTTP2_STREAM: net_fail_ = NF_BROKE; break;
    default: net_fail_ = NF_OTHER;
    }
    if (rc != CURLE_OK && rc != CURLE_WRITE_ERROR && rc != CURLE_ABORTED_BY_CALLBACK && !loopback_url(url) && !net_up()) net_fail_ = NF_OFFLINE;
    if (rc == CURLE_OK) c_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    else if (sink->cancel && *sink->cancel) snprintf(err, (size_t)cap, "Stopped");
    else if (sink->full) snprintf(err, (size_t)cap, "The Kindle's storage is full");
    else if (net_fail_ == NF_OFFLINE) snprintf(err, (size_t)cap, "Wi-Fi dropped out");
    else if (net_fail_ == NF_BROKE && rc != CURLE_OPERATION_TIMEDOUT) snprintf(err, (size_t)cap, "The connection was cut off");
    else if (rc == CURLE_COULDNT_RESOLVE_HOST) snprintf(err, (size_t)cap, "Address not found");
    else if (rc == CURLE_COULDNT_CONNECT) snprintf(err, (size_t)cap, "No answer");
    else if (rc == CURLE_OPERATION_TIMEDOUT && strstr(cerr, "connect")) snprintf(err, (size_t)cap, "No answer");
    else if (rc == CURLE_OPERATION_TIMEDOUT) snprintf(err, (size_t)cap, "The server is too slow");
    else if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CONNECT_ERROR)
        snprintf(err, (size_t)cap, "Bad https certificate");
    else snprintf(err, (size_t)cap, "%s", cerr[0] ? cerr : c_strerror(rc));
    if (rc != CURLE_OK)   /* without what follows "?": sign-ins are in there */
        logmsg("remote: %.*s: %s", (int)strcspn(url, "?"), url, cerr[0] ? cerr : c_strerror(rc));
    c_slist_free(hl);
    c_cleanup(c);
    return status;
}

static long http(const char *url, const char *const *headers, const char *body, Sink *sink, int timeout,
                 char *err, int cap)
{
    return http_ex(url, headers, body, NULL, sink, timeout, NULL, NULL, err, cap);
}

/* A server that is starting up, or a proxy that can't reach it: worth another try. */
static int busy_status(long st) { return st == 502 || st == 503 || st == 504; }

/* A small answer into memory. A request that only asks is tried again when
 * the connection breaks or is refused at once, as it is for a moment after
 * the Kindle wakes; a server that let it wait is not asked twice. */
static long http_text(const char *url, const char *const *headers, const char *body, Sink *k, int timeout, char *err, int cap)
{
    for (int t = 0;; t++) {
        double at = now_ms();
        long st = http(url, headers, body, k, timeout, err, cap);
        int again = st < 0 ? net_fail_ == NF_BROKE || net_fail_ == NF_UNREACHED : busy_status(st);
        if (!again || body || t == 2 || now_ms() - at > 4000 || stopped(k->cancel)) return st;
        free(k->buf);
        k->buf = NULL;
        k->len = k->cap = 0;
        k->got = 0;
        nap(t ? 1500 : 500, k->cancel);
    }
}

typedef struct {
    volatile int *cancel;
    void (*progress)(long long got, long long total);
    void (*note)(const char *text);   /* told why nothing moves, "" once it does */
    int wait_s;                       /* how long to wait for Wi-Fi to come back */
} GetOpt;

/* Saves url to path, through path.part. A connection that breaks is picked
 * up where it stopped, as long as each try gets further than the last;
 * a server that never answers is given up on after two. 0 on success. */
static int get_file(const char *url, const char *const *headers, const char *path, const GetOpt *o, char *err, int cap)
{
    char part[1100];
    snprintf(part, sizeof part, "%s.part", path);
    FILE *f = fopen(part, "wb");
    if (!f) { snprintf(err, (size_t)cap, "Couldn't write to the Kindle's storage"); return -1; }
    Sink k = { .file = f, .cancel = o->cancel, .progress = o->progress };
    int rc = -1, noted = 0;
    for (int idle = 0; !stopped(o->cancel); ) {
        long long before = k.got;
        double at = now_ms();
        long st = http(url, headers, NULL, &k, 0, err, cap);
        if (noted && o->note) { o->note(""); noted = 0; }
        if ((st == 200 || st == 206) && k.refused) { snprintf(err, (size_t)cap, "The server couldn't send this"); break; }
        if (st == 200 || st == 206) {
            if (k.got > 0 && (!k.total || k.got == k.total)) { rc = 0; break; }
            snprintf(err, (size_t)cap, k.got ? "The connection was cut off" : "The server sent an empty file");
        } else if (st == 416 && k.got) {   /* it changed under us: from the top */
            if (ftruncate(fileno(f), 0)) break;
            rewind(f);
            k.got = 0;
        } else if (st > 0 && !busy_status(st)) {
            snprintf(err, (size_t)cap, st == 401 || st == 403 ? "The server turned down the sign-in" : "The server answered with error %ld", st);
            break;
        } else if (st > 0) snprintf(err, (size_t)cap, "The server is busy (error %ld)", st);
        else if (net_fail_ == NF_OTHER || stopped(o->cancel)) break;
        if (net_fail_ == NF_OFFLINE) {
            if (o->wait_s && o->note) { o->note("Waiting for Wi-Fi"); noted = 1; }
            char why[120];
            snprintf(why, sizeof why, "%s", err);
            if (!o->wait_s || !net_wait(o->wait_s, o->cancel)) { snprintf(err, (size_t)cap, "%s", why); break; }
            if (++idle > 5) break;
            continue;
        }
        idle = k.got > before ? 1 : idle + 1;
        if (idle >= (k.got || st > 0 ? 5 : 2) || (!k.got && now_ms() - at > 15000)) break;
        if (o->note) { o->note("Reconnecting"); noted = 1; }
        nap(700 << idle, o->cancel);
    }
    if (noted && o->note) o->note("");
    if (stopped(o->cancel)) { rc = -1; snprintf(err, (size_t)cap, "Stopped"); }
    if (fclose(f) && !rc) { rc = -1; snprintf(err, (size_t)cap, "The Kindle's storage is full"); }
    if (!rc && rename(part, path)) { rc = -1; snprintf(err, (size_t)cap, "Couldn't write to the Kindle's storage"); }
    if (rc) unlink(part);
    return rc;
}

/* ---- plain HTTP for podcasts, radio, scrobbling and Spotify covers (net.h) ---- */

long net_get(const char *url, const char *const *headers, const char *body, const char *ctype, char **out,
             size_t *len, size_t max, int timeout, char *err, int cap)
{
    Sink s = { .max = max ? max : 16 << 20 };
    long st = body ? http_ex(url, headers, body, ctype, &s, timeout ? timeout : 60, NULL, NULL, err, cap)
                   : http_text(url, headers, NULL, &s, timeout ? timeout : 60, err, cap);
    if (st >= 400) snprintf(err, (size_t)cap, "The server answered with error %ld", st);
    if (out) *out = s.buf; else free(s.buf);
    if (len) *len = s.len;
    return st;
}

int net_download(const char *url, const char *path, volatile int *cancel, void (*progress)(long long, long long),
                 char *err, int cap)
{
    char *dir = path_dir(path);
    mkdir_p(dir);
    free(dir);
    GetOpt o = { .cancel = cancel, .progress = progress, .wait_s = progress ? 60 : 0 };
    return get_file(url, NULL, path, &o, err, cap);
}

long net_stream(const char *url, const char *const *headers, size_t (*on_data)(const char *, size_t, void *),
                size_t (*on_header)(char *, size_t, size_t, void *), void *ud, volatile int *cancel, char *err, int cap)
{
    Sink k = { .write = on_data, .wud = ud, .cancel = cancel };
    return http_ex(url, headers, NULL, NULL, &k, 0, on_header, ud, err, cap);
}

char *net_escape(const char *s)
{
    size_t n = 0, cap = strlen(s) * 3 + 1;
    char *o = xmalloc(cap);
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch))
            o[n++] = (char)ch;
        else n += (size_t)sprintf(o + n, "%%%02X", ch);
    }
    o[n] = 0;
    return o;
}

static char *esc(const char *s)
{
    static __thread char out[4][600];
    static __thread int k;
    char *o = out[k++ & 3];
    size_t n = 0;
    for (; *s && n + 4 < sizeof out[0]; s++) {
        unsigned char ch = (unsigned char)*s;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || strchr("-_.~", ch))
            o[n++] = (char)ch;
        else n += (size_t)sprintf(o + n, "%%%02X", ch);
    }
    o[n] = 0;
    return o;
}

/* GET or POST, then parse JSON. Turns HTTP errors into plain sentences. */
static cJSON *get_json(const char *url, const char *const *headers, const char *body, char *err, int cap)
{
    Sink s = { .max = 32 << 20 };
    long st = http_text(url, headers, body, &s, 60, err, cap);
    cJSON *j = NULL;
    if (st == 401 || st == 403) snprintf(err, (size_t)cap, "The server turned down the sign-in");
    else if (st == 404) snprintf(err, (size_t)cap, "No music server at that address");
    else if (st >= 300) snprintf(err, (size_t)cap, "The server answered with error %ld", st);
    else if (st > 0) {
        j = s.buf ? cJSON_Parse(s.buf) : NULL;
        if (!j) snprintf(err, (size_t)cap, "The server sent a bad answer");
    }
    free(s.buf);
    return j;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}
static double jnum(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring) return atof(v->valuestring);
    return 0;
}
static const cJSON *jget(const cJSON *o, const char *path)   /* "a.b.c" */
{
    char k[64];
    while (o && *path) {
        size_t n = strcspn(path, ".");
        snprintf(k, sizeof k, "%.*s", (int)n, path);
        o = cJSON_GetObjectItemCaseSensitive(o, k);
        path += n + (path[n] == '.');
    }
    return o;
}

/* ===================================================================== */
/* Per-server headers and URLs                                             */
/* ===================================================================== */

typedef struct { char h[4][600]; const char *list[5]; } Hdr;

static const char *const *headers_for(const Server *s, Hdr *H)
{
    int n = 0;
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        char tok[200] = "";
        if (s->token[0]) snprintf(tok, sizeof tok, ", Token=\"%s\"", s->token);
        snprintf(H->h[n++], sizeof H->h[0], "Authorization: MediaBrowser Client=\"Sleeve\", Device=\"Kindle\", "
                 "DeviceId=\"%s\", Version=\"%s\"%s", client_id(), SLEEVE_VERSION, tok);
        snprintf(H->h[n++], sizeof H->h[0], "X-Emby-Authorization: Emby Client=\"Sleeve\", Device=\"Kindle\", "
                 "DeviceId=\"%s\", Version=\"%s\"%s", client_id(), SLEEVE_VERSION, tok);
        if (s->token[0]) snprintf(H->h[n++], sizeof H->h[0], "X-Emby-Token: %s", s->token);
    } else if (s->type == SRV_PLEX) {
        snprintf(H->h[n++], sizeof H->h[0], "Accept: application/json");
        snprintf(H->h[n++], sizeof H->h[0], "X-Plex-Product: Sleeve");
        snprintf(H->h[n++], sizeof H->h[0], "X-Plex-Client-Identifier: %s", client_id());
        if (s->token[0]) snprintf(H->h[n++], sizeof H->h[0], "X-Plex-Token: %s", s->token);
    }
    for (int i = 0; i < n; i++) H->list[i] = H->h[i];
    H->list[n] = NULL;
    return H->list;
}

/* Home helpers out of reach for now, which answer on their away address. */
static pthread_mutex_t amu = PTHREAD_MUTEX_INITIALIZER;
static struct { char url[256]; double until; } away_[MAX_SERVERS];

static void go_away(const char *url)
{
    pthread_mutex_lock(&amu);
    int at = 0;
    for (int i = 0; i < MAX_SERVERS; i++) {
        if (!strcmp(away_[i].url, url)) { at = i; break; }
        if (away_[i].until < away_[at].until) at = i;
    }
    COPY(away_[at].url, url);
    away_[at].until = now_ms() + 10 * 60 * 1000.0;   /* then home is tried again */
    pthread_mutex_unlock(&amu);
}

static int is_away(const Server *s)
{
    int yes = 0;
    pthread_mutex_lock(&amu);
    for (int i = 0; s->away[0] && i < MAX_SERVERS; i++) if (!strcmp(away_[i].url, s->url)) yes = now_ms() < away_[i].until;
    pthread_mutex_unlock(&amu);
    return yes;
}

/* Whether the one answering at a home address is this helper. No sign-in is
 * sent to find out: on someone else's Wi-Fi that address is someone else's. */
static int is_home(const Server *s)
{
    static pthread_mutex_t hmu = PTHREAD_MUTEX_INITIALIZER;
    static struct { char url[256]; double until; } ok_[MAX_SERVERS];
    static int next_;
    pthread_mutex_lock(&hmu);
    int at = -1, yes = 0;
    for (int i = 0; i < MAX_SERVERS; i++) if (!strcmp(ok_[i].url, s->url)) at = i;
    if (at >= 0 && now_ms() < ok_[at].until && net_up()) yes = 1;
    else {
        char err[200];
        HelperFound h;
        yes = !helper_info(s->url, &h, 8, err, sizeof err) && !strcmp(h.id, s->uid);
        if (at < 0) { at = next_++ % MAX_SERVERS; COPY(ok_[at].url, s->url); }
        ok_[at].until = yes ? now_ms() + 2 * 60 * 1000.0 : 0;
    }
    pthread_mutex_unlock(&hmu);
    return yes;
}

/* Where to ask this server right now. */
static const char *base(const Server *s)
{
    char host[200];
    if (s->type != SRV_HELPER || !s->away[0] || !s->uid[0] || local_helper_is(s)) return s->url;
    if (is_away(s)) return s->away;
    host_of(s->url, host, sizeof host);
    if (!strncmp(s->url, "https://", 8) || !host_is_home(host) || is_home(s)) return s->url;
    if (!net_up()) return s->url;
    char err[200];
    HelperFound h;
    if (helper_info(s->away, &h, 8, err, sizeof err) || strcmp(h.id, s->uid)) return s->away;   /* neither: the away one is safe to ask */
    logmsg("helper: %s isn't here, using %s", s->name, s->away);
    go_away(s->url);
    return s->away;
}

/* Subsonic puts the sign-in in every URL. */
static void sub_url(const Server *s, char *out, size_t cap, const char *method, const char *fmt, ...)
{
    char extra[1200] = "";
    if (fmt) { va_list ap; va_start(ap, fmt); vsnprintf(extra, sizeof extra, fmt, ap); va_end(ap); }
    snprintf(out, cap, "%s/rest/%s?u=%s&t=%s&s=%s&v=1.16.1&c=Sleeve&f=json%s%s", base(s), method, esc(s->user), s->token,
             s->salt, extra[0] ? "&" : "", extra);
}

static cJSON *sub_get(const Server *s, const char *method, char *err, int cap, const char *fmt, ...)
{
    char extra[1200] = "", url[2000];
    if (fmt) { va_list ap; va_start(ap, fmt); vsnprintf(extra, sizeof extra, fmt, ap); va_end(ap); }
    sub_url(s, url, sizeof url, method, extra[0] ? "%s" : NULL, extra);
    cJSON *j = get_json(url, NULL, NULL, err, cap);
    if (!j) return NULL;
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(j, "subsonic-response");
    if (!r) { snprintf(err, (size_t)cap, "That address isn't a Subsonic server"); cJSON_Delete(j); return NULL; }
    if (strcmp(jstr(r, "status"), "ok")) {
        int code = (int)jnum(jget(r, "error"), "code");
        snprintf(err, (size_t)cap, "%s", code == 40 || code == 41 ? "Wrong username or password"
                                         : *jstr(jget(r, "error"), "message") ? jstr(jget(r, "error"), "message")
                                                                             : "The server said no");
        cJSON_Delete(j);
        return NULL;
    }
    return j;
}

static void normalise_url(char *u, size_t cap)
{
    char t[300];
    size_t a = 0;
    while (u[a] == ' ') a++;
    snprintf(t, sizeof t, "%s%s", strstr(u + a, "://") ? "" : "http://", u + a);
    size_t n = strlen(t);
    while (n && (t[n - 1] == '/' || t[n - 1] == ' ')) t[--n] = 0;
    snprintf(u, cap, "%s", t);
}

/* A name on the internet typed without http:// or https://: use https if
 * anything answers there, before a password is sent. */
static void prefer_https(char *u, size_t cap)
{
    char host[200], t[300], err[200];
    if (strstr(u, "://")) return;
    while (*u == ' ') memmove(u, u + 1, strlen(u));
    host_of(u, host, sizeof host);
    if (!host[0] || host_is_home(host)) return;
    snprintf(t, sizeof t, "https://%s", u);
    Sink k = { .max = 4 << 20 };
    if (http(t, NULL, NULL, &k, 8, err, sizeof err) > 0 || k.len) snprintf(u, cap, "%s", t);
    free(k.buf);
}

/* ===================================================================== */
/* Sign in                                                                 */
/* ===================================================================== */

int remote_login(Server *s, const char *password, char *err, int cap)
{
    prefer_https(s->url, sizeof s->url);
    normalise_url(s->url, sizeof s->url);
    if (IS_SUB(s)) {
        unsigned r = (unsigned)rand() ^ (unsigned)time(NULL);
        snprintf(s->salt, sizeof s->salt, "%08x%04x", r, (unsigned)rand() & 0xffff);
        char both[400];
        snprintf(both, sizeof both, "%s%s", password, s->salt);
        net_md5_hex(both, s->token);
        cJSON *j = sub_get(s, "ping", err, cap, NULL);
        if (!j) return -1;
        cJSON_Delete(j);
        const char *h = strstr(s->url, "://") + 3;
        snprintf(s->name, sizeof s->name, "%.*s", (int)strcspn(h, ":/"), h);
        return 0;
    }
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        s->token[0] = 0;
        Hdr H;
        cJSON *body = cJSON_CreateObject();
        cJSON_AddStringToObject(body, "Username", s->user);
        cJSON_AddStringToObject(body, "Pw", password);
        char *b = cJSON_PrintUnformatted(body);
        cJSON_Delete(body);
        char url[400];
        cJSON *j = NULL;
        /* Emby also answers under /emby; try both before giving up */
        for (int attempt = 0; attempt < 2 && !j; attempt++) {
            if (attempt == 1) {
                if (s->type != SRV_EMBY || strstr(s->url, "/emby")) break;
                strncat(s->url, "/emby", sizeof s->url - strlen(s->url) - 1);
            }
            snprintf(url, sizeof url, "%s/Users/AuthenticateByName", s->url);
            j = get_json(url, headers_for(s, &H), b, err, cap);
        }
        free(b);
        if (!j) {
            if (strstr(err, "turned down")) snprintf(err, (size_t)cap, "Wrong username or password");
            return -1;
        }
        COPY(s->token, jstr(j, "AccessToken"));
        COPY(s->uid, jstr(jget(j, "User"), "Id"));
        cJSON_Delete(j);
        if (!s->token[0] || !s->uid[0]) { snprintf(err, (size_t)cap, "The server didn't sign us in"); return -1; }
        snprintf(url, sizeof url, "%s/System/Info/Public", s->url);
        char e2[100];
        j = get_json(url, headers_for(s, &H), NULL, e2, sizeof e2);
        COPY(s->name, j && *jstr(j, "ServerName") ? jstr(j, "ServerName") : srv_type_names[s->type]);
        cJSON_Delete(j);
        return 0;
    }
    snprintf(err, (size_t)cap, "Plex signs in with a code instead");
    return -1;
}

int remote_check(Server *s, char *err, int cap)
{
    prefer_https(s->url, sizeof s->url);
    normalise_url(s->url, sizeof s->url);
    cJSON *j = NULL;
    if (IS_SUB(s)) j = sub_get(s, "ping", err, cap, NULL);
    else {
        char url[700];
        Hdr H;
        if (s->type == SRV_PLEX) snprintf(url, sizeof url, "%s/library/sections", s->url);
        else snprintf(url, sizeof url, "%s/Users/%s/Views", s->url, s->uid);
        j = get_json(url, headers_for(s, &H), NULL, err, cap);
        if (!j && s->type == SRV_EMBY && !strstr(s->url, "/emby")) {
            strncat(s->url, "/emby", sizeof s->url - strlen(s->url) - 1);
            snprintf(url, sizeof url, "%s/Users/%s/Views", s->url, s->uid);
            j = get_json(url, headers_for(s, &H), NULL, err, cap);
        }
        if (j && !jget(j, s->type == SRV_PLEX ? "MediaContainer" : "Items")) {
            cJSON_Delete(j);
            j = NULL;
            snprintf(err, (size_t)cap, "No music server at that address");
        }
    }
    if (!j) return -1;
    cJSON_Delete(j);
    return 0;
}

int remote_libs(const Server *s, RLib *out, int max, char *err, int cap)
{
    char url[700];
    Hdr H;
    cJSON *j;
    const char *list, *id, *name;
    if (IS_SUB(s)) {
        j = sub_get(s, "getMusicFolders", err, cap, NULL);
        list = "subsonic-response.musicFolders.musicFolder"; id = "id"; name = "name";
    } else if (s->type == SRV_PLEX) {
        snprintf(url, sizeof url, "%s/library/sections", s->url);
        j = get_json(url, headers_for(s, &H), NULL, err, cap);
        list = "MediaContainer.Directory"; id = "key"; name = "title";
    } else {
        snprintf(url, sizeof url, "%s/Users/%s/Views", s->url, s->uid);
        j = get_json(url, headers_for(s, &H), NULL, err, cap);
        list = "Items"; id = "Id"; name = "Name";
    }
    if (!j) return -1;
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, jget(j, list)) {
        if (n == max) break;
        if (s->type == SRV_PLEX && strcmp(jstr(it, "type"), "artist")) continue;
        if ((s->type == SRV_JELLYFIN || s->type == SRV_EMBY) && strcmp(jstr(it, "CollectionType"), "music")) continue;
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, id);
        if (cJSON_IsNumber(v)) snprintf(out[n].id, sizeof out[n].id, "%.0f", v->valuedouble);   /* Subsonic's may be either */
        else COPY(out[n].id, jstr(it, id));
        COPY(out[n].name, jstr(it, name));
        for (char *p = out[n].name; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
        if (out[n].id[0]) n++;
    }
    cJSON_Delete(j);
    return n;
}

/* Plex: ask plex.tv for a short code, which the person types at plex.tv/link. */
int remote_plex_pin(char *code, int code_cap, long long *pin_id, char *err, int cap)
{
    Server p = { .type = SRV_PLEX };
    Hdr H;
    Sink s = { .max = 1 << 20 };
    /* POST with an empty form body */
    const char *const *hl = headers_for(&p, &H);
    if (remote_init()) { snprintf(err, (size_t)cap, NO_CURL); return -1; }
    CURL *c = c_init();
    struct curl_slist *l = NULL;
    for (int i = 0; hl[i]; i++) l = c_slist_append(l, hl[i]);
    c_setopt(c, CURLOPT_URL, "https://plex.tv/api/v2/pins?strong=false");
    c_setopt(c, CURLOPT_HTTPHEADER, l);
    c_setopt(c, CURLOPT_POSTFIELDS, "");
    c_setopt(c, CURLOPT_NOSIGNAL, 1L);
    c_setopt(c, CURLOPT_TIMEOUT, 30L);
    c_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    c_setopt(c, CURLOPT_WRITEDATA, &s);
    CURLcode rc = c_perform(c);
    long st = 0;
    c_getinfo(c, CURLINFO_RESPONSE_CODE, &st);
    c_slist_free(l);
    c_cleanup(c);
    cJSON *j = rc == CURLE_OK && st < 300 && s.buf ? cJSON_Parse(s.buf) : NULL;
    free(s.buf);
    if (!j) { snprintf(err, (size_t)cap, "Couldn't reach plex.tv"); return -1; }
    snprintf(code, (size_t)code_cap, "%s", jstr(j, "code"));
    *pin_id = (long long)jnum(j, "id");
    cJSON_Delete(j);
    return code[0] && *pin_id ? 0 : -1;
}

/* Has the code been typed in? Then find a server that answers and its music. */
int remote_plex_claim(long long pin_id, Server *out, char *err, int cap)
{
    Server p = { .type = SRV_PLEX };
    Hdr H;
    char url[600];
    snprintf(url, sizeof url, "https://plex.tv/api/v2/pins/%lld", pin_id);
    cJSON *j = get_json(url, headers_for(&p, &H), NULL, err, cap);
    if (!j) return -1;
    char user_token[160];
    COPY(user_token, jstr(j, "authToken"));
    cJSON_Delete(j);
    if (!user_token[0]) return 0;

    COPY(p.token, user_token);
    j = get_json("https://clients.plex.tv/api/v2/resources?includeHttps=1&includeRelay=1", headers_for(&p, &H), NULL,
                 err, cap);
    if (!j) return -1;
    int found = 0;
    const cJSON *res;
    cJSON_ArrayForEach(res, j) {
        if (!strstr(jstr(res, "provides"), "server")) continue;
        Server s = { .type = SRV_PLEX };
        COPY(s.name, jstr(res, "name"));
        COPY(s.salt, jstr(res, "clientIdentifier"));
        COPY(s.token, *jstr(res, "accessToken") ? jstr(res, "accessToken") : user_token);
        /* local first, then direct, relay last */
        for (int pass = 0; pass < 3 && !found; pass++) {
            const cJSON *cn;
            cJSON_ArrayForEach(cn, cJSON_GetObjectItemCaseSensitive(res, "connections")) {
                int local = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cn, "local"));
                int relay = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cn, "relay"));
                if ((pass == 0 && !local) || (pass == 1 && (local || relay)) || (pass == 2 && !relay)) continue;
                COPY(s.url, jstr(cn, "uri"));
                snprintf(url, sizeof url, "%s/library/sections", s.url);
                Sink k = { .max = 4 << 20 };
                char e2[200];
                long st = http(url, headers_for(&s, &H), NULL, &k, 8, e2, sizeof e2);
                cJSON *secs = st == 200 && k.buf ? cJSON_Parse(k.buf) : NULL;
                free(k.buf);
                if (!secs) continue;
                const cJSON *d;
                cJSON_ArrayForEach(d, jget(secs, "MediaContainer.Directory")) {
                    if (!strcmp(jstr(d, "type"), "artist")) { COPY(s.uid, jstr(d, "key")); break; }
                }
                cJSON_Delete(secs);
                if (!s.uid[0]) { snprintf(err, (size_t)cap, "%s has no music library", s.name); continue; }
                *out = s;
                found = 1;
                break;
            }
        }
        if (found) break;
    }
    cJSON_Delete(j);
    if (!found && !err[0]) snprintf(err, (size_t)cap, "No Plex server with music answered");
    return found ? 1 : -1;
}

#include "remote_helper.c"

#include "remote_albums.c"

#include "remote_catalogue.c"

#include "remote_sync.c"

/* ===================================================================== */
/* Internet search and song radio (Sleeve Helper)                          */
/* ===================================================================== */

/* The helpers that are on, in the order to ask them: computers first, as they
 * are faster, then the one on this Kindle. */
static int online_helpers(Server out[MAX_SERVERS])
{
    Server sv[MAX_SERVERS];
    int ns = servers_on(sv, servers_load(sv, MAX_SERVERS)), n = 0;
    for (int local = 0; local < 2; local++)
        for (int i = 0; i < ns; i++)
            if (sv[i].type == SRV_HELPER && local_helper_is(&sv[i]) == local) out[n++] = sv[i];
    return n;
}

int online_helper(void)
{
    Server sv[MAX_SERVERS];
    return online_helpers(sv) ? 0 : -1;
}

static pthread_mutex_t on_mu = PTHREAD_MUTEX_INITIALIZER;
static OnlineStatus on_;
static char (*on_paths_)[300];
static int on_npaths_;
static struct { int kind; char id[160], q[300]; } on_req_;

/* Adds songs to <key>.found.tsv, keeping the newest 400, and returns their
 * paths. Songs already in the library are not written again. */
static int found_add(const Server *s, const char *key, const cJSON *songs, char (**paths)[300], int *n,
                     CoverJob **covers, int *ncovers)
{
    char fp[400], tp[420], *old = NULL;
    snprintf(fp, sizeof fp, "%s/%s.found.tsv", REMOTE_DIR, key);
    snprintf(tp, sizeof tp, "%s.tmp", fp);
    read_file(fp, &old, NULL);
    int count = cJSON_GetArraySize(songs);
    *paths = xcalloc((size_t)count + 1, 300);
    *n = 0;
    FILE *f = fopen(tp, "w");
    if (!f) { free(old); return -1; }
    CoverJob *cv = NULL;
    int ncv = 0, ccv = 0, written = 0;
    uint32_t *ids = xcalloc((size_t)count + 1, sizeof(uint32_t));
    int nids = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, songs) {
        const char *id = jstr(it, "id");
        if (!*id) continue;
        snprintf((*paths)[(*n)++], 300, "srv:%s/%s", key, id);
        const cJSON *info = cJSON_GetObjectItemCaseSensitive(it, "sleeve");
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(info, "inLibrary"))) continue;
        uint32_t h = fnv1a(id);
        int dup = 0;
        for (int k = 0; k < nids && !dup; k++) dup = ids[k] == h;
        if (dup) continue;
        ids[nids++] = h;
        const char *aid = jstr(it, "albumId");
        cat_line(f, id, aid, aid, jstr(it, "title"), jstr(it, "artist"), jstr(it, "album"),
                 *jstr(it, "displayAlbumArtist") ? jstr(it, "displayAlbumArtist") : jstr(it, "artist"),
                 (int)jnum(it, "year"), (int)jnum(it, "track"), (int)jnum(it, "discNumber"), jnum(it, "duration"),
                 first_genre(it), &cv, &ncv, &ccv);
        written++;
    }
    /* then the older ones, newest first, up to 400 in all */
    if (old) {
        int nl = 0;
        for (char *p = old; *p; p++) if (*p == '\n') nl++;
        char **lines = xcalloc((size_t)nl + 1, sizeof(char *));
        int k = 0;
        for (char *save, *l = strtok_r(old, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) lines[k++] = l;
        for (int i = 0; i < k && written < 400; i++) {
            size_t idl = strcspn(lines[i], "\t");
            char id[160];
            snprintf(id, sizeof id, "%.*s", (int)(idl < 159 ? idl : 159), lines[i]);
            uint32_t h = fnv1a(id);
            int dup = 0;
            for (int j = 0; j < nids && !dup; j++) dup = ids[j] == h;
            if (dup) continue;
            fprintf(f, "%s\n", lines[i]);
            written++;
        }
        free(lines);
    }
    free(ids);
    free(old);
    if (commit_file(f, tp, fp)) { free(cv); return -1; }
    *covers = cv;   /* fetched after the results are shown */
    *ncovers = ncv;
    (void)s;
    return 0;
}

/* Covers for songs just found. Runs after the results are up: art fills in as it arrives. */
static void found_covers(const Server *s, const char *key, CoverJob *cv, int ncv)
{
    for (int i = 0; i < ncv; i++) {
        char cp[400], url[1600], part[420], e2[200];
        remote_cover_path(key, cv[i].id, cp, sizeof cp);
        struct stat st;
        if (!cv[i].cover[0] || !stat(cp, &st)) continue;
        sub_url(s, url, sizeof url, "getCoverArt", "id=%s&size=500", esc(cv[i].cover));
        snprintf(part, sizeof part, "%s.part", cp);
        FILE *o = fopen(part, "wb");
        if (!o) break;
        volatile int never = 0;
        Sink k = { .file = o, .cancel = &never };
        long code = http(url, NULL, NULL, &k, 30, e2, sizeof e2);
        fclose(o);
        if (code == 200 && k.got > 100) rename(part, cp); else unlink(part);
    }
    free(cv);
}

/* Asks one helper. more: another can be asked after it, so a computer that is
 * off is given one short try. NULL with err on failure. */
static cJSON *online_ask(Server *s, int kind, const char *id, const char *q, int more, char *err, int cap)
{
    char url[1200], key[12];
    err[0] = 0;
    if (local_helper_is(s)) {
        if (local_helper_ensure(120000)) { snprintf(err, (size_t)cap, "Sleeve Helper didn't start"); return NULL; }
    } else if (more) {
        HelperFound h;
        if (helper_info(base(s), &h, 5, err, cap) < 0 && !helper_refind(s)) return NULL;
    }
    remote_server_key(s, key);
    size_t kl = strlen(key);
    int own = !strncmp(id, key, kl) && id[kl] == '/';   /* another server's song is looked up by name */
    cJSON *j = NULL;
    for (int t = 0; t < 2 && !j; t++) {
        if (t && !(net_fail_ == NF_UNREACHED && helper_refind(s))) break;
        if (kind == ON_SEARCH) helper_url(s, url, sizeof url, "search", "q=%s&online=1&count=20", esc(q));
        else if (own) helper_url(s, url, sizeof url, "radio", "id=%s", esc(id + kl + 1));
        else helper_url(s, url, sizeof url, "radio", "q=%s", esc(q));
        j = helper_json(url, NULL, err, cap);
    }
    if (j && kind == ON_SEARCH && !cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(j, "online")) &&
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "onlineOff"))) {
        snprintf(err, (size_t)cap, "Online search is off on the helper");
        cJSON_Delete(j);
        return NULL;
    }
    return j;
}

static void *online_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&on_mu);
    int kind = on_req_.kind;
    char id[160], q[300];
    COPY(id, on_req_.id);
    COPY(q, on_req_.q);
    pthread_mutex_unlock(&on_mu);

    Server all[MAX_SERVERS], s;
    char err[200] = "No Sleeve Helper is set up", key[12];
    char (*paths)[300] = NULL;
    int n = 0, ok = 0, ncv = 0;
    CoverJob *cv = NULL;
    int nh = online_helpers(all);
    cJSON *j = NULL;
    for (int i = 0; i < nh && !j; i++) {
        s = all[i];
        j = online_ask(&s, kind, id, q, i + 1 < nh, err, sizeof err);
        if (!j) logmsg("online: %s: %s", s.name, err);
    }
    if (j) {
        remote_server_key(&s, key);
        mkdir_p(REMOTE_DIR "/covers");
        const cJSON *songs = cJSON_GetObjectItemCaseSensitive(j, kind == ON_SEARCH ? "online" : "entry");
        if (found_add(&s, key, songs, &paths, &n, &cv, &ncv)) snprintf(err, sizeof err, "Couldn't save what was found");
        else { ok = 1; err[0] = 0; }
        cJSON_Delete(j);
    }
    pthread_mutex_lock(&on_mu);
    free(on_paths_);
    on_paths_ = paths;
    on_npaths_ = ok ? n : 0;
    on_.busy = 0;
    on_.ok = ok;
    on_.n = on_npaths_;
    COPY(on_.err, err);
    on_.gen++;
    pthread_mutex_unlock(&on_mu);
    if (cv) found_covers(&s, key, cv, ncv);
    return NULL;
}

void online_start(int kind, const char *id, const char *q, const char *what)
{
    pthread_mutex_lock(&on_mu);
    if (on_.busy) { pthread_mutex_unlock(&on_mu); return; }
    on_req_.kind = kind;
    COPY(on_req_.id, id ? id : "");
    COPY(on_req_.q, q ? q : "");
    on_.busy = 1;
    on_.kind = kind;
    on_.err[0] = 0;
    COPY(on_.what, what ? what : "");
    pthread_mutex_unlock(&on_mu);
    pthread_t t;
    if (pthread_create(&t, NULL, online_thread, NULL)) {
        pthread_mutex_lock(&on_mu);
        on_.busy = 0;
        snprintf(on_.err, sizeof on_.err, "Couldn't start");
        on_.gen++;
        pthread_mutex_unlock(&on_mu);
        return;
    }
    pthread_detach(t);
}

void online_status(OnlineStatus *o)
{
    pthread_mutex_lock(&on_mu);
    *o = on_;
    pthread_mutex_unlock(&on_mu);
}

int online_results(char (*paths)[300], int max)
{
    pthread_mutex_lock(&on_mu);
    int n = on_npaths_ < max ? on_npaths_ : max;
    for (int i = 0; i < n; i++) memcpy(paths[i], on_paths_[i], 300);
    pthread_mutex_unlock(&on_mu);
    return n;
}

/* ===================================================================== */
/* Plays, back to the server                                               */
/* ===================================================================== */

void remote_server_scrobble(const char *path, long when)
{
    char key[12], id[100], err[200];
    Server s;
    if (remote_parse_path(path, key, id, sizeof id) || remote_server_for(key, &s) || s.type != SRV_SUBSONIC) return;
    cJSON *j = sub_get(&s, "scrobble", err, sizeof err, "id=%s&submission=true&time=%lld000", esc(id), (long long)when);
    if (!j) logmsg("remote: scrobble to %s: %s", s.name, err);
    cJSON_Delete(j);
}
