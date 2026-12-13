#include "common.h"
#include "lookup.h"
#include "net.h"

#include "cJSON.h"
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void lookup_cover_path(uint32_t key, char *out, int cap) { snprintf(out, (size_t)cap, FOUND_DIR "/covers/%08x.jpg", key); }
void lookup_lyrics_path(const char *path, char *out, int cap)
{
    snprintf(out, (size_t)cap, FOUND_DIR "/lyrics/%08x.lrc", fnv1a(path));
}

static void miss_path(const char *file, char *out, size_t cap) { snprintf(out, cap, "%s.none", file); }
int lookup_missed(const char *file)
{
    char p[600];
    struct stat st;
    miss_path(file, p, sizeof p);
    return !stat(p, &st) && time(NULL) - st.st_mtime < 30 * 86400;
}
static void miss_mark(const char *file, int on)
{
    char p[600];
    miss_path(file, p, sizeof p);
    unlink(p);
    FILE *f = on ? fopen(p, "w") : NULL;
    if (f) fclose(f);
}

/* ---------- is it the same thing? ---------- */

/* Lowercase words with single spaces around each, no accents or punctuation.
 * bare also drops what is in brackets and "- Single" or "- EP" at the end. */
static void plain(const char *in, int bare, char *out, size_t cap)
{
    char f[512];
    str_fold(in, f, sizeof f);
    if (bare) {
        size_t n = strlen(f);
        if (n > 9 && !strcmp(f + n - 9, " - single")) f[n - 9] = 0;
        else if (n > 5 && !strcmp(f + n - 5, " - ep")) f[n - 5] = 0;
    }
    size_t o = 0;
    int depth = 0;
    out[o++] = ' ';
    for (const char *p = f; *p && o + 6 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        if (bare && (c == '(' || c == '[')) { depth++; continue; }
        if (bare && (c == ')' || c == ']')) { if (depth) depth--; continue; }
        if (depth || c == '\'' || c == '`') continue;
        if (c == 0xE2 && (unsigned char)p[1] == 0x80 && ((unsigned char)p[2] == 0x99 || (unsigned char)p[2] == 0x98)) { p += 2; continue; }   /* curly quotes */
        if (c == '&') { if (out[o - 1] != ' ') out[o++] = ' '; memcpy(out + o, "and ", 4); o += 4; continue; }
        if (c >= 0x80 || isalnum(c)) out[o++] = (char)c;
        else if (out[o - 1] != ' ') out[o++] = ' ';
    }
    if (out[o - 1] != ' ') out[o++] = ' ';
    out[o] = 0;
    if (!strncmp(out, " the ", 5) && o > 5) memmove(out, out + 4, o - 3);
}

int lookup_match(const char *a, const char *b)
{
    char x[520], y[520];
    plain(a, 0, x, sizeof x);
    plain(b, 0, y, sizeof y);
    if (!x[1] || !y[1]) return 0;
    if (!strcmp(x, y)) return 2;
    plain(a, 1, x, sizeof x);
    plain(b, 1, y, sizeof y);
    return x[1] && !strcmp(x, y);
}

/* Artists also match when one credit contains the other whole: "Daft Punk"
 * and "Daft Punk feat. Pharrell Williams". */
static int same_artist(const char *a, const char *b)
{
    char x[520], y[520];
    if (lookup_match(a, b)) return 1;
    plain(a, 0, x, sizeof x);
    plain(b, 0, y, sizeof y);
    return x[1] && y[1] && (strstr(x, y) || strstr(y, x));
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

/* ---------- the two searches ---------- */

static volatile int stop_;

static int find_cover(uint32_t key, const char *artist, const char *album, char *err, int cap)
{
    char file[300], q[700], url[2400], pic[700] = "", *body = NULL;
    lookup_cover_path(key, file, sizeof file);
    snprintf(q, sizeof q, "%s %s", artist, album);
    char *e = net_escape(q);
    snprintf(url, sizeof url, "https://itunes.apple.com/search?media=music&entity=album&limit=25&term=%s", e);
    free(e);
    long st = net_get(url, NULL, NULL, NULL, &body, NULL, 4 << 20, 30, err, cap);
    cJSON *j = st == 200 && body ? cJSON_Parse(body) : NULL;
    free(body);
    if (!j) { if (!err[0]) snprintf(err, (size_t)cap, "The answer made no sense"); return LOOK_FAILED; }
    int best = 0;
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(j, "results")) {
        int m = lookup_match(album, jstr(r, "collectionName"));
        const char *art = jstr(r, "artworkUrl100");
        if (m <= best || !art[0] || !same_artist(artist, jstr(r, "artistName"))) continue;
        best = m;
        snprintf(pic, sizeof pic, "%s", art);
    }
    cJSON_Delete(j);
    mkdir_p(FOUND_DIR "/covers");
    miss_mark(file, !best);
    if (!best) return LOOK_NONE;
    char *size = strstr(pic, "100x100");   /* the same picture, big enough for Now Playing */
    if (size) {
        char rest[200];
        snprintf(rest, sizeof rest, "%s", size + 7);
        snprintf(size, sizeof pic - (size_t)(size - pic), "1000x1000%s", rest);
    }
    return net_download(pic, file, &stop_, NULL, err, cap) ? LOOK_FAILED : LOOK_FOUND;
}

static int save_lyrics(const char *file, const char *text)
{
    char tmp[320];
    snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fputs(text, f);
    return commit_file(f, tmp, file);
}

static int find_lyrics(const char *path, const char *artist, const char *title, const char *album, double dur, char *err, int cap)
{
    char file[300], url[4200];
    lookup_lyrics_path(path, file, sizeof file);
    char *a = net_escape(artist), *t = net_escape(title), *l = net_escape(album);
    char *text = NULL;
    int answered = 0, timed = 0;
    for (int go = 0; go < 2 && !text && !stop_; go++) {
        /* the exact song first, then a search */
        if (!go) snprintf(url, sizeof url, "https://lrclib.net/api/get?artist_name=%s&track_name=%s&album_name=%s&duration=%.0f", a, t, l, dur);
        else snprintf(url, sizeof url, "https://lrclib.net/api/search?artist_name=%s&track_name=%s", a, t);
        char *body = NULL;
        long st = net_get(url, NULL, NULL, NULL, &body, NULL, 8 << 20, 30, err, cap);
        if (st == 404 || st == 400) { free(body); answered = 1; continue; }
        cJSON *j = st == 200 && body ? cJSON_Parse(body) : NULL;
        free(body);
        if (!j) break;
        answered = 1;
        double best = 1e9;
        const cJSON *r = cJSON_IsArray(j) ? j->child : j;
        for (; r; r = cJSON_IsArray(j) ? r->next : NULL) {
            const cJSON *d = cJSON_GetObjectItemCaseSensitive(r, "duration");
            const char *sync = jstr(r, "syncedLyrics"), *words = jstr(r, "plainLyrics");
            double off = dur > 0 && cJSON_IsNumber(d) ? fabs(d->valuedouble - dur) : 10;
            if (off > 15 || (!sync[0] && !words[0])) continue;
            if (!lookup_match(title, jstr(r, "trackName")) || !same_artist(artist, jstr(r, "artistName"))) continue;
            /* another cut of the song: its words are right, its timing isn't */
            int use_sync = sync[0] && off <= 3;
            if (!use_sync && !words[0]) continue;
            double score = off + (use_sync ? 0 : 20);
            if (score >= best) continue;
            best = score;
            free(text);
            text = xstrdup(use_sync ? sync : words);
            timed = use_sync;
        }
        cJSON_Delete(j);
    }
    free(a); free(t); free(l);
    if (!text && !answered) { if (!err[0]) snprintf(err, (size_t)cap, "The answer made no sense"); return LOOK_FAILED; }
    mkdir_p(FOUND_DIR "/lyrics");
    miss_mark(file, !text);
    if (!text) return LOOK_NONE;
    int bad = save_lyrics(file, text);
    free(text);
    if (bad) { snprintf(err, (size_t)cap, "Couldn't write to the Kindle's storage"); return LOOK_FAILED; }
    logmsg("lookup: %s lyrics for %s", timed ? "timed" : "plain", title);
    return LOOK_FOUND;
}

/* ---------- the queue ---------- */

typedef struct Job {
    struct Job *next;
    LookDone d;
    char artist[256], album[256], title[256];
    double dur;
} Job;

static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;
static Job *todo_, *done_, *now_;
static int running_;
static double rest_until_;

static void push_last(Job **list, Job *j)
{
    while (*list) list = &(*list)->next;
    j->next = NULL;
    *list = j;
}

static void *worker(void *arg)
{
    (void)arg;
    double last_cover = 0;
    pthread_mutex_lock(&mu_);
    while (todo_ && !stop_) {
        Job *j = now_ = todo_;
        todo_ = j->next;
        pthread_mutex_unlock(&mu_);
        if (j->d.kind == LOOK_COVER) {
            /* Apple's search allows about 20 questions a minute */
            while (last_cover > 0 && now_ms() - last_cover < 3200 && !stop_) usleep(100000);
            last_cover = now_ms();
            j->d.result = find_cover(j->d.key, j->artist, j->album, j->d.err, sizeof j->d.err);
        } else {
            j->d.result = find_lyrics(j->d.path, j->artist, j->title, j->album, j->dur, j->d.err, sizeof j->d.err);
        }
        pthread_mutex_lock(&mu_);
        now_ = NULL;
        push_last(&done_, j);
        if (j->d.result == LOOK_FAILED) {   /* offline or refused: the rest would fail too */
            rest_until_ = now_ms() + 10 * 60000;
            while (todo_) { Job *k = todo_; todo_ = k->next; free(k); }
        }
    }
    running_ = 0;
    pthread_mutex_unlock(&mu_);
    return NULL;
}

static int same_job(const Job *a, const Job *b)
{
    return a->d.kind == b->d.kind && a->d.key == b->d.key && !strcmp(a->d.path, b->d.path);
}

static void add(Job *j)
{
    pthread_mutex_lock(&mu_);
    Job *dup = now_ && same_job(now_, j) ? now_ : NULL;
    for (Job *k = todo_; k && !dup; k = k->next) if (same_job(k, j)) dup = k;
    if (dup) {
        dup->d.asked |= j->d.asked;
        free(j);
    } else if (j->d.asked) {   /* what someone waits for goes first */
        j->next = todo_;
        todo_ = j;
    } else push_last(&todo_, j);
    if (todo_ && !running_ && !stop_) {
        pthread_t t;
        running_ = !pthread_create(&t, NULL, worker, NULL);
        if (running_) pthread_detach(t);
    }
    pthread_mutex_unlock(&mu_);
}

void lookup_cover(uint32_t key, const char *artist, const char *album, int asked)
{
    Job *j = xcalloc(1, sizeof *j);
    j->d = (LookDone){ .kind = LOOK_COVER, .key = key, .asked = asked };
    snprintf(j->d.name, sizeof j->d.name, "%s", album);
    snprintf(j->artist, sizeof j->artist, "%s", artist);
    snprintf(j->album, sizeof j->album, "%s", album);
    add(j);
}

void lookup_lyrics(const char *path, const char *artist, const char *title, const char *album, double dur, int asked)
{
    Job *j = xcalloc(1, sizeof *j);
    j->d = (LookDone){ .kind = LOOK_LYRICS, .asked = asked };
    snprintf(j->d.path, sizeof j->d.path, "%s", path);
    snprintf(j->d.name, sizeof j->d.name, "%s", title);
    snprintf(j->artist, sizeof j->artist, "%s", artist);
    snprintf(j->title, sizeof j->title, "%s", title);
    snprintf(j->album, sizeof j->album, "%s", album);
    j->dur = dur;
    add(j);
}

int lookup_next(LookDone *out)
{
    pthread_mutex_lock(&mu_);
    Job *j = done_;
    if (j) { done_ = j->next; *out = j->d; free(j); }
    pthread_mutex_unlock(&mu_);
    return j != NULL;
}

int lookup_waiting(void)
{
    pthread_mutex_lock(&mu_);
    int n = now_ != NULL;
    for (Job *k = todo_; k; k = k->next) n++;
    pthread_mutex_unlock(&mu_);
    return n;
}

int lookup_resting(void)
{
    pthread_mutex_lock(&mu_);
    int r = now_ms() < rest_until_;
    pthread_mutex_unlock(&mu_);
    return r;
}

void lookup_stop(void) { stop_ = 1; }
