/* Finding, pairing with and running a Sleeve Helper. Included by remote.c. */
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
        if (!strcmp(err, "Not found"))
            snprintf(err, (size_t)cap, "%s", local_helper_is(s) ? "Install the new Sleeve Helper on this Kindle" : "Update the helper first");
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
    if (!r.err[0] && !key[0]) snprintf(r.err, sizeof r.err, "Install the new Sleeve Helper on this Kindle");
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
