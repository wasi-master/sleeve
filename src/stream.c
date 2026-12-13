/* Internet radio streams. A thread per stream pulls the station's audio over
 * HTTP into a ring buffer; the decoder reads from it through stream_read().
 *
 * The ring keeps a little history behind the reader (HIST), because the
 * decoders look at the first bytes, go back, and try the next format. Once
 * it is full the station has to wait: when nobody has read for a while (the
 * music is paused) the connection is dropped and the stream ends quietly. */
#include "common.h"
#include "net.h"
#include "remote.h"
#include "stream.h"

#include <ctype.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define RING (1 << 20)          /* about a minute of 128 kbit/s audio */
#define HIST (128 << 10)
#define PL_MAX (256 << 10)

struct Stream {
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    uint8_t *ring;
    long long head, base, rpos;     /* byte offsets in the whole stream */
    volatile int closing;
    int dead, idle_stop, got;       /* got: audio came on this connection */
    double last_read;
    char url[1024];
    /* this response */
    int status, playlist, html, sniffed;
    long metaint, mleft;
    int in_meta, mlen, mfill;
    char mbuf[4096];
    char *pl; size_t pllen;
    StreamInfo info;
};

int is_stream_url(const char *p)
{
    return p && (!strncasecmp(p, "http://", 7) || !strncasecmp(p, "https://", 8));
}

/* ---------- writing (the network thread) ---------- */

static int push_audio(Stream *s, const uint8_t *p, size_t n)
{
    pthread_mutex_lock(&s->mu);
    while (n) {
        if (s->closing) { pthread_mutex_unlock(&s->mu); return -1; }
        if (s->base < s->rpos - HIST) s->base = s->rpos - HIST;
        size_t room = RING - (size_t)(s->head - s->base);
        if (!room) {
            if (now_ms() - s->last_read > 10000) {   /* paused: let the station go */
                s->idle_stop = 1;
                pthread_mutex_unlock(&s->mu);
                return -1;
            }
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += 200 * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&s->cv, &s->mu, &ts);
            continue;
        }
        size_t at = (size_t)(s->head % RING), k = MIN(MIN(n, room), RING - at);
        memcpy(s->ring + at, p, k);
        s->head += (long long)k;
        p += k; n -= k;
        s->got = 1;
        s->info.buffering = 0;
        pthread_cond_broadcast(&s->cv);
    }
    pthread_mutex_unlock(&s->mu);
    return 0;
}

/* Titles come as Latin-1 from older servers: make them UTF-8. */
static void to_utf8(const char *in, char *out, size_t cap)
{
    const unsigned char *u = (const unsigned char *)in;
    int ok = 1;
    for (size_t i = 0; u[i] && ok;) {
        int n = u[i] < 0x80 ? 1 : (u[i] >> 5) == 6 ? 2 : (u[i] >> 4) == 14 ? 3 : (u[i] >> 3) == 30 ? 4 : 0;
        if (!n) { ok = 0; break; }
        for (int k = 1; k < n; k++) if ((u[i + k] & 0xC0) != 0x80) ok = 0;
        i += (size_t)n;
    }
    if (ok) { snprintf(out, cap, "%s", in); return; }
    size_t o = 0;
    for (; *u && o + 3 < cap; u++) {
        if (*u < 0x80) out[o++] = (char)*u;
        else { out[o++] = (char)(0xC0 | *u >> 6); out[o++] = (char)(0x80 | (*u & 0x3F)); }
    }
    out[o] = 0;
}

static void parse_meta(Stream *s)
{
    s->mbuf[MIN(s->mfill, (int)sizeof s->mbuf - 1)] = 0;
    const char *t = strstr(s->mbuf, "StreamTitle='");
    if (!t) return;
    t += 13;
    const char *e = strstr(t, "';");
    if (!e) e = t + strlen(t);
    char raw[400];
    snprintf(raw, sizeof raw, "%.*s", (int)MIN(e - t, (long)sizeof raw - 1), t);
    pthread_mutex_lock(&s->mu);
    to_utf8(raw, s->info.title, sizeof s->info.title);
    str_trim(s->info.title);
    pthread_mutex_unlock(&s->mu);
}

static int looks_like_playlist(const char *p, size_t n)
{
    char head[16] = "";
    memcpy(head, p, MIN(n, sizeof head - 1));
    return !strncmp(head, "#EXTM3U", 7) || !strncasecmp(head, "[playlist]", 10) || !strncasecmp(head, "<asx", 4) ||
           !strncmp(head, "<?xml", 5) || !strncmp(head, "http://", 7) || !strncmp(head, "https://", 8);
}

static size_t on_data(const char *p, size_t n, void *ud)
{
    Stream *s = ud;
    size_t total = n;
    if (s->closing) return 0;
    if (s->status && (s->status < 200 || s->status >= 300)) return n;   /* an error page: not audio */
    if (!s->sniffed) {
        s->sniffed = 1;
        if (!s->playlist && looks_like_playlist(p, n)) s->playlist = 1;
        if (!s->playlist && (!strncasecmp(p, "<!doctype", MIN(n, 9)) || !strncasecmp(p, "<html", MIN(n, 5)))) s->html = 1;
    }
    if (s->html) return 0;
    if (s->playlist) {
        if (s->pllen + n > PL_MAX) return 0;
        s->pl = xrealloc(s->pl, s->pllen + n + 1);
        memcpy(s->pl + s->pllen, p, n);
        s->pllen += n;
        s->pl[s->pllen] = 0;
        return n;
    }
    const uint8_t *u = (const uint8_t *)p;
    while (n) {
        if (!s->metaint) {
            if (push_audio(s, u, n)) return 0;
            break;
        }
        if (s->in_meta) {
            size_t k = MIN(n, (size_t)(s->mlen - s->mfill));
            size_t room = s->mfill < (int)sizeof s->mbuf - 1 ? sizeof s->mbuf - 1 - (size_t)s->mfill : 0;
            memcpy(s->mbuf + s->mfill, u, MIN(k, room));
            s->mfill += (int)k;
            u += k; n -= k;
            if (s->mfill >= s->mlen) { parse_meta(s); s->in_meta = 0; s->mleft = s->metaint; }
        } else if (s->mleft > 0) {
            size_t k = MIN(n, (size_t)s->mleft);
            if (push_audio(s, u, k)) return 0;
            s->mleft -= (long)k;
            u += k; n -= k;
        } else {   /* the length byte of a metadata block, in 16-byte units */
            s->mlen = *u * 16;
            u++; n--;
            if (s->mlen) { s->in_meta = 1; s->mfill = 0; }
            else s->mleft = s->metaint;
        }
    }
    return total;
}

static int is_playlist_type(const char *t)
{
    static const char *const types[] = { "audio/x-scpls", "audio/scpls", "audio/x-mpegurl", "audio/mpegurl",
                                         "application/x-mpegurl", "application/vnd.apple.mpegurl", "application/pls+xml",
                                         "video/x-ms-asf", "audio/x-ms-wax", "application/xspf+xml", NULL };
    for (int i = 0; types[i]; i++) if (!strcasecmp(t, types[i])) return 1;
    return 0;
}

static size_t on_header(char *p, size_t sz, size_t nm, void *ud)
{
    Stream *s = ud;
    size_t n = sz * nm;
    char line[512];
    snprintf(line, sizeof line, "%.*s", (int)MIN(n, sizeof line - 1), p);
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "HTTP/", 5) || !strncmp(line, "ICY ", 4)) {   /* a new response (redirects) */
        const char *sp = strchr(line, ' ');
        s->status = sp ? atoi(sp + 1) : 0;
        s->metaint = s->mleft = 0;
        s->in_meta = 0;
        s->sniffed = 0;
        return n;
    }
    char *colon = strchr(line, ':');
    if (!colon) return n;
    *colon = 0;
    char *v = colon + 1;
    while (*v == ' ') v++;
    if (!strcasecmp(line, "content-type")) {
        char t[64];
        snprintf(t, sizeof t, "%.*s", (int)strcspn(v, "; "), v);
        for (char *c = t; *c; c++) *c = (char)tolower((unsigned char)*c);
        pthread_mutex_lock(&s->mu);
        snprintf(s->info.ctype, sizeof s->info.ctype, "%s", t);
        pthread_mutex_unlock(&s->mu);
        if (is_playlist_type(t)) s->playlist = 1;
        if (!strcmp(t, "text/html")) s->html = 1;
    } else if (!strcasecmp(line, "icy-metaint")) {
        s->metaint = s->mleft = atol(v);
    } else if (!strcasecmp(line, "icy-name") && *v) {
        pthread_mutex_lock(&s->mu);
        to_utf8(v, s->info.name, sizeof s->info.name);
        pthread_mutex_unlock(&s->mu);
    } else if (!strcasecmp(line, "icy-br")) {
        s->info.bitrate = atoi(v);
    }
    return n;
}

/* The first stream address in a playlist; "" if none. HLS sets *hls. */
static void playlist_first(const char *pl, char *out, size_t cap, int *hls)
{
    out[0] = 0;
    *hls = strstr(pl, "#EXT-X-") != NULL;
    if (*hls) return;
    const char *p = pl;
    while ((p = strstr(p, "http"))) {
        if (!strncmp(p, "http://", 7) || !strncmp(p, "https://", 8)) {
            size_t n = strcspn(p, " \t\r\n\"'<>");
            snprintf(out, cap, "%.*s", (int)MIN(n, cap - 1), p);
            return;
        }
        p += 4;
    }
}

static int ends_like_playlist(const char *url)
{
    char path[1024];
    snprintf(path, sizeof path, "%.*s", (int)strcspn(url, "?#"), url);
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash)) return 0;
    return !strcasecmp(dot, ".pls") || !strcasecmp(dot, ".m3u") || !strcasecmp(dot, ".m3u8") || !strcasecmp(dot, ".asx") ||
           !strcasecmp(dot, ".xspf");
}

static void fail(Stream *s, const char *msg)
{
    pthread_mutex_lock(&s->mu);
    if (!s->info.err[0]) snprintf(s->info.err, sizeof s->info.err, "%s", msg);
    pthread_mutex_unlock(&s->mu);
}

static void *stream_thread(void *arg)
{
    Stream *s = arg;
    int fails = 0, hops = 0;
    while (!s->closing) {
        s->status = s->html = s->sniffed = 0;
        s->playlist = ends_like_playlist(s->url);
        s->metaint = s->mleft = 0;
        s->in_meta = 0;
        s->got = 0;
        free(s->pl); s->pl = NULL; s->pllen = 0;
        static const char *const hdr[] = { "Icy-MetaData: 1", NULL };
        char err[200] = "";
        long st = net_stream(s->url, hdr, on_data, on_header, s, &s->closing, err, sizeof err);
        if (s->closing) break;
        if (s->playlist && s->pl) {
            char next[1024];
            int hls;
            playlist_first(s->pl, next, sizeof next, &hls);
            if (hls) { fail(s, "Sleeve can't play HLS stations"); break; }
            if (!next[0] || ++hops > 4) { fail(s, "The station's playlist has no stream in it"); break; }
            logmsg("radio: playlist points to %s", next);
            snprintf(s->url, sizeof s->url, "%s", next);
            continue;
        }
        if (s->idle_stop) { logmsg("radio: paused a while, letting the station go"); break; }
        if (s->html && st > 0 && st < 400) { fail(s, "That address is a web page, not a radio stream"); break; }
        if (st >= 400) {
            char m[80];
            snprintf(m, sizeof m, "The station answered with error %ld", st);
            fail(s, m);
            if (st == 404 || st == 403 || st == 410) break;
        }
        if (st < 0) fail(s, err[0] ? err : "The station stopped answering");
        if (s->got) { fails = 0; s->info.err[0] = 0; }
        else if (++fails >= 4) break;
        logmsg("radio: %s ended (%ld %s), reconnecting", s->url, st, err);
        pthread_mutex_lock(&s->mu);
        s->info.buffering = 1;
        pthread_mutex_unlock(&s->mu);
        for (int i = 0; i < fails * 10 && !s->closing; i++) usleep(100000);
    }
    pthread_mutex_lock(&s->mu);
    s->dead = 1;
    if (!s->info.err[0] && !s->idle_stop && !s->closing) snprintf(s->info.err, sizeof s->info.err, "The station stopped sending");
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

/* ---------- reading ---------- */

Stream *stream_open(const char *url, volatile int *cancel, char *err, int cap)
{
    if (remote_init()) { snprintf(err, (size_t)cap, "libcurl is missing"); return NULL; }
    Stream *s = xcalloc(1, sizeof *s);
    s->ring = xmalloc(RING);
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    snprintf(s->url, sizeof s->url, "%s", url);
    s->last_read = now_ms();
    s->info.buffering = 1;
    pthread_create(&s->th, NULL, stream_thread, s);
    double until = now_ms() + 20000;
    pthread_mutex_lock(&s->mu);
    while (s->head < 16384 && !s->dead && !(cancel && *cancel) && now_ms() < until) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&s->cv, &s->mu, &ts);
    }
    int ok = s->head >= 16384 || (s->dead && s->head > 0);
    if (!ok) snprintf(err, (size_t)cap, "%s", cancel && *cancel ? "Stopped" : s->info.err[0] ? s->info.err
                                                                        : "The station didn't send anything");
    pthread_mutex_unlock(&s->mu);
    if (!ok) { stream_close(s); return NULL; }
    return s;
}

void stream_close(Stream *s)
{
    if (!s) return;
    s->closing = 1;
    pthread_mutex_lock(&s->mu);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    pthread_join(s->th, NULL);
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    free(s->pl);
    free(s->ring);
    free(s);
}

size_t stream_read(Stream *s, void *buf, size_t n, int wait_ms)
{
    double until = now_ms() + wait_ms;
    pthread_mutex_lock(&s->mu);
    s->last_read = now_ms();
    while (s->head <= s->rpos && !s->dead && !s->closing && now_ms() < until) {
        s->info.buffering = 1;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&s->cv, &s->mu, &ts);
    }
    size_t got = 0;
    while (got < n && s->rpos < s->head) {
        size_t at = (size_t)(s->rpos % RING);
        size_t k = MIN(MIN(n - got, (size_t)(s->head - s->rpos)), RING - at);
        memcpy((uint8_t *)buf + got, s->ring + at, k);
        s->rpos += (long long)k;
        got += k;
    }
    s->last_read = now_ms();
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    return got;
}

size_t stream_avail(Stream *s)
{
    pthread_mutex_lock(&s->mu);
    size_t a = (size_t)(s->head - s->rpos);
    s->last_read = now_ms();
    pthread_mutex_unlock(&s->mu);
    return a;
}

int stream_dead(Stream *s)
{
    pthread_mutex_lock(&s->mu);
    int d = s->dead && s->rpos >= s->head;
    pthread_mutex_unlock(&s->mu);
    return d;
}

long long stream_tell(Stream *s)
{
    pthread_mutex_lock(&s->mu);
    long long p = s->rpos;
    pthread_mutex_unlock(&s->mu);
    return p;
}

int stream_seek(Stream *s, long long pos)
{
    double until = now_ms() + 5000;
    pthread_mutex_lock(&s->mu);
    while (pos > s->head && !s->dead && !s->closing && now_ms() < until) {   /* a short skip ahead: wait for it */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50 * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&s->cv, &s->mu, &ts);
    }
    int ok = pos >= s->base && pos <= s->head;
    if (ok) s->rpos = pos;
    pthread_mutex_unlock(&s->mu);
    return ok ? 0 : -1;
}

void stream_info(Stream *s, StreamInfo *out)
{
    pthread_mutex_lock(&s->mu);
    *out = s->info;
    if (s->head <= s->rpos && !s->dead) out->buffering = 1;
    pthread_mutex_unlock(&s->mu);
}
