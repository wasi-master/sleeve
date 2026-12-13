/* Getting a song ready to play, internet search, and the worker that keeps
 * catalogues fresh. Included by remote.c. */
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
