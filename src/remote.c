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
    if (remote_init()) { snprintf(err, (size_t)cap, "libcurl is missing"); return -1; }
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
    if (remote_init()) { snprintf(err, (size_t)cap, "libcurl is missing"); return -1; }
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

/* ===================================================================== */
/* Sleeve Helper                                                           */
/* ===================================================================== */

#define HELPER_PORT 4540
#define HELPER_DISCOVERY_PORT 4541
#define LOCAL_HELPER_URL "http://127.0.0.1:4542"

/* Asks the Wi-Fi who is a helper. Each answers with its name and port. */
int remote_helper_discover(HelperFound *out, int max, int wait_ms)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes);
    struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(HELPER_DISCOVERY_PORT) };
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    static const char ask[] = "SLEEVE-HELPER?";
    int n = 0;
    double end = now_ms() + wait_ms, next_ask = 0;
    while (now_ms() < end && n < max) {
        if (now_ms() >= next_ask) {   /* twice more, in case a packet is lost */
            sendto(fd, ask, sizeof ask - 1, 0, (struct sockaddr *)&to, sizeof to);
            next_ask = now_ms() + wait_ms / 3.0;
        }
        struct timeval tv = { 0, 200 * 1000 };
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(fd, &rs);
        if (select(fd + 1, &rs, NULL, NULL, &tv) <= 0) continue;
        char buf[600];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t got = recvfrom(fd, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (got <= 0) continue;
        buf[got] = 0;
        cJSON *j = cJSON_Parse(buf);
        if (!j || strcmp(jstr(j, "app"), "sleeve-helper")) { cJSON_Delete(j); continue; }
        HelperFound h = { 0 };
        int port = (int)jnum(j, "port");
        snprintf(h.url, sizeof h.url, "http://%s:%d", inet_ntoa(from.sin_addr), port > 0 ? port : HELPER_PORT);
        COPY(h.name, *jstr(j, "name") ? jstr(j, "name") : "Sleeve Helper");
        COPY(h.version, jstr(j, "version"));
        COPY(h.id, jstr(j, "id"));
        cJSON_Delete(j);
        int dup = 0;
        for (int i = 0; i < n; i++) if (!strcmp(out[i].url, h.url)) dup = 1;
        if (!dup) out[n++] = h;
    }
    close(fd);
    return n;
}

/* GET (or POST, with body) a helper URL; the helper explains errors in JSON. */
static cJSON *helper_ask(const char *url, const char *body, int timeout, char *err, int cap)
{
    Sink s = { .max = 8 << 20 };
    long st = http_text(url, NULL, body, &s, timeout, err, cap);
    cJSON *j = st > 0 && s.buf ? cJSON_Parse(s.buf) : NULL;
    free(s.buf);
    if (st < 0) { cJSON_Delete(j); return NULL; }
    if (st >= 300 || !j) {
        if (j && *jstr(j, "error")) snprintf(err, (size_t)cap, "%s", jstr(j, "error"));
        else if (st == 404) snprintf(err, (size_t)cap, "That address isn't a Sleeve Helper");
        else snprintf(err, (size_t)cap, "The helper answered with error %ld", st);
        cJSON_Delete(j);
        return NULL;
    }
    return j;
}

static cJSON *helper_json(const char *url, const char *body, char *err, int cap) { return helper_ask(url, body, 30, err, cap); }

static void helper_url(const Server *s, char *out, size_t cap, const char *path, const char *fmt, ...)
{
    char extra[600] = "";
    if (fmt) { va_list ap; va_start(ap, fmt); vsnprintf(extra, sizeof extra, fmt, ap); va_end(ap); }
    snprintf(out, cap, "%s/sleeve/%s?u=%s&t=%s&s=%s%s%s", base(s), path, esc(s->user), s->token, s->salt,
             extra[0] ? "&" : "", extra);
}

int helper_opts(const Server *s, const char *key, int value, HelperOpts *out, char *err, int cap)
{
    char u[1400];
    memset(out, 0, sizeof *out);
    if (local_helper_is(s) && local_helper_ensure(90000)) { snprintf(err, (size_t)cap, "Sleeve Helper didn't start"); return -1; }
    if (key) helper_url(s, u, sizeof u, "settings", "set=%s&value=%d", esc(key), value);
    else helper_url(s, u, sizeof u, "settings", NULL);
    cJSON *j = helper_json(u, NULL, err, cap);
    if (!j) {
        if (!strcmp(err, "Not found")) snprintf(err, (size_t)cap, "Update the helper first");
        return -1;
    }
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "options")) {
        if (out->n == (int)ARRAY_LEN(out->opt)) break;
        HelperOpt *o = &out->opt[out->n++];
        COPY(o->key, jstr(it, "key"));
        COPY(o->label, jstr(it, "label"));
        COPY(o->sub, jstr(it, "sub"));
        o->on = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "on"));
    }
    out->hours = (int)jnum(j, "sync_hours");
    out->can_stop = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "can_stop"));
    COPY(out->services, jstr(j, "services"));
    cJSON_Delete(j);
    return 0;
}

/* Is there a helper at this address, and which? 0 yes, 1 something else answered, -1 nothing did. */
static int helper_info(const char *base, HelperFound *out, int timeout, char *err, int cap)
{
    char u[400];
    memset(out, 0, sizeof *out);
    snprintf(u, sizeof u, "%s/sleeve/info", base);
    Sink k = { .max = 1 << 16 };
    long st = http(u, NULL, NULL, &k, timeout, err, cap);
    cJSON *j = st == 200 && k.buf ? cJSON_Parse(k.buf) : NULL;
    free(k.buf);
    int rc = st < 0 && net_fail_ != NF_OTHER ? -1 : strcmp(jstr(j, "app"), "sleeve-helper") ? 1 : 0;
    if (!rc) {
        COPY(out->url, base);
        COPY(out->name, *jstr(j, "name") ? jstr(j, "name") : "Sleeve Helper");
        COPY(out->version, jstr(j, "version"));
        COPY(out->id, jstr(j, "id"));
        if (!strncmp(jstr(j, "away"), "https://", 8)) COPY(out->away, jstr(j, "away"));
        out->link = !strcmp(jstr(j, "pairing"), "link");
    }
    cJSON_Delete(j);
    return rc;
}

int remote_helper_find(const char *typed, HelperFound *out, char *err, int cap)
{
    char t[260], host[200], tries[2][300];
    int n = 0, other = 0;
    while (*typed == ' ') typed++;
    const char *sch = strstr(typed, "://");
    /* scheme, host and port: whatever page it was copied from doesn't matter */
    size_t len = (size_t)(sch ? sch + 3 - typed : 0);
    len += strcspn(typed + len, "/?# ");
    snprintf(t, sizeof t, "%.*s", (int)MIN(len, sizeof t - 1), typed);
    host_of(t, host, sizeof host);
    if (!host[0]) { snprintf(err, (size_t)cap, "No address"); return -1; }
    int port = strchr(sch ? strstr(t, "://") + 3 : t, ':') != NULL, home = host_is_home(host);
    char dflt[12] = "";
    if (!port) snprintf(dflt, sizeof dflt, ":%d", HELPER_PORT);
    if (sch) snprintf(tries[n++], sizeof tries[0], "%s%s", t, !strncasecmp(t, "http://", 7) ? dflt : "");
    else {
        if (!home) snprintf(tries[n++], sizeof tries[0], "https://%s", t);
        snprintf(tries[n++], sizeof tries[0], "http://%s%s", t, dflt);
    }
    char first[200] = "";
    for (int i = 0; i < n; i++) {
        int rc = helper_info(tries[i], out, 8, err, cap);
        if (rc == 0) {
            /* a home helper shows its code on its own screen; across the internet neither that nor plain http will do */
            if (!strncasecmp(tries[i], "http://", 7) && (out->link ? !loopback_url(tries[i]) : !home)) {
                snprintf(err, (size_t)cap, "That address needs https");
                return -1;
            }
            return 0;
        }
        if (net_fail_ == NF_OFFLINE) return -1;
        other |= rc > 0;
        if (!first[0]) COPY(first, err);
    }
    if (other) snprintf(err, (size_t)cap, "%s isn't a Sleeve Helper", host);
    else if (home) snprintf(err, (size_t)cap, "No answer from %s", host);
    else snprintf(err, (size_t)cap, "%s: %s", host, first);
    return -1;
}

/* Keeps a helper's password as Subsonic does: salted and hashed. */
static void helper_keep_password(Server *s, const char *pw)
{
    unsigned char r[8];
    int u = open("/dev/urandom", O_RDONLY);
    if (u < 0 || read(u, r, sizeof r) != sizeof r) for (size_t i = 0; i < sizeof r; i++) r[i] = (unsigned char)(rand() ^ time(NULL) >> i);
    if (u >= 0) close(u);
    for (size_t i = 0; i < sizeof r; i++) sprintf(s->salt + i * 2, "%02x", r[i]);
    char both[300];
    snprintf(both, sizeof both, "%s%s", pw, s->salt);
    net_md5_hex(both, s->token);
}

static void device_name(char *out, size_t cap)
{
    char host[64] = "Kindle";
    gethostname(host, sizeof host);
    host[sizeof host - 1] = 0;
    for (char *p = host; *p; p++) if (*p == '"' || *p == '\\' || (unsigned char)*p < 32) *p = '_';
    snprintf(out, cap, "Sleeve on %.60s", host);
}

int remote_helper_link_start(const HelperFound *h, LinkCode *out, char *err, int cap)
{
    char u[400], dev[90], body[140];
    memset(out, 0, sizeof *out);
    device_name(dev, sizeof dev);
    snprintf(body, sizeof body, "{\"device\":\"%s\"}", dev);
    snprintf(u, sizeof u, "%s/sleeve/link/start", h->url);
    cJSON *j = helper_json(u, body, err, cap);
    if (!j) return -1;
    COPY(out->code, jstr(j, "code"));
    COPY(out->page, jstr(j, "page"));
    COPY(out->open, jstr(j, "open"));
    COPY(out->poll, jstr(j, "poll"));
    out->expires = CLAMP((int)jnum(j, "expires"), 60, 3600);
    out->interval = CLAMP((int)jnum(j, "interval"), 2, 30);
    cJSON_Delete(j);
    if (out->code[0] && out->poll[0] && out->page[0]) return 0;
    snprintf(err, (size_t)cap, "The helper didn't give a code");
    return -1;
}

int remote_helper_link_poll(const HelperFound *h, const LinkCode *c, Server *out, char *err, int cap)
{
    char u[400], body[160];
    snprintf(body, sizeof body, "{\"poll\":\"%s\"}", c->poll);
    snprintf(u, sizeof u, "%s/sleeve/link/poll", h->url);
    cJSON *j = helper_json(u, body, err, cap);
    if (!j) {   /* a break in the connection is no answer: ask again */
        if (net_fail_ == NF_NONE && !strstr(err, "error 5")) return -1;
        err[0] = 0;
        return 0;
    }
    int rc = 0;
    const char *st = jstr(j, "state");
    if (!strcmp(st, "denied")) { snprintf(err, (size_t)cap, "Refused in the browser"); rc = -1; }
    else if (!strcmp(st, "expired")) { snprintf(err, (size_t)cap, "The code expired"); rc = -1; }
    else if (!strcmp(st, "ok")) {
        Server s = { .type = SRV_HELPER };
        COPY(s.url, h->url);
        COPY(s.uid, h->id);
        COPY(s.user, jstr(j, "user"));
        COPY(s.name, *jstr(j, "name") ? jstr(j, "name") : h->name);
        helper_keep_password(&s, jstr(j, "password"));
        rc = s.user[0] && *jstr(j, "password") ? 1 : -1;
        if (rc < 0) snprintf(err, (size_t)cap, "The helper sent a bad answer");
        *out = s;
    }
    cJSON_Delete(j);
    return rc;
}

/* A computer's address at home changes now and then. When the helper stops
 * answering, look for the same one (by its id) elsewhere on the Wi-Fi, then
 * at its away address. Returns 1 when it is worth asking again. */
static int helper_refind(Server *s)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static double last;
    char host[200];
    host_of(s->url, host, sizeof host);
    if (s->type != SRV_HELPER || !s->uid[0] || local_helper_is(s) || strncmp(s->url, "http://", 7) || !host_is_home(host) || is_away(s)) return 0;
    pthread_mutex_lock(&mu);
    if (is_away(s)) { pthread_mutex_unlock(&mu); return 1; }   /* another thread just found it */
    int found = 0;
    if (!last || now_ms() - last > 30000) {
        HelperFound f[MAX_FOUND];
        int n = remote_helper_discover(f, MAX_FOUND, 2000);
        last = now_ms();
        for (int i = 0; i < n && !found; i++) {
            if (strcmp(f[i].id, s->uid) || !strcmp(f[i].url, s->url)) continue;
            logmsg("helper: %s moved from %s to %s", s->name, s->url, f[i].url);
            servers_moved(s, f[i].url);
            if (!s->key[0]) { char key[12]; remote_server_key(s, key); COPY(s->key, key); }
            COPY(s->url, f[i].url);
            found = 1;
        }
        char err[200];
        HelperFound h;
        if (!found && s->away[0] && !helper_info(s->away, &h, 8, err, sizeof err) && !strcmp(h.id, s->uid)) {
            logmsg("helper: %s isn't here, using %s", s->name, s->away);
            go_away(s->url);
            found = 1;
        }
    }
    pthread_mutex_unlock(&mu);
    return found;
}

static void *hello_thread(void *arg)
{
    char *url = arg, u[400], err[200];
    snprintf(u, sizeof u, "%s/sleeve/hello", url);
    Sink k = { .max = 1 << 16 };
    http(u, NULL, "{\"device\":\"A Kindle with Sleeve\"}", &k, 10, err, sizeof err);
    free(k.buf);
    free(url);
    return NULL;
}

/* Asks the helper to put its code up on the computer's screen. */
void remote_helper_hello(const char *url)
{
    char *u = xmalloc(300);
    snprintf(u, 300, "%s", url);
    pthread_t t;
    if (pthread_create(&t, NULL, hello_thread, u)) { free(u); return; }
    pthread_detach(t);
}

/* url: as remote_helper_find or remote_helper_discover gave it, or as typed. */
int remote_helper_pair(const char *url, const char *code, Server *out, char *err, int cap)
{
    Server s = { .type = SRV_HELPER };
    HelperFound h;
    char u[400], dev[90], body[200];
    if (strncmp(url, LOCAL_HELPER_URL, strlen(LOCAL_HELPER_URL))) {
        if (remote_helper_find(url, &h, err, cap)) return -1;
        if (h.link) { snprintf(err, (size_t)cap, "Enter its address instead"); return -1; }
        COPY(s.url, h.url);
        COPY(s.uid, h.id);
        COPY(s.away, h.away);
    } else COPY(s.url, url);
    device_name(dev, sizeof dev);
    snprintf(body, sizeof body, "{\"code\":\"%.12s\",\"device\":\"%s\"}", code, dev);
    snprintf(u, sizeof u, "%s/sleeve/pair", s.url);
    cJSON *j = helper_json(u, body, err, cap);
    if (!j) return -1;
    char pw[120];
    COPY(pw, jstr(j, "password"));
    COPY(s.user, jstr(j, "user"));
    COPY(s.name, *jstr(j, "name") ? jstr(j, "name") : "Sleeve Helper");
    cJSON_Delete(j);
    if (!pw[0] || !s.user[0]) { snprintf(err, (size_t)cap, "The helper didn't pair"); return -1; }
    helper_keep_password(&s, pw);
    *out = s;
    return 0;
}

int helper_sync_now(const Server *s, char *err, int cap)
{
    char u[1200];
    helper_url(s, u, sizeof u, "sync", NULL);
    cJSON *j = helper_json(u, NULL, err, cap);
    cJSON_Delete(j);
    return j ? 0 : -1;
}

static int helper_status_now(const Server *s, HelperStatus *h, char *err, int cap)
{
    char u[1200];
    helper_url(s, u, sizeof u, "status", NULL);
    cJSON *j = helper_ask(u, NULL, 10, err, cap);
    if (!j) return -1;
    memset(h, 0, sizeof *h);
    h->ok = 1;
    h->songs = (int)jnum(j, "songs");
    h->ready = (int)jnum(j, "ready");
    const cJSON *sy = jget(j, "sync"), *jb = jget(j, "jobs");
    h->syncing = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(sy, "running"));
    COPY(h->sync_text, jstr(sy, "text"));
    h->waiting = (int)jnum(jb, "waiting");
    h->failed = (int)jnum(jb, "failed");
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(jb, "active")) {
        if (!h->active++) { COPY(h->current, jstr(a, "title")); COPY(h->stage, jstr(a, "stage")); }
    }
    /* a service that couldn't be read, worded by the helper */
    const cJSON *src;
    cJSON_ArrayForEach(src, cJSON_GetObjectItemCaseSensitive(j, "sources")) {
        if (*jstr(src, "error") && !h->err[0]) snprintf(h->err, sizeof h->err, "%s: %s", jstr(src, "name"), jstr(src, "error"));
    }
    cJSON_Delete(j);
    return 0;
}

/* One small thread keeps helper statuses fresh while the servers screen is up. */
static pthread_mutex_t hmu = PTHREAD_MUTEX_INITIALIZER;
static struct { Server srv; HelperStatus st; double wanted, fetched; } hs_[MAX_SERVERS];
static int hmiss_[MAX_SERVERS];   /* answers missed in a row */
static int nhs_, hstarted_;
static pthread_cond_t hcv = PTHREAD_COND_INITIALIZER;

static void *helper_thread(void *arg)
{
    (void)arg;
    for (;;) {
        sleep(1);
        pthread_mutex_lock(&hmu);
        for (;;) {   /* nobody is looking at a helper: wait until someone does */
            int want = 0;
            for (int i = 0; i < nhs_; i++) want |= now_ms() - hs_[i].wanted < 10000;
            if (want) break;
            pthread_cond_wait(&hcv, &hmu);
        }
        pthread_mutex_unlock(&hmu);
        for (int i = 0; ; i++) {
            pthread_mutex_lock(&hmu);
            if (i >= nhs_) { pthread_mutex_unlock(&hmu); break; }
            int due = now_ms() - hs_[i].wanted < 10000 && now_ms() - hs_[i].fetched > (hmiss_[i] > 2 && net_up() ? 20000 : 4000);
            Server s = hs_[i].srv;
            if (due) hs_[i].fetched = now_ms();
            pthread_mutex_unlock(&hmu);
            if (!due) continue;
            HelperStatus h;
            char err[200] = "";
            Server was = s;
            int rc = helper_status_now(&s, &h, err, sizeof err);
            if (rc && net_fail_ == NF_UNREACHED && helper_refind(&s)) rc = helper_status_now(&s, &h, err, sizeof err);
            if (rc) { memset(&h, 0, sizeof h); COPY(h.err, err); h.offline = net_fail_ == NF_OFFLINE; }
            pthread_mutex_lock(&hmu);
            if (i < nhs_ && !strcmp(hs_[i].srv.url, was.url)) {
                hs_[i].st = h;
                hmiss_[i] = rc ? hmiss_[i] + 1 : 0;
                hs_[i].fetched = now_ms();
                COPY(hs_[i].srv.url, s.url);
            }
            pthread_mutex_unlock(&hmu);
        }
    }
    return NULL;
}

void helper_status(const Server *s, HelperStatus *out)
{
    pthread_mutex_lock(&hmu);
    if (!hstarted_) {
        pthread_t t;
        pthread_create(&t, NULL, helper_thread, NULL);
        pthread_detach(t);
        hstarted_ = 1;
    }
    int at = -1;
    for (int i = 0; i < nhs_; i++) if (!strcmp(hs_[i].srv.url, s->url) && !strcmp(hs_[i].srv.user, s->user)) at = i;
    if (at < 0 && nhs_ < MAX_SERVERS) { at = nhs_++; memset(&hs_[at], 0, sizeof hs_[at]); hs_[at].srv = *s; }
    if (at >= 0) { hs_[at].wanted = now_ms(); pthread_cond_signal(&hcv); *out = hs_[at].st; }
    else memset(out, 0, sizeof *out);
    pthread_mutex_unlock(&hmu);
}

/* What the person sees while the helper gets a song ready. */
static pthread_mutex_t nmu = PTHREAD_MUTEX_INITIALIZER;
static char note_[200];

static void set_note(const char *s)
{
    pthread_mutex_lock(&nmu);
    COPY(note_, s);
    pthread_mutex_unlock(&nmu);
}

void remote_fetch_note(char *out, int cap)
{
    pthread_mutex_lock(&nmu);
    snprintf(out, (size_t)cap, "%s", note_);
    pthread_mutex_unlock(&nmu);
}

/* Asks the helper to get a song ready (download it, cut the non-music
 * parts) and waits until it is. note: show progress (the song is playing).
 * Returns 0 when the file can be fetched. */
/* ---- Sleeve Helper on this Kindle: helper/run.sh, on 127.0.0.1:4542 ---- */

#define LOCAL_HELPER_PID "/var/tmp/sleeve-helper.pid"

int local_helper_installed(void)
{
    char p[600];
    snprintf(p, sizeof p, "%s/helper/run.sh", app_dir());
    return access(p, R_OK) == 0;
}

int local_helper_is(const Server *s)
{
    return s->type == SRV_HELPER && !strncmp(s->url, LOCAL_HELPER_URL, strlen(LOCAL_HELPER_URL));
}

static int local_helper_answers(void)
{
    char err[200];
    Sink k = { .max = 1 << 16 };
    long st = http(LOCAL_HELPER_URL "/sleeve/info", NULL, NULL, &k, 3, err, sizeof err);
    free(k.buf);
    return st == 200;
}

static pthread_mutex_t lh_mu = PTHREAD_MUTEX_INITIALIZER;

/* Starts the helper if it isn't running, then waits for it (Python takes a while). */
int local_helper_ensure(int wait_ms)
{
    if (!local_helper_installed()) return -1;
    pthread_mutex_lock(&lh_mu);
    if (local_helper_answers()) { pthread_mutex_unlock(&lh_mu); return 0; }
    char *pidtxt = NULL;
    int pid = 0;
    if (!read_file(LOCAL_HELPER_PID, &pidtxt, NULL)) { pid = atoi(pidtxt); free(pidtxt); }
    if (pid <= 0 || kill(pid, 0)) {
        char run[600];
        snprintf(run, sizeof run, "%s/helper/run.sh", app_dir());
        pid_t c = fork();
        if (c == 0) {
            setsid();
            for (int fd = 3; fd < 256; fd++) close(fd);
            execl("/bin/sh", "sh", run, (char *)NULL);
            _exit(127);
        }
        if (c > 0) {
            FILE *f = fopen(LOCAL_HELPER_PID, "w");
            if (f) { fprintf(f, "%d\n", (int)c); fclose(f); }
            logmsg("helper: started on this Kindle (pid %d)", (int)c);
        }
    }
    int rc = -1;
    for (double end = now_ms() + wait_ms; now_ms() < end; ) {
        if (local_helper_answers()) { rc = 0; break; }
        usleep(1000 * 1000);
    }
    pthread_mutex_unlock(&lh_mu);
    return rc;
}

void local_helper_stop(void)
{
    char *pidtxt = NULL;
    if (read_file(LOCAL_HELPER_PID, &pidtxt, NULL)) return;
    int pid = atoi(pidtxt);
    free(pidtxt);
    if (pid > 0) kill(-pid, SIGTERM);   /* its process group: sh and python */
    unlink(LOCAL_HELPER_PID);
}

/* Starts the helper and pairs with it, using the code in its own settings. */
int local_helper_pair(Server *out, char *err, int cap)
{
    if (!local_helper_installed()) { snprintf(err, (size_t)cap, "Sleeve Helper isn't on this Kindle"); return -1; }
    if (local_helper_ensure(120000)) { snprintf(err, (size_t)cap, "Sleeve Helper didn't start"); return -1; }
    char *txt = NULL;
    if (read_file("/mnt/us/.sleeve/helper/settings.json", &txt, NULL)) { snprintf(err, (size_t)cap, "Couldn't read the helper's settings"); return -1; }
    cJSON *j = cJSON_Parse(txt);
    free(txt);
    char code[16];
    COPY(code, jstr(j, "pair_code"));
    cJSON_Delete(j);
    if (!code[0]) { snprintf(err, (size_t)cap, "The helper has no pairing code yet"); return -1; }
    if (remote_helper_pair(LOCAL_HELPER_URL, code, out, err, cap)) return -1;
    snprintf(out->name, sizeof out->name, "This Kindle");
    return 0;
}

static pthread_mutex_t share_mu = PTHREAD_MUTEX_INITIALIZER;
static PhoneShare share_;
static int share_gen_;

static void share_firewall(int open)
{
#ifndef SLEEVE_HOST
    char cmd[200];
    if (open)
        snprintf(cmd, sizeof cmd, "iptables -C INPUT -p tcp --dport 4542 -j ACCEPT 2>/dev/null || "
                                  "iptables -I INPUT -p tcp --dport 4542 -j ACCEPT 2>/dev/null");
    else
        snprintf(cmd, sizeof cmd, "iptables -D INPUT -p tcp --dport 4542 -j ACCEPT 2>/dev/null");
    if (system(cmd)) { /* no rule to remove, or no iptables: nothing to do */ }
#else
    (void)open;
#endif
}

static void wifi_ip(char *out, size_t cap)
{
    struct ifaddrs *ifa, *i;
    out[0] = 0;
    if (getifaddrs(&ifa)) return;
    for (int pass = 0; pass < 2 && !out[0]; pass++)
        for (i = ifa; i; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK)) continue;
            if (pass == 0 && strcmp(i->ifa_name, "wlan0")) continue;
            inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, cap);
            break;
        }
    freeifaddrs(ifa);
}

static void *share_thread(void *arg)
{
    int gen = (int)(intptr_t)arg;
    PhoneShare r = { 0 };
    char ip[64], key[16] = "", *txt = NULL;
    if (local_helper_ensure(120000)) snprintf(r.err, sizeof r.err, "Sleeve Helper didn't start");
    else if (read_file("/mnt/us/.sleeve/helper/settings.json", &txt, NULL) == 0) {
        cJSON *j = cJSON_Parse(txt);
        COPY(key, jstr(j, "phone_key"));
        cJSON_Delete(j);
        free(txt);
    }
    wifi_ip(ip, sizeof ip);
    if (!r.err[0] && !key[0]) snprintf(r.err, sizeof r.err, "Update the helper first");
    else if (!r.err[0] && !ip[0]) snprintf(r.err, sizeof r.err, "Wi-Fi is off");
    pthread_mutex_lock(&share_mu);
    if (gen == share_gen_) {
        if (!r.err[0]) {
            share_firewall(1);
            snprintf(r.url, sizeof r.url, "http://%s:4542/?key=%s", ip, key);
            r.ok = 1;
        }
        share_ = r;
    }
    pthread_mutex_unlock(&share_mu);
    return NULL;
}

void local_helper_share(int on)
{
    pthread_mutex_lock(&share_mu);
    share_gen_++;
    int was = share_.ok;
    memset(&share_, 0, sizeof share_);
    share_.busy = on;
    pthread_mutex_unlock(&share_mu);
    if (was || !on) share_firewall(0);
    if (!on) return;
    pthread_t t;
    if (pthread_create(&t, NULL, share_thread, (void *)(intptr_t)share_gen_) == 0) pthread_detach(t);
    else { pthread_mutex_lock(&share_mu); share_.busy = 0; snprintf(share_.err, sizeof share_.err, "Couldn't start"); pthread_mutex_unlock(&share_mu); }
}

void local_helper_share_status(PhoneShare *out)
{
    pthread_mutex_lock(&share_mu);
    *out = share_;
    pthread_mutex_unlock(&share_mu);
}

/* What a ready song comes with: the file itself when the helper runs on
 * this Kindle, and the parts to skip ("start end" lines) when it couldn't cut them. */
typedef struct { char file[600]; char skip[600]; } Prepared;

static int helper_prepare(Server *s, const char *id, volatile int *cancel, int note, char *err, int cap,
                          Prepared *pr)
{
    char u[1400];
    if (pr) pr->file[0] = pr->skip[0] = 0;
    if (local_helper_is(s)) local_helper_ensure(90000);
    helper_url(s, u, sizeof u, "prepare", "id=%s%s", esc(id), note ? "" : "&soon=1");
    double give_up = now_ms() + 30 * 60 * 1000.0;
    int rc = -1, answered = 0, misses = 0;
    while (!(cancel && *cancel) && now_ms() < give_up) {
        cJSON *j = helper_json(u, NULL, err, cap);
        if (!j) {
            int why = net_fail_;
            if (why == NF_NONE || why == NF_OTHER) break;   /* it answered, with a no */
            if (why == NF_UNREACHED && helper_refind(s)) {
                helper_url(s, u, sizeof u, "prepare", "id=%s%s", esc(id), note ? "" : "&soon=1");
                continue;
            }
            /* it was working on the song: give it a minute to come back */
            if (++misses > (answered ? 6 : why == NF_OFFLINE)) break;
            if (note) set_note(why == NF_OFFLINE ? "Waiting for Wi-Fi" : "Reconnecting");
            if (why == NF_OFFLINE) { if (!net_wait(note ? 25 : 60, cancel)) break; }
            else nap(1000 * misses, cancel);
            continue;
        }
        answered = 1;
        misses = 0;
        char state[24], text[160];
        COPY(state, jstr(j, "state"));
        COPY(text, jstr(j, "text"));
        if (!strcmp(state, "failed")) COPY(text, jstr(j, "error"));
        if (pr && !strcmp(state, "ready")) {
            COPY(pr->file, jstr(j, "file"));
            size_t n = 0;
            const cJSON *seg;
            cJSON_ArrayForEach(seg, cJSON_GetObjectItemCaseSensitive(j, "skip")) {
                double a = cJSON_GetArrayItem(seg, 0) ? cJSON_GetArrayItem(seg, 0)->valuedouble : 0;
                double b = cJSON_GetArrayItem(seg, 1) ? cJSON_GetArrayItem(seg, 1)->valuedouble : 0;
                if (b > a && n + 32 < sizeof pr->skip) n += (size_t)snprintf(pr->skip + n, sizeof pr->skip - n, "%.2f %.2f\n", a, b);
            }
        }
        cJSON_Delete(j);
        if (!strcmp(state, "ready")) { rc = 0; break; }
        if (!strcmp(state, "failed")) { snprintf(err, (size_t)cap, "%s", text[0] ? text : "The helper couldn't get this song"); break; }
        if (note) {
            char n[200];
            snprintf(n, sizeof n, "%.60s: %s", s->name, text);
            set_note(n);
        }
        usleep(note ? 800 * 1000 : 2000 * 1000);
    }
    if (rc && cancel && *cancel) snprintf(err, (size_t)cap, "Stopped");
    else if (rc && now_ms() >= give_up) snprintf(err, (size_t)cap, "The song took too long");
    if (note) set_note("");
    return rc;
}

/* ===================================================================== */
/* Albums and tracks                                                       */
/* ===================================================================== */

/* What Sleeve plays as it comes (Plex: original files only, else unplayable);
 * Jellyfin/Emby/Subsonic fetch anything else as MP3. */
static int playable(const char *container, const char *codec, char *ext)
{
    char c[64];
    snprintf(c, sizeof c, "%s", container);
    for (char *p = c; *p; p++) *p = (char)(*p | 32);
    if (!strcmp(c, "mp3") || !strcmp(c, "flac") || !strcmp(c, "wav") || !strcmp(c, "opus") || !strcmp(c, "aac")) {
        strcpy(ext, c);
        return 1;
    }
    if (!strcmp(c, "ogg") || !strcmp(c, "oga")) {
        strcpy(ext, !strcasecmp(codec, "opus") ? "opus" : "ogg");
        return !codec[0] || !strcasecmp(codec, "vorbis") || !strcasecmp(codec, "opus");
    }
    if (strstr(c, "m4a") || strstr(c, "mp4") || strstr(c, "m4b") || strstr(c, "mov")) {
        strcpy(ext, strstr(c, "m4b") ? "m4b" : "m4a");
        return !codec[0] || !strcasecmp(codec, "aac");   /* ALAC needs converting */
    }
    return 0;
}

/* Where a song comes from, and whether Sleeve plays it as is. */
static void jf_source(const Server *s, const cJSON *it, RTrack *t)
{
    const cJSON *ms = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "MediaSources"), 0);
    const char *codec = "";
    const cJSON *st;
    cJSON_ArrayForEach(st, cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams"))
        if (!strcmp(jstr(st, "Type"), "Audio")) { codec = jstr(st, "Codec"); break; }
    const char *cont = *jstr(ms, "Container") ? jstr(ms, "Container") : jstr(it, "Container");
    t->playable = 1;
    double kbps = jnum(ms, "Bitrate") / 1000;
    if (playable(cont, codec, t->ext) && !(s->rate && (!kbps || kbps > s->rate * 1.1)))
        snprintf(t->src, sizeof t->src, "%s/Audio/%s/stream?static=true", s->url, t->id);
    else {
        t->transcode = 1;
        strcpy(t->ext, "mp3");
        snprintf(t->src, sizeof t->src, "%s/Audio/%s/stream.mp3?AudioCodec=mp3&AudioBitRate=%d", s->url, t->id,
                 (s->rate ? s->rate : 256) * 1000);
    }
}

static void sub_source(const Server *s, const cJSON *it, RTrack *t)
{
    t->playable = 1;
    /* lossless in an .m4a is ALAC; ask for MP3 then */
    const char *suffix = jstr(it, "suffix");
    int alac = !strcasecmp(suffix, "m4a") && jnum(it, "bitRate") > 500;
    char u[1600];
    double kbps = jnum(it, "bitRate");
    int big = s->type == SRV_SUBSONIC && s->rate && (!kbps || kbps > s->rate * 1.1);
    if (!alac && !big && playable(suffix, "", t->ext)) sub_url(s, u, sizeof u, "stream", "id=%s&format=raw", esc(t->id));
    else {
        t->transcode = 1;
        strcpy(t->ext, "mp3");
        sub_url(s, u, sizeof u, "stream", "id=%s&format=mp3&maxBitRate=%d", esc(t->id), s->rate ? s->rate : 256);
    }
    COPY(t->src, u);
}

static void plex_source(const Server *s, const cJSON *it, RTrack *t)
{
    const cJSON *m = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Media"), 0);
    const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(m, "Part"), 0);
    const char *cont = *jstr(p, "container") ? jstr(p, "container") : jstr(m, "container");
    t->playable = playable(cont, jstr(m, "audioCodec"), t->ext);   /* Plex: original files only */
    snprintf(t->src, sizeof t->src, "%s%s?download=1", s->url, jstr(p, "key"));
}

/* One song's source, asked for when it is about to play. */
static int track_source(const Server *s, const char *id, RTrack *t, char *err, int cap)
{
    char url[1200];
    Hdr H;
    memset(t, 0, sizeof *t);
    COPY(t->id, id);
    cJSON *j;
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        snprintf(url, sizeof url, "%s/Users/%s/Items/%s?Fields=MediaSources", s->url, s->uid, id);
        if (!(j = get_json(url, headers_for(s, &H), NULL, err, cap))) return -1;
        jf_source(s, j, t);
    } else if (IS_SUB(s)) {
        if (!(j = sub_get(s, "getSong", err, cap, "id=%s", esc(id)))) return -1;
        sub_source(s, jget(j, "subsonic-response.song"), t);
    } else {
        snprintf(url, sizeof url, "%s/library/metadata/%s", s->url, id);
        if (!(j = get_json(url, headers_for(s, &H), NULL, err, cap))) return -1;
        const cJSON *it = cJSON_GetArrayItem(jget(j, "MediaContainer.Metadata"), 0);
        if (!it) { cJSON_Delete(j); snprintf(err, (size_t)cap, "The server no longer has this song"); return -1; }
        plex_source(s, it, t);
    }
    cJSON_Delete(j);
    if (!t->playable) { snprintf(err, (size_t)cap, "Sleeve can't play this song's format"); return -1; }
    return 0;
}

int remote_albums(const Server *s, const char *query, int offset, int count, RAlbum *out, int *n, int *total,
                  char *err, int cap)
{
    char url[2000];
    Hdr H;
    *n = *total = 0;
    int searching = query && query[0];
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        char q[700] = "";
        if (searching) snprintf(q, sizeof q, "&SearchTerm=%s", esc(query));
        snprintf(url, sizeof url, "%s/Users/%s/Items?IncludeItemTypes=MusicAlbum&Recursive=true&SortBy=SortName"
                 "&SortOrder=Ascending&StartIndex=%d&Limit=%d&Fields=ChildCount,ProductionYear%s",
                 s->url, s->uid, offset, count, q);
        cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
        if (!j) return -1;
        *total = (int)jnum(j, "TotalRecordCount");
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
            if (*n >= count) break;
            RAlbum *a = &out[(*n)++];
            memset(a, 0, sizeof *a);
            COPY(a->id, jstr(it, "Id"));
            COPY(a->title, jstr(it, "Name"));
            const char *ar = jstr(it, "AlbumArtist");
            if (!ar[0]) { const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0); if (cJSON_IsString(aa)) ar = aa->valuestring; }
            COPY(a->artist, ar);
            a->year = (int)jnum(it, "ProductionYear");
            a->ntracks = (int)jnum(it, "ChildCount");
        }
        cJSON_Delete(j);
        return 0;
    }
    if (IS_SUB(s)) {
        cJSON *j = searching
                       ? sub_get(s, "search3", err, cap, "query=%s&artistCount=0&songCount=0&albumCount=%d&albumOffset=%d",
                                 esc(query), count, offset)
                       : sub_get(s, "getAlbumList2", err, cap, "type=alphabeticalByName&size=%d&offset=%d", count, offset);
        if (!j) return -1;
        const cJSON *list = jget(j, searching ? "subsonic-response.searchResult3.album" : "subsonic-response.albumList2.album");
        const cJSON *it;
        cJSON_ArrayForEach(it, list) {
            if (*n >= count) break;
            RAlbum *a = &out[(*n)++];
            memset(a, 0, sizeof *a);
            COPY(a->id, jstr(it, "id"));
            COPY(a->title, *jstr(it, "name") ? jstr(it, "name") : jstr(it, "title"));
            COPY(a->artist, jstr(it, "artist"));
            COPY(a->cover, jstr(it, "coverArt"));
            a->year = (int)jnum(it, "year");
            a->ntracks = (int)jnum(it, "songCount");
        }
        /* Subsonic gives no total: say there is more while pages come back full */
        *total = offset + *n + (*n == count ? 1 : 0);
        cJSON_Delete(j);
        return 0;
    }
    /* Plex */
    char q[700] = "";
    if (searching) snprintf(q, sizeof q, "&title=%s", esc(query));
    snprintf(url, sizeof url, "%s/library/sections/%s/all?type=9&sort=titleSort&X-Plex-Container-Start=%d"
             "&X-Plex-Container-Size=%d%s", s->url, s->uid, offset, count, q);
    cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
    if (!j) return -1;
    const cJSON *mc = jget(j, "MediaContainer");
    *total = (int)(jnum(mc, "totalSize") ? jnum(mc, "totalSize") : offset + jnum(mc, "size"));
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(mc, "Metadata")) {
        if (*n >= count) break;
        RAlbum *a = &out[(*n)++];
        memset(a, 0, sizeof *a);
        COPY(a->id, jstr(it, "ratingKey"));
        COPY(a->title, jstr(it, "title"));
        COPY(a->artist, jstr(it, "parentTitle"));
        COPY(a->cover, jstr(it, "thumb"));
        a->year = (int)jnum(it, "year");
        a->ntracks = (int)jnum(it, "leafCount");
    }
    cJSON_Delete(j);
    return 0;
}

int remote_tracks(const Server *s, const RAlbum *al, RTrack *out, int max, int *n, char *err, int cap)
{
    char url[1200];
    Hdr H;
    *n = 0;
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        snprintf(url, sizeof url, "%s/Users/%s/Items?ParentId=%s&IncludeItemTypes=Audio&Recursive=true"
                 "&SortBy=ParentIndexNumber,IndexNumber,SortName&Fields=MediaSources", s->url, s->uid, al->id);
        cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
        if (!j) return -1;
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
            if (*n >= max) break;
            RTrack *t = &out[(*n)++];
            memset(t, 0, sizeof *t);
            COPY(t->id, jstr(it, "Id"));
            COPY(t->title, jstr(it, "Name"));
            const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0);
            COPY(t->artist, cJSON_IsString(aa) ? aa->valuestring : jstr(it, "AlbumArtist"));
            t->track = (int)jnum(it, "IndexNumber");
            t->disc = (int)jnum(it, "ParentIndexNumber");
            t->dur = jnum(it, "RunTimeTicks") / 1e7;
            jf_source(s, it, t);
        }
        cJSON_Delete(j);
        return 0;
    }
    if (IS_SUB(s)) {
        cJSON *j = sub_get(s, "getAlbum", err, cap, "id=%s", esc(al->id));
        if (!j) return -1;
        const cJSON *it;
        cJSON_ArrayForEach(it, jget(j, "subsonic-response.album.song")) {
            if (*n >= max) break;
            RTrack *t = &out[(*n)++];
            memset(t, 0, sizeof *t);
            COPY(t->id, jstr(it, "id"));
            COPY(t->title, jstr(it, "title"));
            COPY(t->artist, jstr(it, "artist"));
            t->track = (int)jnum(it, "track");
            t->disc = (int)jnum(it, "discNumber");
            t->dur = jnum(it, "duration");
            sub_source(s, it, t);
        }
        cJSON_Delete(j);
        return 0;
    }
    snprintf(url, sizeof url, "%s/library/metadata/%s/children", s->url, al->id);
    cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
    if (!j) return -1;
    const cJSON *it;
    cJSON_ArrayForEach(it, jget(j, "MediaContainer.Metadata")) {
        if (*n >= max) break;
        RTrack *t = &out[(*n)++];
        memset(t, 0, sizeof *t);
        COPY(t->id, jstr(it, "ratingKey"));
        COPY(t->title, jstr(it, "title"));
        COPY(t->artist, *jstr(it, "originalTitle") ? jstr(it, "originalTitle") : jstr(it, "grandparentTitle"));
        t->track = (int)jnum(it, "index");
        t->disc = (int)jnum(it, "parentIndex");
        t->dur = jnum(it, "duration") / 1000;
        plex_source(s, it, t);
    }
    cJSON_Delete(j);
    return 0;
}

/* ===================================================================== */
/* Where downloads go                                                      */
/* ===================================================================== */

/* Names that work on any file system, FAT included. */
static void clean_name(char *out, size_t cap, const char *in, const char *fallback)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        out[n++] = c < 32 || strchr("<>:\"/\\|?*", c) ? '_' : (char)c;
    }
    out[n] = 0;
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) out[--n] = 0;
    char *s = out;
    while (*s == ' ' || *s == '.') s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    if (strlen(out) > 100) out[100] = 0;   /* keep paths short; cut at a UTF-8 boundary */
    for (n = strlen(out); n && ((unsigned char)out[n - 1] & 0xc0) == 0x80; ) out[--n] = 0;
    if (n && ((unsigned char)out[n - 1] & 0xc0) == 0xc0) out[--n] = 0;
    if (!out[0]) snprintf(out, cap, "%s", fallback);
}

void remote_album_dir(const Server *s, const RAlbum *al, char *out, int cap)
{
    char sv[120], ar[120], ti[120];
    clean_name(sv, sizeof sv, s->dir[0] ? s->dir : s->name, "Server");
    clean_name(ar, sizeof ar, al->artist, "Unknown artist");
    clean_name(ti, sizeof ti, al->title, "Unknown album");
    snprintf(out, (size_t)cap, "%s/%s/%s/%s", MUSIC_DIR, sv, ar, ti);
}

/* A marker in the folder notes how many songs arrived out of how many. */
int remote_album_state(const Server *s, const RAlbum *al)
{
    char dir[900], mk[960];
    remote_album_dir(s, al, dir, sizeof dir);
    snprintf(mk, sizeof mk, "%s/.sleeve-download", dir);
    FILE *f = fopen(mk, "r");
    if (!f) return 0;
    int got = 0, want = 1;
    if (fscanf(f, "%d %d", &got, &want) != 2) got = 0;
    fclose(f);
    return got >= want ? 2 : 1;
}

/* ===================================================================== */
/* Browse worker                                                           */
/* ===================================================================== */

static pthread_mutex_t bmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bcv = PTHREAD_COND_INITIALIZER;
static void submit(int kind, const Server *s);
static Browse B;
static struct { int kind, seq; Server srv; char pass[160], query[200]; int offset, count; RAlbum al; } req_;
static int req_seq_, started_;
static volatile int bcancel_;

static void *browse_thread(void *arg)
{
    (void)arg;
    int done_seq = 0;
    for (;;) {
        pthread_mutex_lock(&bmu);
        while (req_seq_ == done_seq) pthread_cond_wait(&bcv, &bmu);
        typeof(req_) r = req_;
        done_seq = req_seq_;
        bcancel_ = 0;
        pthread_mutex_unlock(&bmu);

        char err[200] = "";
        int ok = 0;
        Server srv = r.srv;
        RAlbum *albums = NULL;
        RTrack *tracks = NULL;
        int n = 0, total = 0;
        char pin[16] = "";
        int kind = r.kind;   /* a search for a helper may turn into a wait for its link */
        if (r.kind == RQ_LOGIN) ok = remote_login(&srv, r.pass, err, sizeof err) == 0;
        else if (r.kind == RQ_CHECK) ok = remote_check(&srv, err, sizeof err) == 0;
        else if (r.kind == RQ_LIBS) {
            RLib l[MAX_LIBS];
            int nl = remote_libs(&srv, l, MAX_LIBS, err, sizeof err);
            ok = nl > 0;
            if (!nl) snprintf(err, sizeof err, "No music libraries there");
            pthread_mutex_lock(&bmu);
            if (ok && req_seq_ == done_seq) { memcpy(B.libs, l, sizeof l); B.nlibs = nl; }
            pthread_mutex_unlock(&bmu);
        } else if (r.kind == RQ_OPTS) {
            HelperOpts o;
            ok = helper_opts(&srv, r.query[0] ? r.query : NULL, r.offset, &o, err, sizeof err) == 0;
            pthread_mutex_lock(&bmu);
            if (ok && req_seq_ == done_seq) { B.opts = o; remote_server_key(&srv, B.okey); }
            pthread_mutex_unlock(&bmu);
        } else if (r.kind == RQ_ALBUMS) {
            albums = calloc((size_t)r.count, sizeof *albums);
            ok = remote_albums(&srv, r.query, r.offset, r.count, albums, &n, &total, err, sizeof err) == 0;
        } else if (r.kind == RQ_TRACKS) {
            tracks = calloc(300, sizeof *tracks);
            ok = remote_tracks(&srv, &r.al, tracks, 300, &n, err, sizeof err) == 0;
        } else if (r.kind == RQ_DISCOVER) {
            HelperFound f[MAX_FOUND];
            int nf = remote_helper_discover(f, MAX_FOUND, 2500);
            pthread_mutex_lock(&bmu);
            if (req_seq_ == done_seq) { memcpy(B.found, f, sizeof f); B.nfound = nf; }
            pthread_mutex_unlock(&bmu);
            ok = 1;
        } else if (r.kind == RQ_PAIR) {
            ok = (!strcmp(r.query, "local") ? local_helper_pair(&srv, err, sizeof err)
                                            : remote_helper_pair(r.query, r.pass, &srv, err, sizeof err)) == 0;
        } else if (r.kind == RQ_FIND) {
            HelperFound f;
            LinkCode lc;
            ok = remote_helper_find(r.query, &f, err, sizeof err) == 0;
            if (ok && f.link) ok = remote_helper_link_start(&f, &lc, err, sizeof err) == 0;
            if (ok) {
                pthread_mutex_lock(&bmu);
                if (req_seq_ == done_seq) {
                    B.at = f;
                    if (f.link) { B.link = lc; B.kind = kind = RQ_LINK; B.gen++; }
                }
                pthread_mutex_unlock(&bmu);
            }
            if (ok && f.link) {   /* until somebody says yes in a browser */
                ok = 0;
                for (double end = now_ms() + lc.expires * 1000.0; now_ms() < end && !bcancel_ && req_seq_ == done_seq; ) {
                    nap(lc.interval * 1000, &bcancel_);
                    if (bcancel_) break;
                    err[0] = 0;
                    int c = remote_helper_link_poll(&f, &lc, &srv, err, sizeof err);
                    if (c == 1) { ok = 1; break; }
                    if (c < 0) break;
                }
                if (!ok && !err[0]) snprintf(err, sizeof err, "The code expired");
            }
        } else if (r.kind == RQ_PLEX_PIN) {
            long long id = 0;
            ok = remote_plex_pin(pin, sizeof pin, &id, err, sizeof err) == 0;
            if (ok) {
                pthread_mutex_lock(&bmu);
                if (req_seq_ == done_seq) { COPY(B.pin, pin); B.kind = RQ_PLEX_WAIT; B.gen++; }
                pthread_mutex_unlock(&bmu);
                /* wait for the code to be typed, up to 10 minutes */
                ok = 0;
                for (int i = 0; i < 300 && !bcancel_ && req_seq_ == done_seq; i++) {
                    sleep(2);
                    err[0] = 0;
                    int c = remote_plex_claim(id, &srv, err, sizeof err);
                    if (c == 1) { ok = 1; break; }
                    if (c < 0 && err[0] && !strstr(err, "answer")) break;
                }
                if (!ok && !err[0]) snprintf(err, sizeof err, "The code expired");
            }
        }
        pthread_mutex_lock(&bmu);
        if (req_seq_ == done_seq) {   /* nobody asked for something newer */
            if (r.kind == RQ_ALBUMS) {
                free(B.albums);
                B.albums = albums; B.nalbums = ok ? n : 0; B.total = total; B.offset = r.offset;
                snprintf(B.akey, sizeof B.akey, "%s|%s|%d", srv.url, r.query, r.offset);
                albums = NULL;
            } else if (r.kind == RQ_TRACKS) {
                free(B.tracks);
                B.tracks = tracks; B.ntracks = ok ? n : 0;
                snprintf(B.tkey, sizeof B.tkey, "%s|%s", srv.url, r.al.id);
                tracks = NULL;
            }
            B.srv = srv;
            B.ok = ok;
            B.busy = 0;
            COPY(B.err, ok ? "" : err);
            B.gen++;
        }
        pthread_mutex_unlock(&bmu);
        free(albums);
        free(tracks);
    }
    return NULL;
}

void browse_find(const char *address)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, address);
    pthread_mutex_unlock(&bmu);
    submit(RQ_FIND, NULL);
}

static void submit(int kind, const Server *s)
{
    pthread_mutex_lock(&bmu);
    if (!started_) {
        pthread_t t;
        pthread_create(&t, NULL, browse_thread, NULL);
        pthread_detach(t);
        started_ = 1;
    }
    req_.kind = kind;
    if (s) req_.srv = *s;
    req_seq_++;
    bcancel_ = 1;
    B.kind = kind;
    B.busy = 1;
    B.ok = 0;
    B.err[0] = 0;
    B.pin[0] = 0;
    pthread_cond_signal(&bcv);
    pthread_mutex_unlock(&bmu);
}

void browse_login(const Server *s, const char *password)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.pass, password);
    pthread_mutex_unlock(&bmu);
    submit(RQ_LOGIN, s);
}
void browse_albums(const Server *s, const char *query, int offset, int count)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, query ? query : "");
    req_.offset = offset;
    req_.count = count;
    pthread_mutex_unlock(&bmu);
    submit(RQ_ALBUMS, s);
}
void browse_tracks(const Server *s, const RAlbum *al)
{
    pthread_mutex_lock(&bmu);
    req_.al = *al;
    pthread_mutex_unlock(&bmu);
    submit(RQ_TRACKS, s);
}
void browse_check(const Server *s) { submit(RQ_CHECK, s); }
void browse_libs(const Server *s) { submit(RQ_LIBS, s); }
void browse_opts(const Server *s, const char *key, int value)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, key ? key : "");
    req_.offset = value;
    pthread_mutex_unlock(&bmu);
    submit(RQ_OPTS, s);
}
void browse_plex(void) { submit(RQ_PLEX_PIN, NULL); }
void browse_discover(void) { submit(RQ_DISCOVER, NULL); }
void browse_pair(const char *url, const char *code)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, url);
    COPY(req_.pass, code);
    pthread_mutex_unlock(&bmu);
    submit(RQ_PAIR, NULL);
}
void browse_cancel(void)
{
    pthread_mutex_lock(&bmu);
    if (B.busy) { req_seq_++; bcancel_ = 1; B.busy = 0; B.kind = RQ_NONE; B.gen++; }
    pthread_mutex_unlock(&bmu);
}
void browse_lock(Browse **b) { pthread_mutex_lock(&bmu); *b = &B; }
void browse_unlock(void) { pthread_mutex_unlock(&bmu); }

/* ===================================================================== */
/* Download worker                                                         */
/* ===================================================================== */

typedef struct Job { Server srv; RAlbum al; char pid[80]; struct Job *next; } Job;   /* pid: a playlist */
static pthread_mutex_t dmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dcv = PTHREAD_COND_INITIALIZER;
static Job *queue_;
static DownloadStatus D;
static volatile int dstop_;
static int dstarted_;

static void dl_progress(long long got, long long total)
{
    pthread_mutex_lock(&dmu);
    D.bytes = got;
    D.total = total;
    pthread_mutex_unlock(&dmu);
}

static void dl_note(const char *text)
{
    pthread_mutex_lock(&dmu);
    COPY(D.note, text);
    pthread_mutex_unlock(&dmu);
}

static int fetch_to(const Server *s, const char *url, const char *path, char *err, int cap)
{
    Hdr H;
    GetOpt o = { .cancel = &dstop_, .progress = dl_progress, .note = dl_note, .wait_s = 120 };
    return get_file(url, headers_for(s, &H), path, &o, err, cap);
}

void remote_cover_path(const char *key, const char *album_id, char *out, int cap);
static void cover_for(const Server *s, const RAlbum *al, const char *dir)
{
    char url[1600], path[1000], err[200];
    snprintf(path, sizeof path, "%s/cover.jpg", dir);
    struct stat st;
    if (!stat(path, &st)) return;
    char key[12], cached[400], *buf;
    size_t len;
    remote_server_key(s, key);
    remote_cover_path(key, al->id, cached, sizeof cached);
    if (!read_file(cached, &buf, &len)) {   /* the catalogue's copy will do */
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(buf, 1, len, f); fclose(f); }
        free(buf);
        return;
    }
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY)
        snprintf(url, sizeof url, "%s/Items/%s/Images/Primary?maxWidth=800&format=Jpg", s->url, al->id);
    else if (IS_SUB(s)) {
        if (!al->cover[0]) return;
        sub_url(s, url, sizeof url, "getCoverArt", "id=%s&size=800", esc(al->cover));
    } else {
        if (!al->cover[0]) return;
        snprintf(url, sizeof url, "%s/photo/:/transcode?width=800&height=800&minSize=1&format=jpeg&url=%s", s->url,
                 esc(al->cover));
    }
    if (fetch_to(s, url, path, err, sizeof err)) logmsg("remote: no cover for %s: %s", al->title, err);
}

/* A helper downloads the song first (on the computer, or on this Kindle);
 * the status line says so. */
static int dl_prepare(Server *s, const char *id, char *err, int cap)
{
    char n[160];
    snprintf(n, sizeof n, "Waiting for %s", s->name);
    dl_note(n);
    int rc = helper_prepare(s, id, &dstop_, 0, err, cap, NULL);
    dl_note("");
    return rc;
}

static void run_playlist_job(Job *j);

static void run_job(Job *j)
{
    if (j->pid[0]) { run_playlist_job(j); return; }
    char err[200] = "", dir[900];
    RTrack *t = calloc(300, sizeof *t);
    int n = 0;
    if (remote_tracks(&j->srv, &j->al, t, 300, &n, err, sizeof err)) {
        pthread_mutex_lock(&dmu);
        COPY(D.err, err);
        D.failed++;
        pthread_mutex_unlock(&dmu);
        free(t);
        return;
    }
    remote_album_dir(&j->srv, &j->al, dir, sizeof dir);
    mkdir_p(dir);
    cover_for(&j->srv, &j->al, dir);
    int multi_disc = 0;
    for (int i = 0; i < n; i++) if (t[i].disc > 1) multi_disc = 1;
    int got = 0, skipped = 0;
    for (int i = 0; i < n && !dstop_; i++) {
        pthread_mutex_lock(&dmu);
        D.track = i + 1;
        D.ntracks = n;
        D.bytes = D.total = 0;
        pthread_mutex_unlock(&dmu);
        if (!t[i].playable) { skipped++; continue; }
        char name[140], file[1100];
        clean_name(name, sizeof name, t[i].title, "Track");
        if (multi_disc) snprintf(file, sizeof file, "%s/%d-%02d %s.%s", dir, MAX(1, t[i].disc), t[i].track, name, t[i].ext);
        else snprintf(file, sizeof file, "%s/%02d %s.%s", dir, t[i].track ? t[i].track : i + 1, name, t[i].ext);
        struct stat st;
        if (!stat(file, &st) && st.st_size > 0) { got++; continue; }   /* from an earlier try */
        if ((j->srv.type == SRV_HELPER && dl_prepare(&j->srv, t[i].id, err, sizeof err)) ||
            fetch_to(&j->srv, t[i].src, file, err, sizeof err)) {
            logmsg("remote: %s: %s", t[i].title, err);
            pthread_mutex_lock(&dmu);
            COPY(D.err, err);
            D.failed++;
            pthread_mutex_unlock(&dmu);
            if (dstop_) break;
            continue;
        }
        got++;
    }
    char mk[960];
    snprintf(mk, sizeof mk, "%s/.sleeve-download", dir);
    FILE *f = fopen(mk, "w");
    if (f) { fprintf(f, "%d %d\n%s\n", got, n - skipped, j->al.id); fclose(f); }
    pthread_mutex_lock(&dmu);
    D.skipped += skipped;
    if (got) D.finished++;
    pthread_mutex_unlock(&dmu);
    free(t);
}

/* A playlist's songs go where an album download would put them, each in its own album's folder. */
static void run_playlist_job(Job *j)
{
    char err[200] = "";
    cJSON *x = sub_get(&j->srv, "getPlaylist", err, sizeof err, "id=%s", esc(j->pid));
    if (!x) {
        pthread_mutex_lock(&dmu);
        COPY(D.err, err);
        D.failed++;
        pthread_mutex_unlock(&dmu);
        return;
    }
    const cJSON *list = jget(x, "subsonic-response.playlist.entry");
    int n = cJSON_GetArraySize(list), got = 0, i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, list) {
        if (dstop_) break;
        i++;
        pthread_mutex_lock(&dmu);
        D.track = i;
        D.ntracks = n;
        D.bytes = D.total = 0;
        pthread_mutex_unlock(&dmu);
        RTrack t = { 0 };
        COPY(t.id, jstr(it, "id"));
        COPY(t.title, jstr(it, "title"));
        t.track = (int)jnum(it, "track");
        t.disc = (int)jnum(it, "discNumber");
        sub_source(&j->srv, it, &t);
        RAlbum al = { 0 };
        COPY(al.id, jstr(it, "albumId"));
        COPY(al.title, *jstr(it, "album") ? jstr(it, "album") : t.title);
        COPY(al.artist, *jstr(it, "displayAlbumArtist") ? jstr(it, "displayAlbumArtist") : jstr(it, "artist"));
        COPY(al.cover, jstr(it, "coverArt"));
        char dir[900], name[140], file[1100];
        remote_album_dir(&j->srv, &al, dir, sizeof dir);
        clean_name(name, sizeof name, t.title, "Track");
        if (t.disc > 1) snprintf(file, sizeof file, "%s/%d-%02d %s.%s", dir, t.disc, t.track, name, t.ext);
        else if (t.track) snprintf(file, sizeof file, "%s/%02d %s.%s", dir, t.track, name, t.ext);
        else snprintf(file, sizeof file, "%s/%s.%s", dir, name, t.ext);
        struct stat st;
        if (!stat(file, &st) && st.st_size > 0) { got++; continue; }
        mkdir_p(dir);
        cover_for(&j->srv, &al, dir);
        if ((j->srv.type == SRV_HELPER && dl_prepare(&j->srv, t.id, err, sizeof err)) ||
            fetch_to(&j->srv, t.src, file, err, sizeof err)) {
            logmsg("remote: %s: %s", t.title, err);
            pthread_mutex_lock(&dmu);
            COPY(D.err, err);
            D.failed++;
            pthread_mutex_unlock(&dmu);
            continue;
        }
        got++;
    }
    cJSON_Delete(x);
    pthread_mutex_lock(&dmu);
    if (got) D.finished++;
    pthread_mutex_unlock(&dmu);
}

static void *download_thread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&dmu);
        while (!queue_) pthread_cond_wait(&dcv, &dmu);
        Job *j = queue_;
        COPY(D.album, j->al.title);
        D.track = 0;
        D.ntracks = j->al.ntracks;
        pthread_mutex_unlock(&dmu);
        dstop_ = 0;
        run_job(j);
        pthread_mutex_lock(&dmu);
        queue_ = j->next;
        D.queued--;
        if (!D.queued) D.album[0] = 0;
        pthread_mutex_unlock(&dmu);
        free(j);
    }
    return NULL;
}

static void enqueue(const Server *s, const RAlbum *al, const char *pid);
void download_album(const Server *s, const RAlbum *al) { enqueue(s, al, NULL); }

void download_playlist(const Server *s, const char *pid, const char *name)
{
    RAlbum al = { 0 };
    COPY(al.id, pid);
    COPY(al.title, name);
    enqueue(s, &al, pid);
}

static void enqueue(const Server *s, const RAlbum *al, const char *pid)
{
    pthread_mutex_lock(&dmu);
    if (!dstarted_) {
        pthread_t t;
        pthread_create(&t, NULL, download_thread, NULL);
        pthread_detach(t);
        dstarted_ = 1;
    }
    Job *j = calloc(1, sizeof *j);
    j->srv = *s;
    j->al = *al;
    if (pid) COPY(j->pid, pid);
    Job **p = &queue_;
    while (*p) p = &(*p)->next;
    *p = j;
    if (!D.queued) { D.skipped = D.failed = 0; D.err[0] = 0; }
    D.queued++;
    pthread_cond_signal(&dcv);
    pthread_mutex_unlock(&dmu);
}

int download_queued(const Server *s, const RAlbum *al)
{
    pthread_mutex_lock(&dmu);
    int q = 0;
    for (Job *j = queue_; j; j = j->next)
        if (!strcmp(j->al.id, al->id) && !strcmp(j->srv.url, s->url)) q = j == queue_ ? 2 : 1;
    pthread_mutex_unlock(&dmu);
    return q;
}

void download_status(DownloadStatus *out)
{
    pthread_mutex_lock(&dmu);
    *out = D;
    pthread_mutex_unlock(&dmu);
}

void download_stop(void)
{
    pthread_mutex_lock(&dmu);
    if (queue_) {   /* keep the album in progress; the thread drops it when the file aborts */
        Job *rest = queue_->next;
        queue_->next = NULL;
        while (rest) { Job *n = rest->next; free(rest); rest = n; D.queued--; }
    }
    dstop_ = 1;
    pthread_mutex_unlock(&dmu);
}

/* ===================================================================== */
/* The catalogue                                                           */
/* ===================================================================== */

void remote_server_key(const Server *s, char out[12])
{
    if (s->key[0]) { snprintf(out, 12, "%s", s->key); return; }
    char src[400];
    snprintf(src, sizeof src, "%s|%s|%d", s->url, s->user, s->type);
    snprintf(out, 12, "%08x", fnv1a(src));
}

int remote_server_for(const char *key, Server *out)
{
    Server sv[MAX_SERVERS];
    int n = servers_load(sv, MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        char k[12];
        remote_server_key(&sv[i], k);
        if (!strcmp(k, key)) { *out = sv[i]; return 0; }
    }
    return -1;
}

int remote_parse_path(const char *path, char key[12], char *id, int idcap)
{
    if (strncmp(path, "srv:", 4)) return -1;
    const char *slash = strchr(path + 4, '/');
    if (!slash || slash - path - 4 >= 12) return -1;
    snprintf(key, 12, "%.*s", (int)(slash - path - 4), path + 4);
    snprintf(id, (size_t)idcap, "%s", slash + 1);
    return 0;
}

static void safe_id(char *out, size_t cap, const char *id)
{
    size_t n = 0;
    for (; *id && n + 1 < cap; id++) out[n++] = isalnum((unsigned char)*id) || *id == '-' || *id == '_' ? *id : '_';
    out[n] = 0;
}

void remote_cover_path(const char *key, const char *album_id, char *out, int cap)
{
    char a[100];
    safe_id(a, sizeof a, album_id);
    snprintf(out, (size_t)cap, "%s/covers/%s-%s.jpg", REMOTE_DIR, key, a);
}

static void tsv_field(FILE *f, const char *s, int last)
{
    for (; *s; s++) fputc(*s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s, f);
    fputc(last ? '\n' : '\t', f);
}

typedef struct { char id[80], cover[200]; } CoverJob;

/* A song's first genre: Jellyfin/Emby "Genres": ["Rock"], Subsonic "genre":
 * "Rock" (OpenSubsonic also "genres": [{"name"}]), Plex "Genre": [{"tag"}]. */
static const char *first_genre(const cJSON *it)
{
    const cJSON *g = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Genres"), 0);
    if (cJSON_IsString(g) && g->valuestring) return g->valuestring;
    if (*jstr(it, "genre")) return jstr(it, "genre");
    g = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "genres"), 0);
    if (*jstr(g, "name")) return jstr(g, "name");
    return jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Genre"), 0), "tag");
}

/* Writes one catalogue line; notes the album's cover for later. */
static void cat_line(FILE *f, const char *id, const char *album_id, const char *cover, const char *title,
                     const char *artist, const char *album, const char *albumartist, int year, int track, int disc,
                     double dur, const char *genre, CoverJob **cv, int *ncv, int *ccv)
{
    tsv_field(f, id, 0);
    tsv_field(f, album_id, 0);
    tsv_field(f, cover, 0);
    tsv_field(f, title, 0);
    tsv_field(f, artist, 0);
    tsv_field(f, album, 0);
    tsv_field(f, albumartist, 0);
    fprintf(f, "%d\t%d\t%d\t%.2f\t", year, track, disc, dur);
    tsv_field(f, genre ? genre : "", 1);
    if (!album_id[0] || (*ncv && !strcmp((*cv)[*ncv - 1].id, album_id))) return;
    for (int i = *ncv - 1; i >= 0 && i >= *ncv - 50; i--) if (!strcmp((*cv)[i].id, album_id)) return;
    CoverJob j;
    COPY(j.id, album_id);
    COPY(j.cover, cover);
    PUSH(*cv, *ncv, *ccv, j);
}

static void sync_note(const char *text);
static int helper_lists(const Server *s, const char *key, volatile int *cancel, CoverJob **cv, int *ncv, int *ccv,
                        char *err, int cap);

/* A helper first reads your services afresh; this waits for it, saying what it is doing. */
static void helper_deep_sync(const Server *s, volatile int *cancel, void (*progress)(int, int, int))
{
    char err[200] = "";
    if (helper_sync_now(s, err, sizeof err)) return;
    double give_up = now_ms() + 20 * 60 * 1000.0;
    sleep(1);
    while (!*cancel && now_ms() < give_up) {
        HelperStatus h;
        if (helper_status_now(s, &h, err, sizeof err) || !h.syncing) break;
        char n[200];
        snprintf(n, sizeof n, "%s\xe2\x80\xa6", h.sync_text[0] ? h.sync_text : "Syncing your services");
        sync_note(n);
        if (progress) progress(2, 0, 0);
        sleep(2);
    }
    sync_note("");
}

static int sync_deep_;   /* set by the sync thread for the server it is on */

int remote_sync(const Server *s, volatile int *cancel, void (*progress)(int phase, int done, int total),
                char *err, int cap)
{
    if (local_helper_is(s) && !sync_deep_ && !local_helper_answers()) return 0;   /* not woken just for a routine sync */
    if (local_helper_is(s) && local_helper_ensure(120000)) {
        snprintf(err, (size_t)cap, "Sleeve Helper didn't start");
        return -1;
    }
    if (s->type == SRV_HELPER && sync_deep_) helper_deep_sync(s, cancel, progress);
    char key[12], path[400], tmp[420];
    remote_server_key(s, key);
    mkdir_p(REMOTE_DIR "/covers");
    snprintf(path, sizeof path, "%s/%s.tsv", REMOTE_DIR, key);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { snprintf(err, (size_t)cap, "Couldn't write the catalogue"); return -1; }
    CoverJob *cv = NULL;
    int ncv = 0, ccv = 0, count = 0, total = 0, rc = 0;
    const int page = 500;
    Hdr H;
    char url[1600], only[300] = "";
    if (s->lib[0] && s->type != SRV_PLEX && s->type != SRV_HELPER)
        snprintf(only, sizeof only, IS_SUB(s) ? "&musicFolderId=%s" : "&ParentId=%s", esc(s->lib));

    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        for (int off = 0; !*cancel; off += page) {
            snprintf(url, sizeof url, "%s/Users/%s/Items?IncludeItemTypes=Audio&Recursive=true&SortBy=Album,ParentIndexNumber,"
                     "IndexNumber&StartIndex=%d&Limit=%d&Fields=ProductionYear,Genres%s", s->url, s->uid, off, page, only);
            cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
            if (!j) { rc = -1; break; }
            total = (int)jnum(j, "TotalRecordCount");
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
                const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0);
                const char *aid = jstr(it, "AlbumId");
                cat_line(f, jstr(it, "Id"), aid, *jstr(it, "AlbumPrimaryImageTag") ? aid : "", jstr(it, "Name"),
                         cJSON_IsString(aa) ? aa->valuestring : "", jstr(it, "Album"), jstr(it, "AlbumArtist"),
                         (int)jnum(it, "ProductionYear"), (int)jnum(it, "IndexNumber"), (int)jnum(it, "ParentIndexNumber"),
                         jnum(it, "RunTimeTicks") / 1e7, first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, total);
            if (got < page || count >= total) break;
        }
    } else if (IS_SUB(s)) {
        /* album artists and years come with the albums; songs then page in by search */
        typedef struct { char id[80], artist[160]; int year; } AlbInfo;
        AlbInfo *al = NULL;
        int nal = 0, cal = 0;
        for (int off = 0; !*cancel && !rc; off += page) {
            cJSON *j = sub_get(s, "getAlbumList2", err, cap, "type=alphabeticalByName&size=%d&offset=%d%s", page, off, only);
            if (!j) { rc = -1; break; }
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, jget(j, "subsonic-response.albumList2.album")) {
                AlbInfo a;
                COPY(a.id, jstr(it, "id"));
                COPY(a.artist, jstr(it, "artist"));
                a.year = (int)jnum(it, "year");
                PUSH(al, nal, cal, a);
                got++;
            }
            cJSON_Delete(j);
            if (got < page) break;
        }
        for (int off = 0; !*cancel && !rc; off += page) {
            cJSON *j = sub_get(s, "search3", err, cap, "query=&artistCount=0&albumCount=0&songCount=%d&songOffset=%d%s", page, off, only);
            if (!j) { rc = -1; break; }
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, jget(j, "subsonic-response.searchResult3.song")) {
                const char *aid = jstr(it, "albumId");
                const char *aart = "";
                int year = (int)jnum(it, "year");
                for (int k = 0; k < nal; k++)
                    if (!strcmp(al[k].id, aid)) { aart = al[k].artist; if (!year) year = al[k].year; break; }
                cat_line(f, jstr(it, "id"), aid, aid[0] ? aid : jstr(it, "coverArt"), jstr(it, "title"), jstr(it, "artist"),
                         jstr(it, "album"), aart, year, (int)jnum(it, "track"), (int)jnum(it, "discNumber"),
                         jnum(it, "duration"), first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, 0);
            if (got < page) break;
        }
        free(al);
        if (!rc && !*cancel && s->type == SRV_HELPER) rc = helper_lists(s, key, cancel, &cv, &ncv, &ccv, err, cap);
    } else {
        for (int off = 0; !*cancel; off += page) {
            snprintf(url, sizeof url, "%s/library/sections/%s/all?type=10&sort=album,index&X-Plex-Container-Start=%d"
                     "&X-Plex-Container-Size=%d", s->url, s->uid, off, page);
            cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
            if (!j) { rc = -1; break; }
            const cJSON *mc = jget(j, "MediaContainer");
            total = (int)jnum(mc, "totalSize");
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(mc, "Metadata")) {
                cat_line(f, jstr(it, "ratingKey"), jstr(it, "parentRatingKey"), jstr(it, "parentThumb"), jstr(it, "title"),
                         *jstr(it, "originalTitle") ? jstr(it, "originalTitle") : jstr(it, "grandparentTitle"),
                         jstr(it, "parentTitle"), jstr(it, "grandparentTitle"),
                         (int)(jnum(it, "parentYear") ? jnum(it, "parentYear") : jnum(it, "year")), (int)jnum(it, "index"),
                         (int)jnum(it, "parentIndex"), jnum(it, "duration") / 1000, first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, total);
            if (got < page || (total && count >= total)) break;
        }
    }
    if (rc || *cancel) { fclose(f); unlink(tmp); }
    else if (commit_file(f, tmp, path)) { rc = -1; snprintf(err, (size_t)cap, "The Kindle's storage is full"); }
    if (rc || *cancel) {
        free(cv);
        if (*cancel && !rc) snprintf(err, (size_t)cap, "Stopped");
        return -1;
    }
    logmsg("remote: %s: %d songs, %d albums", s->name, count, ncv);

    /* covers: small ones, only those not here yet */
    for (int i = 0; i < ncv && !*cancel; i++) {
        char cp[400], e2[200];
        remote_cover_path(key, cv[i].id, cp, sizeof cp);
        struct stat st;
        if (!cv[i].cover[0] || !stat(cp, &st)) continue;
        if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY)
            snprintf(url, sizeof url, "%s/Items/%s/Images/Primary?maxWidth=500&format=Jpg", s->url, cv[i].cover);
        else if (IS_SUB(s)) sub_url(s, url, sizeof url, "getCoverArt", "id=%s&size=500", esc(cv[i].cover));
        else snprintf(url, sizeof url, "%s/photo/:/transcode?width=500&height=500&minSize=1&format=jpeg&url=%s", s->url,
                      esc(cv[i].cover));
        GetOpt o = { .cancel = cancel, .wait_s = 20 };
        if (get_file(url, headers_for(s, &H), cp, &o, e2, sizeof e2) && net_fail_ == NF_OFFLINE) break;   /* the next sync gets the rest */
        if (progress) progress(1, i + 1, ncv);
    }
    free(cv);
    return 0;
}

/* The helper's playlists (liked songs, playlists, suggestions). Their songs
 * that aren't in the library go into <key>.extra.tsv so they still play. */
static int helper_lists(const Server *s, const char *key, volatile int *cancel, CoverJob **cv, int *ncv, int *ccv,
                        char *err, int cap)
{
    char lp[400], lt[420], xp[400], xt[420];
    snprintf(lp, sizeof lp, "%s/%s.lists", REMOTE_DIR, key);
    snprintf(xp, sizeof xp, "%s/%s.extra.tsv", REMOTE_DIR, key);
    snprintf(lt, sizeof lt, "%s.tmp", lp);
    snprintf(xt, sizeof xt, "%s.tmp", xp);
    cJSON *j = sub_get(s, "getPlaylists", err, cap, NULL);
    if (!j) return -1;
    FILE *L = fopen(lt, "w"), *X = fopen(xt, "w");
    if (!L || !X) {
        if (L) fclose(L);
        if (X) fclose(X);
        cJSON_Delete(j);
        snprintf(err, (size_t)cap, "Couldn't write the playlists");
        return -1;
    }
    uint32_t *seen = NULL;
    int nseen = 0, cseen = 0, rc = 0;
    const cJSON *pl;
    cJSON_ArrayForEach(pl, jget(j, "subsonic-response.playlists.playlist")) {
        if (*cancel) break;
        const cJSON *sl = cJSON_GetObjectItemCaseSensitive(pl, "sleeve");
        const char *kind = *jstr(sl, "kind") ? jstr(sl, "kind") : "playlist";
        cJSON *p = sub_get(s, "getPlaylist", err, cap, "id=%s", esc(jstr(pl, "id")));
        if (!p) { rc = -1; break; }
        fprintf(L, "L\t");
        tsv_field(L, jstr(pl, "id"), 0);
        tsv_field(L, jstr(pl, "name"), 0);
        tsv_field(L, kind, 0);
        tsv_field(L, jstr(sl, "source"), 1);
        const cJSON *it;
        cJSON_ArrayForEach(it, jget(p, "subsonic-response.playlist.entry")) {
            const char *id = jstr(it, "id");
            fprintf(L, "\t");
            tsv_field(L, id, 1);
            const cJSON *info = cJSON_GetObjectItemCaseSensitive(it, "sleeve");
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(info, "inLibrary"))) continue;
            uint32_t h = fnv1a(id);
            int dup = 0;
            for (int k = 0; k < nseen && !dup; k++) dup = seen[k] == h;
            if (dup) continue;
            PUSH(seen, nseen, cseen, h);
            const char *aid = jstr(it, "albumId");
            cat_line(X, id, aid, aid, jstr(it, "title"), jstr(it, "artist"), jstr(it, "album"),
                     *jstr(it, "displayAlbumArtist") ? jstr(it, "displayAlbumArtist") : jstr(it, "artist"),
                     (int)jnum(it, "year"), (int)jnum(it, "track"), (int)jnum(it, "discNumber"), jnum(it, "duration"),
                     first_genre(it), cv, ncv, ccv);
        }
        cJSON_Delete(p);
    }
    cJSON_Delete(j);
    free(seen);
    if (rc || *cancel) { fclose(L); fclose(X); unlink(lt); unlink(xt); return rc ? rc : -1; }
    int bad = commit_file(X, xt, xp);
    return commit_file(L, lt, lp) || bad ? -1 : 0;
}

/* ---- playlists kept on the Kindle: <key>.keep, one id a line (older files: "id\tname") ---- */

int remote_keep(const char *key, const char *pid, int set)
{
    char path[400], *buf = NULL;
    snprintf(path, sizeof path, "%s/%s.keep", REMOTE_DIR, key);
    read_file(path, &buf, NULL);
    int found = 0;
    char out[16384] = "";
    size_t n = 0;
    for (char *save, *line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        size_t idl = strcspn(line, "\t");
        if (idl == strlen(pid) && !strncmp(line, pid, idl)) { found = 1; if (set == 0) continue; }
        if (set >= 0 && n + strlen(line) + 2 < sizeof out) n += (size_t)sprintf(out + n, "%s\n", line);
    }
    free(buf);
    if (set < 0 || (set == 1 && found) || (set == 0 && !found)) return found;
    if (set == 1 && n + strlen(pid) + 2 < sizeof out) n += (size_t)sprintf(out + n, "%s\n", pid);
    mkdir_p(REMOTE_DIR);
    FILE *f = fopen(path, "w");
    if (f) { fputs(out, f); fclose(f); }
    return set;
}

/* After a sync, songs new to a kept playlist come down too. */
void remote_keep_refresh(const Server *s)
{
    char key[12], path[400], lists[400], *buf, *lb;
    remote_server_key(s, key);
    snprintf(path, sizeof path, "%s/%s.keep", REMOTE_DIR, key);
    snprintf(lists, sizeof lists, "%s/%s.lists", REMOTE_DIR, key);
    if (read_file(path, &buf, NULL)) return;
    if (read_file(lists, &lb, NULL)) lb = NULL;
    for (char *save, *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        line[strcspn(line, "\t")] = 0;
        char name[200] = "Playlist", pat[120];
        snprintf(pat, sizeof pat, "L\t%s\t", line);
        char *at = lb ? strstr(lb, pat) : NULL;
        if (!at) continue;   /* gone from the server */
        at += strlen(pat);
        snprintf(name, sizeof name, "%.*s", (int)strcspn(at, "\t\n"), at);
        RAlbum probe = { 0 };
        COPY(probe.id, line);
        if (!download_queued(s, &probe)) download_playlist(s, line, name);
    }
    free(lb);
    free(buf);
}

/* ===================================================================== */
/* Fetching songs to play                                                  */
/* ===================================================================== */

static const char *const audio_exts[] = { "mp3", "flac", "ogg", "opus", "m4a", "m4b", "aac", "wav" };

static void cache_base(const char *key, const char *id, char *out, size_t cap)
{
    char a[100];
    safe_id(a, sizeof a, id);
    snprintf(out, cap, "%s/cache/%s/%s", REMOTE_DIR, key, a);
}

int remote_cached(const char *path, char *out, int cap)
{
    char key[12], id[100], base[400];
    if (remote_parse_path(path, key, id, sizeof id)) return 0;
    cache_base(key, id, base, sizeof base);
    for (size_t i = 0; i < ARRAY_LEN(audio_exts); i++) {
        snprintf(out, (size_t)cap, "%s.%s", base, audio_exts[i]);
        struct stat st;
        if (!stat(out, &st) && st.st_size > 0) return 1;
    }
    /* a helper on this Kindle keeps the file itself; <base>.where says where */
    char wp[420], *w = NULL;
    snprintf(wp, sizeof wp, "%s.where", base);
    if (!read_file(wp, &w, NULL)) {
        w[strcspn(w, "\n")] = 0;
        struct stat st;
        int ok = w[0] && !stat(w, &st) && st.st_size > 0;
        if (ok) snprintf(out, (size_t)cap, "%s", w);
        else unlink(wp);
        free(w);
        if (ok) return 1;
    }
    return 0;
}

/* Two threads (playing, prefetching) may want the same song: one fetches. */
static pthread_mutex_t fmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fcv = PTHREAD_COND_INITIALIZER;
static char inflight_[4][120];

static volatile int *fetch_pct_;
static void fetch_progress(long long got, long long total)
{
    if (fetch_pct_ && total > 0) *fetch_pct_ = (int)(got * 100 / total);
}

static void play_note(const char *text) { set_note(text); }

int remote_fetch(const char *path, char *out, int cap, volatile int *cancel, volatile int *pct, char *err, int errcap)
{
    char key[12], id[100];
    if (remote_parse_path(path, key, id, sizeof id)) { snprintf(out, (size_t)cap, "%s", path); return 0; }
    pthread_mutex_lock(&fmu);
    int slot = -1;
    for (;;) {
        int busy = 0;
        for (int i = 0; i < 4; i++) if (!strcmp(inflight_[i], path)) busy = 1;
        if (!busy) break;
        pthread_cond_wait(&fcv, &fmu);
    }
    if (remote_cached(path, out, cap)) { pthread_mutex_unlock(&fmu); return 0; }
    for (int i = 0; i < 4 && slot < 0; i++) if (!inflight_[i][0]) slot = i;
    if (slot >= 0) COPY(inflight_[slot], path);
    pthread_mutex_unlock(&fmu);

    int rc = -1;
    Server s;
    RTrack t;
    Prepared pr = { 0 };
    struct stat pst;
    if (pct && !net_up()) {   /* just woken: Wi-Fi takes a few seconds */
        set_note("Waiting for Wi-Fi");
        if (remote_server_for(key, &s) || !local_helper_is(&s)) net_wait(20, cancel);
        set_note("");
    }
    if (remote_server_for(key, &s)) snprintf(err, (size_t)errcap, "That server was removed");
    else if (s.type == SRV_HELPER && helper_prepare(&s, id, cancel, pct != NULL, err, errcap, &pr)) {
        /* err says why */
    } else if (pr.file[0] && !stat(pr.file, &pst)) {
        snprintf(out, (size_t)cap, "%s", pr.file);   /* the helper on this Kindle has it already */
        char base[400], dir[400], wp[420];
        cache_base(key, id, base, sizeof base);
        snprintf(dir, sizeof dir, "%s/cache/%s", REMOTE_DIR, key);
        mkdir_p(dir);
        snprintf(wp, sizeof wp, "%s.where", base);
        FILE *wf = fopen(wp, "w");
        if (wf) { fprintf(wf, "%s\n", pr.file); fclose(wf); }
        rc = 0;
    } else if (!track_source(&s, id, &t, err, errcap)) {
        char base[400], dir[400];
        cache_base(key, id, base, sizeof base);
        snprintf(dir, sizeof dir, "%s/cache/%s", REMOTE_DIR, key);
        mkdir_p(dir);
        snprintf(out, (size_t)cap, "%s.%s", base, t.ext);
        Hdr H;
        GetOpt o = { .cancel = cancel, .progress = pct ? fetch_progress : NULL, .note = pct ? play_note : NULL, .wait_s = pct ? 25 : 60 };
        if (pct) { fetch_pct_ = pct; *pct = 0; }
        if (!get_file(t.src, headers_for(&s, &H), out, &o, err, errcap)) {
            rc = 0;
            char sp[620];
            snprintf(sp, sizeof sp, "%s.skip", out);
            if (pr.skip[0]) { FILE *sf = fopen(sp, "w"); if (sf) { fputs(pr.skip, sf); fclose(sf); } }
            else unlink(sp);
        }
    }
    pthread_mutex_lock(&fmu);
    if (slot >= 0) inflight_[slot][0] = 0;
    pthread_cond_broadcast(&fcv);
    pthread_mutex_unlock(&fmu);
    if (rc) logmsg("remote: fetch %s: %s", path, err);
    return rc;
}

/* Oldest-used first, until the cache fits. */
void remote_cache_trim(long long keep_bytes)
{
    typedef struct { char path[480]; time_t at; long long size; } Ent;
    Ent *e = NULL;
    int n = 0, c = 0;
    long long total = 0;
    DIR *top = opendir(REMOTE_DIR "/cache");
    if (!top) return;
    struct dirent *d;
    while ((d = readdir(top))) {
        if (d->d_name[0] == '.') continue;
        char dp[300];
        snprintf(dp, sizeof dp, "%s/cache/%s", REMOTE_DIR, d->d_name);
        DIR *sub = opendir(dp);
        if (!sub) continue;
        struct dirent *f;
        while ((f = readdir(sub))) {
            if (f->d_name[0] == '.') continue;
            Ent x;
            snprintf(x.path, sizeof x.path, "%s/%s", dp, f->d_name);
            struct stat st;
            if (stat(x.path, &st)) continue;
            x.at = st.st_atime > st.st_mtime ? st.st_atime : st.st_mtime;
            x.size = st.st_size;
            total += x.size;
            PUSH(e, n, c, x);
        }
        closedir(sub);
    }
    closedir(top);
    while (total > keep_bytes && n) {
        int old = 0;
        for (int i = 1; i < n; i++) if (e[i].at < e[old].at) old = i;
        unlink(e[old].path);
        total -= e[old].size;
        e[old] = e[--n];
    }
    free(e);
}

/* ===================================================================== */
/* Sync worker                                                             */
/* ===================================================================== */

static pthread_mutex_t smu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t scv = PTHREAD_COND_INITIALIZER;
static Server squeue_[MAX_SERVERS];
static int sdeep_[MAX_SERVERS];
static int nsq_, sstarted_;
static SyncStatus SS;
static volatile int scancel_;

static void sync_progress(int phase, int done, int total)
{
    pthread_mutex_lock(&smu);
    SS.phase = phase;
    SS.done = done;
    SS.total = total;
    pthread_mutex_unlock(&smu);
}

static void *sync_thread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&smu);
        while (!nsq_) pthread_cond_wait(&scv, &smu);
        Server s = squeue_[0];
        sync_deep_ = sdeep_[0];
        SS.running = 1;
        SS.phase = SS.done = SS.total = 0;
        COPY(SS.name, s.name);
        pthread_mutex_unlock(&smu);
        char err[200] = "";
        if (!net_up() && !local_helper_is(&s)) net_wait(20, &scancel_);
        if (s.type == SRV_HELPER && !local_helper_is(&s)) {
            HelperFound h;
            int there = helper_info(s.url, &h, 8, err, sizeof err);
            int same = there == 0 && (!s.uid[0] || !strcmp(h.id, s.uid));
            if (same) servers_learn(&s, &h);
            else if (there == 0 || net_fail_ == NF_UNREACHED) helper_refind(&s);
            err[0] = 0;
        }
        int rc = remote_sync(&s, &scancel_, sync_progress, err, sizeof err);
        if (!rc && s.type == SRV_HELPER) remote_keep_refresh(&s);
        pthread_mutex_lock(&smu);
        memmove(squeue_, squeue_ + 1, sizeof(Server) * (size_t)--nsq_);
        memmove(sdeep_, sdeep_ + 1, sizeof(int) * (size_t)nsq_);
        COPY(SS.err, rc ? err : "");
        SS.finished++;
        SS.running = nsq_ > 0;
        pthread_mutex_unlock(&smu);
    }
    return NULL;
}

static void sync_note(const char *text)
{
    pthread_mutex_lock(&smu);
    COPY(SS.note, text);
    pthread_mutex_unlock(&smu);
}

static void sync_queue(const Server *s, int deep);
void sync_start(const Server *s) { sync_queue(s, 1); }
void sync_quiet(const Server *s) { sync_queue(s, 0); }

static void sync_queue(const Server *s, int deep)
{
    pthread_mutex_lock(&smu);
    if (!sstarted_) {
        pthread_t t;
        pthread_create(&t, NULL, sync_thread, NULL);
        pthread_detach(t);
        sstarted_ = 1;
    }
    int dup = 0;
    for (int i = 0; i < nsq_; i++) if (!strcmp(squeue_[i].url, s->url) && !strcmp(squeue_[i].user, s->user)) dup = 1;
    if (!dup && nsq_ < MAX_SERVERS) { sdeep_[nsq_] = deep; squeue_[nsq_++] = *s; }
    SS.running = 1;
    pthread_cond_signal(&scv);
    pthread_mutex_unlock(&smu);
}

void sync_status(SyncStatus *out)
{
    pthread_mutex_lock(&smu);
    *out = SS;
    pthread_mutex_unlock(&smu);
}

/* ===================================================================== */
/* Internet search and song radio (Sleeve Helper)                          */
/* ===================================================================== */

int online_helper(Server *out)
{
    Server sv[MAX_SERVERS];
    int ns = servers_on(sv, servers_load(sv, MAX_SERVERS)), local = -1;
    for (int i = 0; i < ns; i++) {
        if (sv[i].type != SRV_HELPER) continue;
        if (local_helper_is(&sv[i])) { if (local < 0) local = i; continue; }
        if (out) *out = sv[i];   /* a computer's helper: faster, and always running */
        return 0;
    }
    if (local >= 0) { if (out) *out = sv[local]; return 0; }
    return -1;
}

static pthread_mutex_t on_mu = PTHREAD_MUTEX_INITIALIZER;
static OnlineStatus on_;
static char (*on_paths_)[300];
static int on_npaths_;
static struct { int kind; char id[120], q[300]; } on_req_;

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

static void *online_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&on_mu);
    int kind = on_req_.kind;
    char id[120], q[300];
    COPY(id, on_req_.id);
    COPY(q, on_req_.q);
    pthread_mutex_unlock(&on_mu);

    Server s;
    char err[200] = "", url[1200], key[12];
    char (*paths)[300] = NULL;
    int n = 0, ok = 0, ncv = 0;
    CoverJob *cv = NULL;
    if (online_helper(&s)) snprintf(err, sizeof err, "No Sleeve Helper is set up");
    else if (local_helper_is(&s) && local_helper_ensure(120000)) snprintf(err, sizeof err, "Sleeve Helper didn't start");
    else {
        remote_server_key(&s, key);
        mkdir_p(REMOTE_DIR "/covers");
        cJSON *j = NULL;
        for (int t = 0; t < 2 && !j; t++) {
            if (t && !(net_fail_ == NF_UNREACHED && helper_refind(&s))) break;
            if (kind == ON_SEARCH) helper_url(&s, url, sizeof url, "search", "q=%s&online=1&count=20", esc(q));
            else if (id[0]) helper_url(&s, url, sizeof url, "radio", "id=%s", esc(id));
            else helper_url(&s, url, sizeof url, "radio", "q=%s", esc(q));
            j = helper_json(url, NULL, err, sizeof err);
        }
        if (j) {
            const cJSON *songs = kind == ON_SEARCH ? cJSON_GetObjectItemCaseSensitive(j, "online")
                                                   : cJSON_GetObjectItemCaseSensitive(j, "entry");
            if (kind == ON_SEARCH && !cJSON_GetArraySize(songs) && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "onlineOff")))
                snprintf(err, sizeof err, "Online search is off on the helper");
            else if (found_add(&s, key, songs, &paths, &n, &cv, &ncv)) snprintf(err, sizeof err, "Couldn't save what was found");
            else ok = 1;
            cJSON_Delete(j);
        }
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
    if (!ok) logmsg("online: %s", err);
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
