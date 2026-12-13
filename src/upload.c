/* Wi-Fi upload: a small HTTP server that runs only while the Upload screen
 * is open. A browser on the same network gets one page (upload_page.h) that
 * sends files with PUT /api/f/<relative path>; it can also list (GET
 * /api/list, /api/hello) and delete (DELETE /api/f/...) what is in the music
 * folder. Other /api/ calls (podcasts, radio, scrobbling) are forwarded to
 * phone.c. Every API call carries the code shown on the Kindle unless the
 * listener turned that off. One connection at a time. */
#include "common.h"
#include "upload.h"
#include "phone.h"
#include "backup.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include "upload_page.h"   /* generated from package/upload.html by the build */

static pthread_t th_;
static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;
static int lsock_ = -1, port_, stop_;
static char code_[8];
static UploadStatus st_;
static int got_backup_, got_update_;

static void set_current(const char *name, long long done, long long total)
{
    pthread_mutex_lock(&mu_);
    snprintf(st_.current, sizeof st_.current, "%s", name);
    st_.cur_done = done;
    st_.cur_total = total;
    pthread_mutex_unlock(&mu_);
}

void upload_status(UploadStatus *out)
{
    pthread_mutex_lock(&mu_);
    *out = st_;
    pthread_mutex_unlock(&mu_);
}

/* The Wi-Fi address, so the screen can say where to point a browser. */
static void find_ip(char *out, size_t cap)
{
    struct ifaddrs *ifa, *i;
    snprintf(out, cap, "%s", "");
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

/* ---------- small HTTP helpers ---------- */

typedef struct {
    int fd;
    char buf[8192];
    size_t have, used;
} Conn;

static ssize_t conn_read(Conn *c, void *dst, size_t n)
{
    if (c->used < c->have) {
        size_t k = c->have - c->used < n ? c->have - c->used : n;
        memcpy(dst, c->buf + c->used, k);
        c->used += k;
        return (ssize_t)k;
    }
    struct pollfd p = { c->fd, POLLIN, 0 };
    if (poll(&p, 1, 30000) <= 0) return -1;   /* a stalled client gives up its turn */
    return read(c->fd, dst, n);
}

static int write_all(int fd, const void *p, size_t n)
{
    const char *s = p;
    while (n) {
        ssize_t k = write(fd, s, n);
        if (k <= 0) { if (k < 0 && errno == EINTR) continue; return -1; }
        s += k; n -= (size_t)k;
    }
    return 0;
}

static void reply(int fd, int code, const char *type, const char *body, size_t len)
{
    const char *msg = code == 200 ? "OK" : code == 201 ? "Created" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden"
                    : code == 404 ? "Not Found" : code == 413 ? "Too Large" : code == 507 ? "Insufficient Storage" : "Error";
    char h[512];
    int hl = snprintf(h, sizeof h,
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                      "Connection: close\r\n\r\n", code, msg, type, len);
    write_all(fd, h, (size_t)hl);
    if (len) write_all(fd, body, len);
}
static void reply_text(int fd, int code, const char *t) { reply(fd, code, "text/plain; charset=utf-8", t, strlen(t)); }

static int hexv(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && hexv(s[1]) >= 0 && hexv(s[2]) >= 0) { *o++ = (char)(hexv(s[1]) * 16 + hexv(s[2])); s += 2; }
        else *o++ = *s;
    }
    *o = 0;
}

/* A path inside the music folder: no "..", no hidden parts, no absolute paths. */
static int safe_rel(const char *p)
{
    if (!p[0] || p[0] == '/' || strchr(p, '\\') || strlen(p) > 900) return 0;
    const char *s = p;
    while (*s) {
        const char *e = strchr(s, '/');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        if (n == 0 || s[0] == '.') return 0;
        for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] < 32) return 0;
        s += n + (e ? 1 : 0);
    }
    return 1;
}

#ifdef SLEEVE_HOST
#define DRIVE DATA_DIR "/.."
#else
#define DRIVE "/mnt/us"
#endif

static int allowed_ext(const char *p)
{
    static const char *ok[] = { ".mp3", ".flac", ".wav", ".ogg", ".oga", ".opus", ".m4a", ".m4b", ".aac",
                                ".lrc", ".m3u", ".m3u8", ".jpg", ".jpeg", ".png" };
    const char *d = strrchr(p, '.');
    if (!d) return 0;
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++) if (!strcasecmp(d, ok[i])) return 1;
    return 0;
}

/* ---------- API ---------- */

static void json_str(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
        else if (c < 32) fprintf(f, "\\u%04x", c);
        else fputc(c, f);
    }
    fputc('"', f);
}

static void list_dir(FILE *f, const char *base, const char *rel, int *first, int depth)
{
    char dir[1200];
    snprintf(dir, sizeof dir, "%s%s%s", base, rel[0] ? "/" : "", rel);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char r[1200], full[2400];
        snprintf(r, sizeof r, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        snprintf(full, sizeof full, "%s/%s", base, r);
        struct stat s;
        if (stat(full, &s)) continue;
        if (S_ISDIR(s.st_mode)) { if (depth < 8) list_dir(f, base, r, first, depth + 1); continue; }
        if (!allowed_ext(r)) continue;
        fputs(*first ? "" : ",", f);
        *first = 0;
        fputs("{\"p\":", f);
        json_str(f, r);
        fprintf(f, ",\"s\":%lld}", (long long)s.st_size);
    }
    closedir(d);
}

static void api_list(int fd)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    struct statvfs v;
    long long free_b = statvfs(MUSIC_DIR, &v) ? 0 : (long long)v.f_bavail * v.f_frsize;
    fprintf(f, "{\"free\":%lld,\"files\":[", free_b);
    int first = 1;
    list_dir(f, MUSIC_DIR, "", &first, 0);
    fputs("]}", f);
    fclose(f);
    reply(fd, 200, "application/json", buf, len);
    free(buf);
}

/* "Sleeve-1.2.3.zip", in whatever folder: goes onto the drive itself, where
 * ui_update.c and the installer look for it. */
static const char *update_name(const char *rel)
{
    const char *n = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel, *d = strrchr(n, '.');
    return !strncmp(n, "Sleeve-", 7) && n[7] >= '0' && n[7] <= '9' && d && !strcasecmp(d, ".zip") ? n : NULL;
}

static void api_put(Conn *c, const char *rel, long long len)
{
    const char *upd = update_name(rel);
    if (!safe_rel(rel) || (!upd && !allowed_ext(rel))) { reply_text(c->fd, 400, "That file type or name isn't accepted"); return; }
    struct statvfs v;
    if (!statvfs(MUSIC_DIR, &v) && (long long)v.f_bavail * v.f_frsize < len + (64LL << 20)) {
        reply_text(c->fd, 507, "The Kindle is out of space");
        return;
    }
    char path[1200], part[1220];
    if (upd) snprintf(path, sizeof path, "%s/%s", DRIVE, upd);
    else snprintf(path, sizeof path, "%s/%s", MUSIC_DIR, rel);
    char *slash = strrchr(path, '/');
    *slash = 0;
    mkdir_p(path);
    *slash = '/';
    snprintf(part, sizeof part, "%s.part", path);
    int out = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { reply_text(c->fd, 500, "Couldn't write the file"); return; }
    const char *name = strrchr(rel, '/') ? strrchr(rel, '/') + 1 : rel;
    char chunk[65536];
    long long got = 0;
    int ok = 1;
    while (got < len && !stop_) {
        size_t want = len - got < (long long)sizeof chunk ? (size_t)(len - got) : sizeof chunk;
        ssize_t k = conn_read(c, chunk, want);
        if (k <= 0) { ok = 0; break; }
        if (write_all(out, chunk, (size_t)k)) { ok = 0; break; }
        got += k;
        set_current(name, got, len);
    }
    if (close(out)) ok = 0;
    if (!ok || got != len) {
        unlink(part);
        set_current("", 0, 0);
        reply_text(c->fd, 500, "The upload stopped part way");
        return;
    }
    if (rename(part, path)) {
        unlink(part);
        set_current("", 0, 0);
        reply_text(c->fd, 500, "Couldn't save it on the Kindle");
        return;
    }
    pthread_mutex_lock(&mu_);
    st_.files_done++;
    if (upd) got_update_ = 1; else st_.changed = 1;
    snprintf(st_.last, sizeof st_.last, "%s", name);
    st_.current[0] = 0;
    pthread_mutex_unlock(&mu_);
    reply_text(c->fd, 201, "Saved");
}

static void api_delete(int fd, const char *rel)
{
    if (!safe_rel(rel) || !allowed_ext(rel)) { reply_text(fd, 400, "Not a file Sleeve manages"); return; }
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", MUSIC_DIR, rel);
    if (unlink(path)) { reply_text(fd, 404, "No such file"); return; }
    /* tidy up folders left empty */
    for (char *s = strrchr(path, '/'); s && s > path + strlen(MUSIC_DIR); s = strrchr(path, '/')) {
        *s = 0;
        if (rmdir(path)) break;
    }
    pthread_mutex_lock(&mu_);
    st_.changed = 1;
    pthread_mutex_unlock(&mu_);
    reply_text(fd, 200, "Deleted");
}

static void serve(int fd)
{
    Conn c = { .fd = fd };
    /* read the head */
    char *end = NULL;
    while (!(end = memmem(c.buf, c.have, "\r\n\r\n", 4))) {
        if (c.have == sizeof c.buf - 1) { reply_text(fd, 413, "Headers too long"); return; }
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 15000) <= 0) return;
        ssize_t k = read(fd, c.buf + c.have, sizeof c.buf - 1 - c.have);
        if (k <= 0) return;
        c.have += (size_t)k;
    }
    *end = 0;
    c.used = (size_t)(end + 4 - c.buf);
    char method[8] = "", target[2048] = "";
    if (sscanf(c.buf, "%7s %2047s", method, target) != 2) { reply_text(fd, 400, "Bad request"); return; }
    long long clen = -1;
    char code[16] = "";
    for (char *h = strstr(c.buf, "\r\n"); h; h = strstr(h + 2, "\r\n")) {
        char *line = h + 2;
        if (!strncasecmp(line, "Content-Length:", 15)) clen = atoll(line + 15);
        else if (!strncasecmp(line, "X-Sleeve-Code:", 14)) {
            const char *v = line + 14;
            while (*v == ' ') v++;
            snprintf(code, sizeof code, "%.*s", (int)strcspn(v, "\r\n "), v);
        }
    }
    if (!strcmp(method, "GET") && (!strcmp(target, "/") || !strncmp(target, "/?", 2))) {
        reply(fd, 200, "text/html; charset=utf-8", (const char *)upload_html, upload_html_len);
        return;
    }
    if (!strncmp(target, "/api/", 5) && code_[0]) {
        pthread_mutex_lock(&mu_);
        int locked = st_.bad_codes >= 10;
        pthread_mutex_unlock(&mu_);
        if (locked) { reply_text(fd, 403, "Too many wrong codes. Reopen Upload on the Kindle."); return; }
        if (strcmp(code, code_)) {
            pthread_mutex_lock(&mu_);
            if (code[0]) st_.bad_codes++;
            pthread_mutex_unlock(&mu_);
            reply_text(fd, 403, code[0] ? "Wrong code" : "Code needed");
            return;
        }
    }
    if (!strcmp(method, "GET") && !strcmp(target, "/api/hello")) {
        char j[64];
        snprintf(j, sizeof j, "{\"version\":\"%s\"}", SLEEVE_VERSION);
        reply(fd, 200, "application/json", j, strlen(j));
    } else if (!strcmp(method, "GET") && !strcmp(target, "/api/list")) {
        api_list(fd);
    } else if (!strcmp(method, "PUT") && !strncmp(target, "/api/f/", 7)) {
        if (clen < 0) { reply_text(fd, 400, "Content-Length needed"); return; }
        url_decode(target + 7);
        api_put(&c, target + 7, clen);
    } else if (!strcmp(method, "DELETE") && !strncmp(target, "/api/f/", 7)) {
        url_decode(target + 7);
        api_delete(fd, target + 7);
    } else if (!strcmp(method, "GET") && !strcmp(target, "/api/backup")) {
        unsigned char *z;   /* without sign-ins: this goes over plain http */
        size_t n;
        if (backup_bytes(0, &z, &n)) { reply_text(fd, 500, "Couldn't make the backup"); return; }
        reply(fd, 200, "application/zip", (char *)z, n);
        free(z);
    } else if (!strncmp(target, "/api/", 5) && clen <= (strcmp(target, "/api/backup") ? 4 << 20 : BACKUP_MAX)) {
        /* podcasts, radio, scrobbling, a backup: small bodies, read whole */
        size_t blen = clen > 0 ? (size_t)clen : 0, got = 0;
        char *body = xmalloc(blen + 1);
        while (got < blen) {
            ssize_t k = conn_read(&c, body + got, blen - got);
            if (k <= 0) break;
            got += (size_t)k;
        }
        body[got] = 0;
        url_decode(target + 5);
        if (!strcmp(method, "POST") && !strcmp(target + 5, "backup")) {
            char name[160];
            const char *err = got < blen ? "The upload stopped part way" : backup_keep((unsigned char *)body, got, name, sizeof name);
            free(body);
            if (err) { reply_text(fd, 422, err); return; }
            reply_text(fd, 200, "Saved");
            pthread_mutex_lock(&mu_);
            got_backup_ = 1;
            pthread_mutex_unlock(&mu_);
            return;
        }
        char *out = NULL;
        int st = phone_api(method, target + 5, body, got, &out);
        free(body);
        if (st) reply(fd, st, "application/json", out, strlen(out));
        else reply_text(fd, 404, "Not here");
        free(out);
    } else {
        reply_text(fd, 404, "Not here");
    }
}

static void *server(void *arg)
{
    (void)arg;
    while (!stop_) {
        struct pollfd p = { lsock_, POLLIN, 0 };
        if (poll(&p, 1, 300) <= 0) continue;
        int fd = accept(lsock_, NULL, NULL);
        if (fd < 0) continue;
        pthread_mutex_lock(&mu_);
        st_.clients++;
        pthread_mutex_unlock(&mu_);
        serve(fd);
        close(fd);
    }
    return NULL;
}

static void firewall(int open)
{
#ifndef SLEEVE_HOST
    char cmd[160];
    /* -C first so a second open never stacks duplicate rules */
    if (open)
        snprintf(cmd, sizeof cmd, "iptables -C INPUT -p tcp --dport %d -j ACCEPT 2>/dev/null || "
                                  "iptables -I INPUT -p tcp --dport %d -j ACCEPT 2>/dev/null", port_, port_);
    else
        snprintf(cmd, sizeof cmd, "iptables -D INPUT -p tcp --dport %d -j ACCEPT 2>/dev/null", port_);
    run_cmd(cmd, NULL, 0);
#else
    (void)open;
#endif
}

int upload_start(int port, int with_code)
{
    if (lsock_ >= 0) return 0;
    lsock_ = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(lsock_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = INADDR_ANY };
    if (bind(lsock_, (struct sockaddr *)&a, sizeof a) || listen(lsock_, 4)) {
        logmsg("upload: port %d: %s", port, strerror(errno));
        close(lsock_);
        lsock_ = -1;
        return -1;
    }
    port_ = port;
    stop_ = 0;
    memset(&st_, 0, sizeof st_);
    if (with_code) {
        unsigned r = 0;
        int u = open("/dev/urandom", O_RDONLY);
        if (u >= 0) { if (read(u, &r, sizeof r) != sizeof r) r = (unsigned)time(NULL); close(u); }
        snprintf(code_, sizeof code_, "%04u", r % 10000);
    } else {
        code_[0] = 0;
    }
    snprintf(st_.code, sizeof st_.code, "%s", code_);
    find_ip(st_.ip, sizeof st_.ip);
    st_.port = port;
    st_.running = 1;
    firewall(1);
    pthread_create(&th_, NULL, server, NULL);
    logmsg("upload: listening on %s:%d", st_.ip, port);
    return 0;
}

void upload_stop(void)
{
    if (lsock_ < 0) return;
    stop_ = 1;
    pthread_join(th_, NULL);
    close(lsock_);
    lsock_ = -1;
    firewall(0);
    pthread_mutex_lock(&mu_);
    st_.running = 0;
    pthread_mutex_unlock(&mu_);
    logmsg("upload: stopped");
}

int upload_take_update(void)
{
    pthread_mutex_lock(&mu_);
    int g = got_update_;
    got_update_ = 0;
    pthread_mutex_unlock(&mu_);
    return g;
}

int upload_take_backup(void)
{
    pthread_mutex_lock(&mu_);
    int g = got_backup_;
    got_backup_ = 0;
    pthread_mutex_unlock(&mu_);
    return g;
}

int upload_take_changed(void)
{
    pthread_mutex_lock(&mu_);
    int c = st_.changed;
    st_.changed = 0;
    pthread_mutex_unlock(&mu_);
    return c;
}
