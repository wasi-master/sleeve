/* Scrobbling. The player (daemon process) notices plays and appends them to
 * one queue file per service; a sender thread posts them. The UI process
 * reads the same files for the settings page, so all shared state is on disk:
 *   DATA_DIR/scrobble.conf        accounts (key=value)
 *   SCROBBLE_DIR/lfm_token        the Last.fm session token, once signed in
 *   SCROBBLE_DIR/lb.tsv, lfm.tsv  plays waiting to go out
 *   SCROBBLE_DIR/srv.tsv          server songs to tell their server about
 *   SCROBBLE_DIR/status           what the sender last managed
 * A play counts once a song longer than 30 s has played for half its length
 * or four minutes, whichever comes first (Last.fm's rule; ListenBrainz asks
 * for the same). Queue lines: started dur track artist title album albumartist */
#include "common.h"
#include "net.h"
#include "scrobble.h"
#include "settings.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "library.h"
#include "remote.h"

#define CONF_FILE DATA_DIR "/scrobble.conf"
#define LB_Q SCROBBLE_DIR "/lb.tsv"
#define LFM_Q SCROBBLE_DIR "/lfm.tsv"
#define SRV_Q SCROBBLE_DIR "/srv.tsv"
#define STATUS_FILE SCROBBLE_DIR "/status"
#define TOKEN_FILE SCROBBLE_DIR "/lfm_token"
#define MAX_QUEUE 5000   /* about three weeks of all-day listening offline */

#define LFM_API "https://ws.audioscrobbler.com/2.0/"
#define LB_API "https://api.listenbrainz.org/1"

/* A Last.fm API key can be built in: ./build.sh with LASTFM_KEY and LASTFM_SECRET set. */
#ifndef SLEEVE_LASTFM_KEY
#define SLEEVE_LASTFM_KEY ""
#define SLEEVE_LASTFM_SECRET ""
#endif

static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv_ = PTHREAD_COND_INITIALIZER;

/* ===================================================================== */
/* Accounts                                                                */
/* ===================================================================== */

void scrobble_cfg_load(ScrobbleCfg *c)
{
    memset(c, 0, sizeof *c);
    char *d;
    if (!read_file(CONF_FILE, &d, NULL)) {
        char *save, *line = strtok_r(d, "\n", &save);
        while (line) {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0;
                const char *v = eq + 1;
#define S(name) else if (!strcmp(line, #name)) snprintf(c->name, sizeof c->name, "%s", v)
                if (0) {}
                S(lb_token); S(lb_user); S(lfm_key); S(lfm_secret); S(lfm_sk); S(lfm_user);
#undef S
                else if (!strcmp(line, "off")) c->off = atoi(v);
            }
            line = strtok_r(NULL, "\n", &save);
        }
        free(d);
    }
    if (!c->lfm_key[0] && SLEEVE_LASTFM_KEY[0]) {
        snprintf(c->lfm_key, sizeof c->lfm_key, "%s", SLEEVE_LASTFM_KEY);
        snprintf(c->lfm_secret, sizeof c->lfm_secret, "%s", SLEEVE_LASTFM_SECRET);
    }
}

void scrobble_cfg_save(const ScrobbleCfg *c)
{
    mkdir_p(DATA_DIR);
    FILE *f = fopen(CONF_FILE ".tmp", "w");
    if (!f) return;
    fprintf(f, "lb_token=%s\nlb_user=%s\nlfm_sk=%s\nlfm_user=%s\noff=%d\n", c->lb_token, c->lb_user, c->lfm_sk, c->lfm_user,
            c->off);
    if (strcmp(c->lfm_key, SLEEVE_LASTFM_KEY)) fprintf(f, "lfm_key=%s\nlfm_secret=%s\n", c->lfm_key, c->lfm_secret);
    fchmod(fileno(f), 0600);
    commit_file(f, CONF_FILE ".tmp", CONF_FILE);
}

int scrobble_lfm_has_key(const ScrobbleCfg *c) { return c->lfm_key[0] && c->lfm_secret[0]; }

/* ---- Last.fm calls: parameters signed with md5(sorted name+value pairs + secret) ---- */

typedef struct { const char *k; char *v; } Param;
static int cmp_param(const void *a, const void *b) { return strcmp(((const Param *)a)->k, ((const Param *)b)->k); }

/* Signs and sends; returns the parsed answer (caller frees) or NULL with err.
 * *code gets Last.fm's error number, 0 when none. */
static cJSON *lfm_call(const ScrobbleCfg *c, Param *p, int n, int post, int *code, char *err, int cap)
{
    *code = 0;
    qsort(p, (size_t)n, sizeof *p, cmp_param);
    size_t sl = strlen(c->lfm_secret) + 1, bl = 32;
    for (int i = 0; i < n; i++) sl += strlen(p[i].k) + strlen(p[i].v), bl += strlen(p[i].k) + strlen(p[i].v) * 3 + 2;
    char *sig = xmalloc(sl), *body = xmalloc(bl + 64), *o = sig;
    for (int i = 0; i < n; i++) o += sprintf(o, "%s%s", p[i].k, p[i].v);
    strcpy(o, c->lfm_secret);
    char md5[33];
    net_md5_hex(sig, md5);
    free(sig);
    o = body;
    for (int i = 0; i < n; i++) {
        char *e = net_escape(p[i].v);
        o += sprintf(o, "%s%s=%s", i ? "&" : "", p[i].k, e);
        free(e);
    }
    sprintf(o, "&api_sig=%s&format=json", md5);
    char *resp = NULL;
    long st;
    if (post) st = net_get(LFM_API, NULL, body, "application/x-www-form-urlencoded", &resp, NULL, 1 << 20, 30, err, cap);
    else {
        char *url = xmalloc(strlen(body) + 64);
        sprintf(url, "%s?%s", LFM_API, body);
        st = net_get(url, NULL, NULL, NULL, &resp, NULL, 1 << 20, 30, err, cap);
        free(url);
    }
    free(body);
    cJSON *j = resp ? cJSON_Parse(resp) : NULL;
    free(resp);
    if (j) {
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(j, "error");
        if (cJSON_IsNumber(e)) {
            *code = e->valueint;
            const cJSON *m = cJSON_GetObjectItemCaseSensitive(j, "message");
            snprintf(err, (size_t)cap, "Last.fm: %s", cJSON_IsString(m) ? m->valuestring : "error");
            cJSON_Delete(j);
            return NULL;
        }
        return j;
    }
    if (st >= 200 && st < 300) snprintf(err, (size_t)cap, "Last.fm sent a bad answer");
    return NULL;
}

int scrobble_lfm_start(const char *key, const char *secret, char *auth_url, int ucap, char *err, int cap)
{
    ScrobbleCfg c;
    scrobble_cfg_load(&c);
    if (key && key[0]) {
        snprintf(c.lfm_key, sizeof c.lfm_key, "%s", key);
        snprintf(c.lfm_secret, sizeof c.lfm_secret, "%s", secret ? secret : "");
        str_trim(c.lfm_key);
        str_trim(c.lfm_secret);
    }
    if (!scrobble_lfm_has_key(&c)) { snprintf(err, (size_t)cap, "Enter a Last.fm API key and secret first"); return -1; }
    Param p[] = { { "api_key", c.lfm_key }, { "method", "auth.getToken" } };
    int code;
    cJSON *j = lfm_call(&c, p, 2, 0, &code, err, cap);
    const cJSON *t = j ? cJSON_GetObjectItemCaseSensitive(j, "token") : NULL;
    if (!cJSON_IsString(t)) {
        if (j) snprintf(err, (size_t)cap, "Last.fm didn't hand out a token");
        else if (code == 10 || code == 26) snprintf(err, (size_t)cap, "Last.fm doesn't know that API key");
        cJSON_Delete(j);
        return -1;
    }
    mkdir_p(SCROBBLE_DIR);
    FILE *f = fopen(TOKEN_FILE, "w");
    if (f) { fputs(t->valuestring, f); fclose(f); }
    snprintf(auth_url, (size_t)ucap, "https://www.last.fm/api/auth/?api_key=%s&token=%s", c.lfm_key, t->valuestring);
    cJSON_Delete(j);
    scrobble_cfg_save(&c);
    return 0;
}

int scrobble_lfm_finish(char *user, int ucap, char *err, int cap)
{
    ScrobbleCfg c;
    scrobble_cfg_load(&c);
    char *tok;
    if (read_file(TOKEN_FILE, &tok, NULL)) { snprintf(err, (size_t)cap, "Sign-in lost. Start again."); return -1; }
    str_trim(tok);
    Param p[] = { { "api_key", c.lfm_key }, { "method", "auth.getSession" }, { "token", tok } };
    int code;
    cJSON *j = lfm_call(&c, p, 3, 0, &code, err, cap);
    free(tok);
    const cJSON *s = j ? cJSON_GetObjectItemCaseSensitive(j, "session") : NULL;
    const cJSON *k = cJSON_GetObjectItemCaseSensitive(s, "key"), *n = cJSON_GetObjectItemCaseSensitive(s, "name");
    if (!cJSON_IsString(k)) {
        if (code == 14) snprintf(err, (size_t)cap, "Allow access on the Last.fm page first");
        else if (code == 15 || code == 4) snprintf(err, (size_t)cap, "That sign-in expired: start again");
        cJSON_Delete(j);
        return -1;
    }
    snprintf(c.lfm_sk, sizeof c.lfm_sk, "%s", k->valuestring);
    snprintf(c.lfm_user, sizeof c.lfm_user, "%s", cJSON_IsString(n) ? n->valuestring : "");
    snprintf(user, (size_t)ucap, "%s", c.lfm_user);
    cJSON_Delete(j);
    unlink(TOKEN_FILE);
    scrobble_cfg_save(&c);
    return 0;
}

int scrobble_lb_connect(const char *token_in, char *user, int ucap, char *err, int cap)
{
    char token[64], hdr[100];
    snprintf(token, sizeof token, "%s", token_in);
    str_trim(token);
    if (!token[0]) { snprintf(err, (size_t)cap, "Paste your ListenBrainz user token"); return -1; }
    snprintf(hdr, sizeof hdr, "Authorization: Token %s", token);
    const char *h[] = { hdr, NULL };
    char *resp = NULL;
    long st = net_get(LB_API "/validate-token", h, NULL, NULL, &resp, NULL, 1 << 20, 30, err, cap);
    cJSON *j = resp ? cJSON_Parse(resp) : NULL;
    free(resp);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, "valid"), *u = cJSON_GetObjectItemCaseSensitive(j, "user_name");
    int ok = cJSON_IsTrue(v) && cJSON_IsString(u);
    if (ok) {
        ScrobbleCfg c;
        scrobble_cfg_load(&c);
        snprintf(c.lb_token, sizeof c.lb_token, "%s", token);
        snprintf(c.lb_user, sizeof c.lb_user, "%s", u->valuestring);
        snprintf(user, (size_t)ucap, "%s", c.lb_user);
        scrobble_cfg_save(&c);
    } else if (st > 0) snprintf(err, (size_t)cap, "ListenBrainz says that token isn't valid");
    cJSON_Delete(j);
    return ok ? 0 : -1;
}

void scrobble_disconnect(int lastfm)
{
    ScrobbleCfg c;
    scrobble_cfg_load(&c);
    if (lastfm) { c.lfm_sk[0] = c.lfm_user[0] = 0; unlink(LFM_Q); }
    else { c.lb_token[0] = c.lb_user[0] = 0; unlink(LB_Q); }
    scrobble_cfg_save(&c);
}

/* ===================================================================== */
/* Queue files                                                             */
/* ===================================================================== */

typedef struct {
    long started;
    int dur, track;
    char artist[256], title[256], album[256], albumartist[256];
} Play;

static void clean(char *s) { for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' '; }

static int count_lines(const char *path)
{
    char *d;
    size_t n;
    if (read_file(path, &d, &n)) return 0;
    int c = 0;
    for (size_t i = 0; i < n; i++) c += d[i] == '\n';
    free(d);
    return c;
}

static void append(const char *path, const char *line)
{
    mkdir_p(SCROBBLE_DIR);
    if (count_lines(path) >= MAX_QUEUE) return;   /* offline for weeks: drop the newest rather than grow forever */
    FILE *f = fopen(path, "a");
    if (f) { fputs(line, f); fclose(f); }
}

static char *field(char **p)
{
    char *s = *p, *t = s ? strchr(s, '\t') : NULL;
    if (t) { *t = 0; *p = t + 1; } else *p = s ? s + strlen(s) : NULL;
    return s ? s : "";
}

/* Reads up to max plays from the front of a queue file; *raw keeps the file
 * for dropping them after. */
static int read_plays(const char *path, Play *out, int max, char **raw, size_t *consumed)
{
    *consumed = 0;
    if (read_file(path, raw, NULL)) { *raw = NULL; return 0; }
    int n = 0;
    char *p = *raw;
    while (*p && n < max) {
        char *nl = strchr(p, '\n');
        if (!nl) break;
        *nl = 0;
        char *q = p;
        Play x = { 0 };
        x.started = atol(field(&q));
        x.dur = atoi(field(&q));
        x.track = atoi(field(&q));
        snprintf(x.artist, sizeof x.artist, "%s", field(&q));
        snprintf(x.title, sizeof x.title, "%s", field(&q));
        snprintf(x.album, sizeof x.album, "%s", field(&q));
        snprintf(x.albumartist, sizeof x.albumartist, "%s", field(&q));
        *nl = '\n';
        p = nl + 1;
        *consumed = (size_t)(p - *raw);
        if (x.started && x.artist[0] && x.title[0]) out[n++] = x;
    }
    return n;
}

/* Drops what was sent from the front, keeping plays queued since. */
static void drop_front(const char *path, size_t consumed)
{
    pthread_mutex_lock(&mu_);
    char *d;
    size_t n;
    if (!read_file(path, &d, &n)) {
        FILE *f = fopen(SCROBBLE_DIR "/q.tmp", "w");
        if (f) {
            if (consumed < n) fwrite(d + consumed, 1, n - consumed, f);
            commit_file(f, SCROBBLE_DIR "/q.tmp", path);   /* on a failure they go out again: better twice than never */
        }
        free(d);
    }
    pthread_mutex_unlock(&mu_);
}

/* ===================================================================== */
/* Sending                                                                 */
/* ===================================================================== */

enum { SEND_OK, SEND_RETRY, SEND_DROP, SEND_AUTH };

static cJSON *lb_meta(const Play *p)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "artist_name", p->artist);
    cJSON_AddStringToObject(m, "track_name", p->title);
    if (p->album[0]) cJSON_AddStringToObject(m, "release_name", p->album);
    cJSON *ai = cJSON_AddObjectToObject(m, "additional_info");
    cJSON_AddStringToObject(ai, "media_player", "Sleeve");
    cJSON_AddStringToObject(ai, "submission_client", "Sleeve");
    cJSON_AddStringToObject(ai, "submission_client_version", SLEEVE_VERSION);
    if (p->dur > 0) cJSON_AddNumberToObject(ai, "duration_ms", (double)p->dur * 1000);
    if (p->track > 0) cJSON_AddNumberToObject(ai, "tracknumber", p->track);
    if (p->albumartist[0] && strcmp(p->albumartist, p->artist)) cJSON_AddStringToObject(ai, "release_artist_name", p->albumartist);
    return m;
}

static int lb_send(const char *token, const char *type, const Play *p, int n, char *err, int cap)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "listen_type", type);
    cJSON *pl = cJSON_AddArrayToObject(root, "payload");
    for (int i = 0; i < n; i++) {
        cJSON *l = cJSON_CreateObject();
        if (strcmp(type, "playing_now")) cJSON_AddNumberToObject(l, "listened_at", (double)p[i].started);
        cJSON_AddItemToObject(l, "track_metadata", lb_meta(&p[i]));
        cJSON_AddItemToArray(pl, l);
    }
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    char hdr[100];
    snprintf(hdr, sizeof hdr, "Authorization: Token %s", token);
    const char *h[] = { hdr, NULL };
    char *resp = NULL;
    long st = net_get(LB_API "/submit-listens", h, body, NULL, &resp, NULL, 1 << 20, 30, err, cap);
    free(body);
    if (st == 400 && resp) {   /* the data itself: say what ListenBrainz said and move on */
        cJSON *j = cJSON_Parse(resp);
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(j, "error");
        if (cJSON_IsString(e)) snprintf(err, (size_t)cap, "ListenBrainz: %s", e->valuestring);
        cJSON_Delete(j);
    }
    free(resp);
    if (st >= 200 && st < 300) return SEND_OK;
    if (st == 401) { snprintf(err, (size_t)cap, "ListenBrainz no longer accepts the token: connect again"); return SEND_AUTH; }
    if (st == 400) return SEND_DROP;
    return SEND_RETRY;
}

static int lfm_send(const ScrobbleCfg *c, const Play *p, int n, int now, char *err, int cap)
{
    /* artist[0], track[0], ... ; Last.fm wants the plain names for a single now-playing */
    Param *ps = xcalloc((size_t)n * 7 + 4, sizeof *ps);
    char (*keys)[24] = xcalloc((size_t)n * 7, sizeof *keys);
    char (*vals)[24] = xcalloc((size_t)n * 3, sizeof *vals);
    int k = 0, kk = 0, vv = 0;
    ps[k++] = (Param){ "api_key", (char *)c->lfm_key };
    ps[k++] = (Param){ "method", now ? "track.updateNowPlaying" : "track.scrobble" };
    ps[k++] = (Param){ "sk", (char *)c->lfm_sk };
#define ADD(name, val)                                                                   \
    do {                                                                                 \
        if (now) snprintf(keys[kk], sizeof keys[kk], "%s", name);                        \
        else snprintf(keys[kk], sizeof keys[kk], "%s[%d]", name, i);                     \
        ps[k++] = (Param){ keys[kk++], (char *)(val) };                                  \
    } while (0)
    for (int i = 0; i < n; i++) {
        ADD("artist", p[i].artist);
        ADD("track", p[i].title);
        if (p[i].album[0]) ADD("album", p[i].album);
        if (p[i].albumartist[0] && strcmp(p[i].albumartist, p[i].artist)) ADD("albumArtist", p[i].albumartist);
        if (!now) { snprintf(vals[vv], sizeof vals[vv], "%ld", p[i].started); ADD("timestamp", vals[vv++]); }
        if (p[i].dur > 0) { snprintf(vals[vv], sizeof vals[vv], "%d", p[i].dur); ADD("duration", vals[vv++]); }
        if (p[i].track > 0) { snprintf(vals[vv], sizeof vals[vv], "%d", p[i].track); ADD("trackNumber", vals[vv++]); }
    }
#undef ADD
    int code = 0;
    cJSON *j = lfm_call(c, ps, k, 1, &code, err, cap);
    cJSON_Delete(j);
    free(ps);
    free(keys);
    free(vals);
    if (j) return SEND_OK;
    if (code == 9 || code == 4 || code == 10 || code == 26) {
        snprintf(err, (size_t)cap, "Last.fm signed Sleeve out: connect again");
        return SEND_AUTH;
    }
    if (code == 6 || code == 13) return SEND_DROP;   /* bad parameters: these plays will never go */
    return SEND_RETRY;
}

/* ---- status file ---- */

static ScrobbleStatus last_;

static void write_status(void)
{
    FILE *f = fopen(STATUS_FILE ".tmp", "w");
    if (!f) return;
    fprintf(f, "%d\t%ld\n%s\n%s\n", last_.sent, last_.last_sent, last_.err_lb, last_.err_lfm);
    commit_file(f, STATUS_FILE ".tmp", STATUS_FILE);
}

void scrobble_status(ScrobbleStatus *out)
{
    memset(out, 0, sizeof *out);
    out->queued_lb = count_lines(LB_Q);
    out->queued_lfm = count_lines(LFM_Q);
    char *d;
    if (read_file(STATUS_FILE, &d, NULL)) return;
    sscanf(d, "%d\t%ld", &out->sent, &out->last_sent);
    char *a = strchr(d, '\n'), *b = a ? strchr(a + 1, '\n') : NULL, *c = b ? strchr(b + 1, '\n') : NULL;
    if (a && b) snprintf(out->err_lb, sizeof out->err_lb, "%.*s", (int)(b - a - 1), a + 1);
    if (b && c) snprintf(out->err_lfm, sizeof out->err_lfm, "%.*s", (int)(c - b - 1), b + 1);
    free(d);
}

/* The song now playing, for the services' "listening now". */
static Play now_;
static int now_pending_;
static int wake_;

static void flush_queue(const char *path, int lb, const ScrobbleCfg *c, int *fails)
{
    for (;;) {
        Play batch[50];
        char *raw;
        size_t used;
        pthread_mutex_lock(&mu_);
        int n = read_plays(path, batch, 50, &raw, &used);
        pthread_mutex_unlock(&mu_);
        free(raw);
        if (!used) return;
        char err[200] = "";
        int r = n ? (lb ? lb_send(c->lb_token, n == 1 ? "single" : "import", batch, n, err, sizeof err)
                        : lfm_send(c, batch, n, 0, err, sizeof err))
                  : SEND_DROP;
        char *slot = lb ? last_.err_lb : last_.err_lfm;
        if (r == SEND_OK || r == SEND_DROP) {
            drop_front(path, used);
            if (r == SEND_OK) { last_.sent += n; last_.last_sent = time(NULL); slot[0] = 0; *fails = 0; }
            else { snprintf(slot, 160, "%s", err); logmsg("scrobble: dropped %d plays: %s", n, err); }
            write_status();
            continue;
        }
        snprintf(slot, 160, "%s", err);
        write_status();
        logmsg("scrobble: %s: %s", lb ? "ListenBrainz" : "Last.fm", err);
        if (r == SEND_AUTH) {   /* keep the plays; stop until the account is connected again */
            ScrobbleCfg cc;
            scrobble_cfg_load(&cc);
            if (lb) cc.lb_token[0] = 0; else cc.lfm_sk[0] = 0;
            scrobble_cfg_save(&cc);
        }
        (*fails)++;
        return;
    }
}

static void flush_servers(void)
{
    char *raw;
    pthread_mutex_lock(&mu_);
    int have = !read_file(SRV_Q, &raw, NULL);
    if (have) unlink(SRV_Q);
    pthread_mutex_unlock(&mu_);
    if (!have) return;
    char *save, *line = strtok_r(raw, "\n", &save);
    while (line) {
        long when = atol(line);
        char *tab = strchr(line, '\t');
        if (tab && when) remote_server_scrobble(tab + 1, when);
        line = strtok_r(NULL, "\n", &save);
    }
    free(raw);
}

/* Anything left to send? Without it the sender waits for a play, not the clock. */
static int queued(void)
{
    struct stat st;
    const char *q[] = { LB_Q, LFM_Q, SRV_Q };
    for (size_t i = 0; i < ARRAY_LEN(q); i++) if (!stat(q[i], &st) && st.st_size > 0) return 1;
    return 0;
}

static void *sender(void *arg)
{
    (void)arg;
    int fails = 0;
    scrobble_status(&last_);   /* carry the count on */
    for (;;) {
        pthread_mutex_lock(&mu_);
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        /* every 2 minutes, or sooner when a play or a now-playing comes in;
         * after failures (offline) wait longer, up to 15 minutes */
        ts.tv_sec += fails ? MIN(900, 60 << MIN(fails, 4)) : 120;
        int left = queued();
        while (!wake_) {
            if (!left) pthread_cond_wait(&cv_, &mu_);
            else if (pthread_cond_timedwait(&cv_, &mu_, &ts)) break;
        }
        wake_ = 0;
        Play now = now_;
        int send_now = now_pending_;
        now_pending_ = 0;
        pthread_mutex_unlock(&mu_);
        ScrobbleCfg c;
        scrobble_cfg_load(&c);
        if (c.off) continue;
        if (access("/sys/class/net/wlan0/operstate", F_OK) == 0) {
            char st[16] = "";
            FILE *f = fopen("/sys/class/net/wlan0/operstate", "r");
            if (f) { if (!fgets(st, sizeof st, f)) st[0] = 0; fclose(f); }
            if (strncmp(st, "up", 2)) { fails = MAX(fails, 1); continue; }   /* Wi-Fi off: don't wake the radio for nothing */
        }
        char err[200];
        if (send_now && time(NULL) - now.started < 600) {
            if (c.lb_token[0]) lb_send(c.lb_token, "playing_now", &now, 1, err, sizeof err);
            if (c.lfm_sk[0] && scrobble_lfm_has_key(&c)) lfm_send(&c, &now, 1, 1, err, sizeof err);
        }
        int before = fails;
        if (c.lb_token[0]) flush_queue(LB_Q, 1, &c, &fails);
        if (c.lfm_sk[0] && scrobble_lfm_has_key(&c)) flush_queue(LFM_Q, 0, &c, &fails);
        flush_servers();
        if (fails == before) fails = 0;   /* nothing failed this round */
    }
    return NULL;
}

void scrobble_start(void)
{
    pthread_t t;
    pthread_create(&t, NULL, sender, NULL);
    pthread_detach(t);
}

/* ===================================================================== */
/* Noticing plays                                                          */
/* ===================================================================== */

static int scrobblable(const char *path)
{
    return path && path[0] && strncmp(path, "pod:", 4) && strncmp(path, "http://", 7) && strncmp(path, "https://", 8);
}

void scrobble_tick(const char *path, int playing, double dur)
{
    static char cur[1024];
    static double played, last_ms;
    static long started;
    static int done, announced;
    double t = now_ms();
    if (!path || strcmp(path, cur)) {
        snprintf(cur, sizeof cur, "%s", path ? path : "");
        played = 0;
        started = time(NULL);
        done = announced = 0;
        last_ms = t;
    }
    double dt = (t - last_ms) / 1000;
    last_ms = t;
    if (!playing || !scrobblable(path)) return;
    if (dt > 0 && dt < 5) played += dt;   /* a gap (suspend, a stall) doesn't count as listening */
    if (done || dur < 1) return;
    int count = dur > 30 && played >= MIN(dur / 2, 240);
    if (announced && !count) return;

    ScrobbleCfg c;
    scrobble_cfg_load(&c);
    if (c.off) { done = 1; return; }
    int to_lb = c.lb_token[0] != 0, to_lfm = c.lfm_sk[0] && scrobble_lfm_has_key(&c), to_srv = !strncmp(path, "srv:", 4);
    if (!to_lb && !to_lfm && !to_srv) { done = 1; return; }

    TagInfo ti;
    char lbuf[700];
    const char *f = to_srv ? (remote_cached(path, lbuf, sizeof lbuf) ? lbuf : NULL) : path;
    if (!f || tags_read(f, &ti)) memset(&ti, 0, sizeof ti);
    Play p = { .started = started, .dur = (int)(dur + 0.5), .track = ti.track };
    snprintf(p.artist, sizeof p.artist, "%s", ti.artist[0] ? ti.artist : ti.albumartist);
    snprintf(p.title, sizeof p.title, "%s", ti.title);
    snprintf(p.album, sizeof p.album, "%s", ti.album);
    snprintf(p.albumartist, sizeof p.albumartist, "%s", ti.albumartist);
    clean(p.artist); clean(p.title); clean(p.album); clean(p.albumartist);

    if (!announced) {
        announced = 1;
        if (p.artist[0] && p.title[0] && (to_lb || to_lfm)) {
            pthread_mutex_lock(&mu_);
            now_ = p;
            now_pending_ = 1;
            wake_ = 1;
            pthread_cond_signal(&cv_);
            pthread_mutex_unlock(&mu_);
        }
        if (!count) return;
    }
    done = 1;
    pthread_mutex_lock(&mu_);
    if (p.artist[0] && p.title[0]) {   /* untagged files: services would only file them under "Unknown" */
        char line[1200];
        snprintf(line, sizeof line, "%ld\t%d\t%d\t%s\t%s\t%s\t%s\n", p.started, p.dur, p.track, p.artist, p.title, p.album,
                 p.albumartist);
        if (to_lb) append(LB_Q, line);
        if (to_lfm) append(LFM_Q, line);
    }
    if (to_srv) {
        char line[1100];
        snprintf(line, sizeof line, "%ld\t%s\n", p.started, path);
        append(SRV_Q, line);
    }
    wake_ = 1;
    pthread_cond_signal(&cv_);
    pthread_mutex_unlock(&mu_);
}
