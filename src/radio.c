/* Radio stations. RADIO_DIR/stations.tsv keeps yours, one a line:
 *   name url logo tags country codec bitrate uuid
 * and RADIO_DIR/<hash>.img their logos. Search goes to radio-browser.info,
 * a free directory run by volunteers; several mirrors answer the same API. */
#include "common.h"
#include "net.h"
#include "radio.h"

#include <ctype.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"

#define STATIONS_FILE RADIO_DIR "/stations.tsv"

static pthread_mutex_t fmu_ = PTHREAD_MUTEX_INITIALIZER;

static char *field(char **p)
{
    char *s = *p, *t = s ? strchr(s, '\t') : NULL;
    if (t) { *t = 0; *p = t + 1; } else *p = s ? s + strlen(s) : NULL;
    return s ? s : "";
}

static void clean(char *s) { for (; *s; s++) if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' '; }

static int load(Station **out)
{
    *out = NULL;
    char *d;
    if (read_file(STATIONS_FILE, &d, NULL)) return 0;
    int n = 0, cap = 0;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *p = line;
        Station s = { 0 };
        snprintf(s.name, sizeof s.name, "%s", field(&p));
        snprintf(s.url, sizeof s.url, "%s", field(&p));
        snprintf(s.logo, sizeof s.logo, "%s", field(&p));
        snprintf(s.tags, sizeof s.tags, "%s", field(&p));
        snprintf(s.country, sizeof s.country, "%s", field(&p));
        snprintf(s.codec, sizeof s.codec, "%s", field(&p));
        s.bitrate = atoi(field(&p));
        snprintf(s.uuid, sizeof s.uuid, "%s", field(&p));
        if (s.url[0]) {
            if (n == cap) { cap = cap ? cap * 2 : 16; *out = xrealloc(*out, sizeof(Station) * cap); }
            (*out)[n++] = s;
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
    return n;
}

static int store(const Station *s, int n)
{
    mkdir_p(RADIO_DIR);
    FILE *f = fopen(STATIONS_FILE ".tmp", "w");
    if (!f) return -1;
    for (int i = 0; i < n; i++) {
        Station x = s[i];
        clean(x.name); clean(x.url); clean(x.logo); clean(x.tags); clean(x.country); clean(x.codec);
        fprintf(f, "%s\t%s\t%s\t%s\t%s\t%s\t%d\t%s\n", x.name, x.url, x.logo, x.tags, x.country, x.codec, x.bitrate, x.uuid);
    }
    return commit_file(f, STATIONS_FILE ".tmp", STATIONS_FILE);
}

int radio_saved(Station **out)
{
    pthread_mutex_lock(&fmu_);
    int n = load(out);
    pthread_mutex_unlock(&fmu_);
    return n;
}

int radio_find(const char *url, Station *out)
{
    Station *s;
    int n = radio_saved(&s), rc = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s[i].url, url)) { if (out) *out = s[i]; rc = 0; break; }
    free(s);
    return rc;
}

int radio_save(const Station *st)
{
    if (strncasecmp(st->url, "http://", 7) && strncasecmp(st->url, "https://", 8)) return -1;
    pthread_mutex_lock(&fmu_);
    Station *s;
    int n = load(&s), at = -1;
    for (int i = 0; i < n; i++) if (!strcmp(s[i].url, st->url)) at = i;
    if (at < 0) { s = xrealloc(s, sizeof(Station) * (n + 1)); at = n++; }
    s[at] = *st;
    if (!s[at].name[0]) snprintf(s[at].name, sizeof s[at].name, "%s", st->url);
    int bad = store(s, n);
    pthread_mutex_unlock(&fmu_);
    free(s);
    return bad;
}

void radio_remove(const char *url)
{
    pthread_mutex_lock(&fmu_);
    Station *s;
    int n = load(&s), w = 0;
    for (int i = 0; i < n; i++) if (strcmp(s[i].url, url)) s[w++] = s[i];
    store(s, w);
    pthread_mutex_unlock(&fmu_);
    free(s);
    char p[300];
    radio_logo(url, p, sizeof p);
    unlink(p);
}

void radio_logo(const char *url, char *out, int cap) { snprintf(out, (size_t)cap, "%s/%08x.img", RADIO_DIR, fnv1a(url)); }

void radio_fetch_logo(const Station *s)
{
    if (!s->logo[0]) return;
    char p[300], err[200];
    radio_logo(s->url, p, sizeof p);
    struct stat st;
    if (!stat(p, &st)) return;
    mkdir_p(RADIO_DIR);
    if (net_download(s->logo, p, NULL, NULL, err, sizeof err)) logmsg("radio: logo %s: %s", s->logo, err);
}

void radio_describe(const Station *s, char *out, int cap)
{
    char tags[120] = "";
    /* the first two tags, capitalised */
    const char *t = s->tags;
    for (int k = 0; k < 2 && *t; k++) {
        size_t n = strcspn(t, ",");
        if (n) {
            size_t l = strlen(tags);
            snprintf(tags + l, sizeof tags - l, "%s%.*s", l ? ", " : "", (int)n, t);
            if (!l && tags[0] >= 'a' && tags[0] <= 'z') tags[0] = (char)(tags[0] - 32);
        }
        t += n;
        while (*t == ',' || *t == ' ') t++;
    }
    char fmt[48] = "";
    if (s->codec[0] && s->bitrate) snprintf(fmt, sizeof fmt, "%s %dk", s->codec, s->bitrate);
    else if (s->codec[0]) snprintf(fmt, sizeof fmt, "%s", s->codec);
    snprintf(out, (size_t)cap, "%s%s%s%s%s", tags, tags[0] && s->country[0] ? " \xc2\xb7 " : "", s->country,
             (tags[0] || s->country[0]) && fmt[0] ? " \xc2\xb7 " : "", fmt);
    if (!out[0]) snprintf(out, (size_t)cap, "Internet radio");
}

/* ---------- search ---------- */

static pthread_mutex_t smu_ = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t scv_ = PTHREAD_COND_INITIALIZER;
static RadioStatus st_;
static int want_kind_, started_;
static char want_what_[120];

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}
static int jint(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valueint : 0;
}

/* Codecs Sleeve can play; HLS streams are left out. */
static int playable(const cJSON *o)
{
    if (jint(o, "hls")) return 0;
    const char *c = jstr(o, "codec");
    return !c[0] || !strcasecmp(c, "MP3") || !strcasecmp(c, "AAC") || !strcasecmp(c, "AAC+") || !strcasecmp(c, "OGG") ||
           !strcasecmp(c, "OPUS") || !strcasecmp(c, "UNKNOWN");
}

static void run_search(int kind, const char *what)
{
    static const char *const mirrors[] = { "https://de1.api.radio-browser.info", "https://nl1.api.radio-browser.info",
                                           "https://at1.api.radio-browser.info", "https://de2.api.radio-browser.info" };
    char q[400];
    char *w = net_escape(what);
    const char *common = "hidebroken=true&order=clickcount&reverse=true&limit=80";
    if (kind == RQ_RADIO_TAG) snprintf(q, sizeof q, "/json/stations/search?tag=%s&%s", w, common);
    else if (kind == RQ_RADIO_NAME) snprintf(q, sizeof q, "/json/stations/search?name=%s&%s", w, common);
    else if (kind == RQ_RADIO_LOCAL) snprintf(q, sizeof q, "/json/stations/search?countrycode=%s&%s", w, common);
    else snprintf(q, sizeof q, "/json/stations/search?%s", common);
    free(w);
    char err[200] = "", *body = NULL;
    cJSON *j = NULL;
    static int good = 0;   /* the mirror that answered last time goes first */
    for (int k = 0; k < (int)ARRAY_LEN(mirrors) && !j; k++) {
        int m = (good + k) % (int)ARRAY_LEN(mirrors);
        char url[600];
        snprintf(url, sizeof url, "%s%s", mirrors[m], q);
        free(body);
        body = NULL;
        long code = net_get(url, NULL, NULL, NULL, &body, NULL, 8 << 20, 20, err, sizeof err);
        if (code == 200 && body) j = cJSON_Parse(body);
        if (j) good = m;
    }
    free(body);
    Station *hits = NULL;
    int n = 0;
    const cJSON *o;
    cJSON_ArrayForEach(o, j) {
        if (!playable(o) || n >= 60) continue;
        const char *url = jstr(o, "url_resolved");
        if (!url[0]) url = jstr(o, "url");
        if (!url[0]) continue;
        hits = xrealloc(hits, sizeof(Station) * (n + 1));
        Station *s = &hits[n++];
        memset(s, 0, sizeof *s);
        snprintf(s->name, sizeof s->name, "%s", jstr(o, "name"));
        str_trim(s->name);
        snprintf(s->url, sizeof s->url, "%s", url);
        snprintf(s->logo, sizeof s->logo, "%s", jstr(o, "favicon"));
        snprintf(s->tags, sizeof s->tags, "%s", jstr(o, "tags"));
        snprintf(s->country, sizeof s->country, "%s", jstr(o, "countrycode"));
        snprintf(s->codec, sizeof s->codec, "%s", jstr(o, "codec"));
        if (!strcasecmp(s->codec, "UNKNOWN")) s->codec[0] = 0;
        s->bitrate = jint(o, "bitrate");
        snprintf(s->uuid, sizeof s->uuid, "%s", jstr(o, "stationuuid"));
        clean(s->name);
    }
    int parsed = j != NULL;
    cJSON_Delete(j);
    pthread_mutex_lock(&smu_);
    free(st_.hits);
    st_.hits = hits;
    st_.nhits = n;
    st_.ok = parsed;
    snprintf(st_.err, sizeof st_.err, "%s", parsed ? "" : err[0] ? err : "The station directory didn't answer");
    pthread_mutex_unlock(&smu_);
}

static void *search_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&smu_);
    for (;;) {
        if (!want_kind_) { pthread_cond_wait(&scv_, &smu_); continue; }
        int kind = want_kind_;
        char what[120];
        snprintf(what, sizeof what, "%s", want_what_);
        want_kind_ = 0;
        st_.busy = 1;
        st_.kind = kind;
        snprintf(st_.what, sizeof st_.what, "%s", what);
        pthread_mutex_unlock(&smu_);
        run_search(kind, what);
        pthread_mutex_lock(&smu_);
        st_.busy = want_kind_ != 0;
        st_.gen++;
    }
    return NULL;
}

void radio_search(int kind, const char *what)
{
    pthread_mutex_lock(&smu_);
    if (!started_) {
        started_ = 1;
        pthread_t t;
        pthread_create(&t, NULL, search_thread, NULL);
        pthread_detach(t);
    }
    want_kind_ = kind;
    snprintf(want_what_, sizeof want_what_, "%s", what ? what : "");
    st_.busy = 1;
    st_.kind = kind;
    snprintf(st_.what, sizeof st_.what, "%s", want_what_);
    pthread_cond_broadcast(&scv_);
    pthread_mutex_unlock(&smu_);
}

void radio_status_lock(RadioStatus **s) { pthread_mutex_lock(&smu_); *s = &st_; }
void radio_status_unlock(void) { pthread_mutex_unlock(&smu_); }
