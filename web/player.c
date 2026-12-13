/* The browser demo's player, included at the end of ui.c. It keeps a queue and
 * a clock and answers what the real one (daemon.c) answers; there is no sound. */
static struct {
    char **q, **orig;        /* what plays, in order; orig: before shuffling */
    int n, cur, st, vol, shuf, rep, qv, sleep;   /* sleep: ST_* of the daemon: 0 off, 1 time, 2 track, 3 queue */
    double pos, at, sleep_at, fetch_from;
    char sleep_song[1024], title[200];
} P_ = { .vol = 60 };

static const char *p_now(void) { return P_.n && P_.cur < P_.n ? P_.q[P_.cur] : ""; }
static int p_radio(const char *p) { return !strncmp(p, "http", 4) || !strncmp(p, "radio:", 6); }
static double p_len(const char *p)
{
    PodEp e;
    int t = lib ? library_find(lib, p) : -1;
    if (t >= 0) return lib->tracks[t].dur;
    if (!strncmp(p, "pod:", 4) && !pod_lookup(p, NULL, &e)) return e.dur;
    return p_radio(p) ? 0 : 200;
}
static double p_speed(const char *p)
{
    int t = library_find(lib, p);
    char *d;
    double v = !strncmp(p, "pod:", 4) ? cfg.pod_speed : 100;
    if (t >= 0 && is_book(&lib->tracks[t]) && !read_file(SPEED_FILE, &d, NULL)) {
        for (char *l = strtok(d, "\n"); l; l = strtok(NULL, "\n")) { char *tab = strchr(l, '\t'); if (tab && !strcmp(tab + 1, p)) v = atof(l); }
        free(d);
    }
    return v > 0 ? v : 100;
}
static void p_start(int i, double pos, int paused)
{
    if (!P_.n) return;
    P_.cur = CLAMP(i, 0, P_.n - 1);
    P_.pos = pos;
    P_.st = paused ? ST_PAUSED : ST_PLAYING;
    P_.at = now_ms();
    P_.fetch_from = !strncmp(p_now(), "pod:", 4) && !pos ? now_ms() : 0;
    FILE *f = fopen(DATA_DIR "/history.tsv", "a");
    if (f) { fprintf(f, "%ld\t%s\n", (long)time(NULL), p_now()); fclose(f); }
}
/* A song over: the next, the same again, or the end. */
static void p_over(int forced)
{
    int next = P_.rep == 2 && !forced ? P_.cur : P_.cur + 1;
    if (P_.sleep == 2) { P_.sleep = 0; p_start(MIN(next, P_.n - 1), 0, 1); return; }
    if (next >= P_.n) {
        if (P_.sleep == 3 || !P_.rep) { P_.sleep = 0; P_.st = ST_STOPPED; P_.pos = 0; P_.cur = 0; return; }
        next = 0;
    }
    p_start(next, 0, P_.st == ST_PAUSED);
}
static void p_clock(void)
{
    double now = now_ms();
    if (P_.fetch_from && now - P_.fetch_from < 2600) P_.at = now;
    else P_.fetch_from = 0;
    if (P_.st == ST_PLAYING) P_.pos += (now - P_.at) / 1000 * p_speed(p_now()) / 100;
    P_.at = now;
    double len = p_len(p_now());
    while (P_.st == ST_PLAYING && len > 0 && P_.pos >= len) {
        double over = P_.pos - len;
        p_over(0);
        P_.pos = MIN(over, 5);   /* the page may have been away for hours */
        len = p_len(p_now());
    }
    if (P_.sleep == 1 && now >= P_.sleep_at) { P_.sleep = 0; if (P_.st == ST_PLAYING) P_.st = ST_PAUSED; }
    /* nothing connected: the Kindle has no speaker */
}
static char **p_list(const char *file, int *n)
{
    char *d, **l = NULL;
    *n = 0;
    if (read_file(file, &d, NULL)) return NULL;
    for (char *s = strtok(d, "\r\n"); s; s = strtok(NULL, "\r\n")) {
        if (*s == '#' || !*s) continue;
        l = xrealloc(l, sizeof *l * (size_t)(*n + 1));
        l[(*n)++] = xstrdup(s);
    }
    free(d);
    return l;
}
static void p_mix(int from)
{
    for (int i = P_.n - 1; i > from; i--) {
        int k = from + rand() % (i - from + 1);
        char *t = P_.q[i]; P_.q[i] = P_.q[k]; P_.q[k] = t;
    }
}
/* orig follows q: gains what it gained, loses what it lost. */
static void p_orig(void)
{
    char **o = xmalloc(sizeof *o * (size_t)(P_.n + 1));
    int n = 0, k = 0;
    static int was;
    for (int i = 0; i < was; i++) { for (k = 0; k < P_.n && P_.q[k] != P_.orig[i]; k++) {} if (k < P_.n) o[n++] = P_.orig[i]; }
    for (int i = 0; i < P_.n; i++) { for (k = 0; k < n && o[k] != P_.q[i]; k++) {} if (k == n) o[n++] = P_.q[i]; }
    free(P_.orig);
    P_.orig = o;
    was = n;
}

static int web_player(const char *cmd, char *out, size_t cap)
{
    char c[16] = "";
    const char *arg = strchr(cmd, ' ');
    snprintf(c, sizeof c, "%.*s", (int)(arg ? arg - cmd : (long)strlen(cmd)), cmd);
    arg = arg ? arg + 1 : "";
    p_clock();
    snprintf(out, cap, "OK");
    if (!strcmp(c, "STATUS")) {
        const char *p = p_now();
        int live = p_radio(p) && P_.st == ST_PLAYING, left = P_.sleep == 1 ? (int)((P_.sleep_at - now_ms()) / 1000) : P_.sleep ? -P_.sleep + 1 : 0;
        snprintf(out, cap, "OK\tst=%d\tcur=%d\tn=%d\tpos=%.2f\tdur=%.2f\tvol=%d\tshuf=%d\trep=%d\tqv=%d\tsleep=%d\tspeed=%.0f\tbt=%s\tsdev=%s\tfetch=%d\tlive=%d\tltitle=%s\tpath=%s",
                 P_.st, P_.cur, P_.n, P_.pos, p_len(p), P_.vol, P_.shuf, P_.rep, P_.qv, left, p_speed(p), web_headphones(), web_headphones(),
                 P_.fetch_from ? (int)((now_ms() - P_.fetch_from) / 26) : -1, live ? 1 : 0, live ? "Marlow Reed - Lanterns on the Canal" : "", p);
    } else if (!strcmp(c, "LOAD")) {
        int start = 0, sh = 0, n;
        char file[512] = "";
        sscanf(arg, "%d %d %511[^\n]", &start, &sh, file);
        char **l = p_list(file, &n);
        if (!n) { snprintf(out, cap, "ERR empty"); return 0; }
        P_.q = l; P_.n = n; P_.shuf = sh; P_.qv++; p_orig();
        if (sh) { char *t = l[0]; l[0] = l[CLAMP(start, 0, n - 1)]; l[CLAMP(start, 0, n - 1)] = t; p_mix(1); start = 0; }
        char *d;
        double from = 0;
        int t = library_find(lib, l[CLAMP(start, 0, n - 1)]);
        if (cfg.resume && t >= 0 && is_book(&lib->tracks[t]) && !read_file(DATA_DIR "/resume.tsv", &d, NULL)) {
            for (char *s = strtok(d, "\n"); s; s = strtok(NULL, "\n")) { char *tab = strchr(s, '\t'); if (tab && !strcmp(tab + 1, lib->tracks[t].path)) from = atof(s); }
            free(d);
        }
        p_start(start, from, 0);
    } else if (!strcmp(c, "TOGGLE") || !strcmp(c, "PLAY") || !strcmp(c, "PAUSE")) {
        int play = !strcmp(c, "PLAY") || (!strcmp(c, "TOGGLE") && P_.st != ST_PLAYING);
        if (play && P_.n) P_.st = ST_PLAYING;
        else if (!play && P_.st == ST_PLAYING) P_.st = ST_PAUSED;
    } else if (!strcmp(c, "NEXT")) { if (P_.n) p_over(1); }
    else if (!strcmp(c, "PREV")) p_start(P_.pos > 3 ? P_.cur : P_.cur - 1, 0, P_.st == ST_PAUSED);
    else if (!strcmp(c, "SEEK")) P_.pos = CLAMP(atof(arg), 0, MAX(p_len(p_now()) - 1, 0));
    else if (!strcmp(c, "JUMP")) p_start(atoi(arg), 0, 0);
    else if (!strcmp(c, "VOLUP") || !strcmp(c, "VOLDOWN")) P_.vol = CLAMP(P_.vol + (c[3] == 'U' ? 10 : -10), 0, 100);
    else if (!strcmp(c, "VOL")) P_.vol = CLAMP(atoi(arg), 0, 100);
    else if (!strcmp(c, "REPEAT")) P_.rep = CLAMP(atoi(arg), 0, 2);
    else if (!strcmp(c, "SHUFFLE")) {
        P_.shuf = atoi(arg) != 0;
        if (P_.n) {
            char *now = P_.q[P_.cur];
            if (P_.shuf) { P_.q[P_.cur] = P_.q[0]; P_.q[0] = now; p_mix(1); P_.cur = 0; }
            else { p_orig(); memcpy(P_.q, P_.orig, sizeof *P_.q * (size_t)P_.n); for (int i = 0; i < P_.n; i++) if (P_.q[i] == now) P_.cur = i; }
        }
        P_.qv++;
    } else if (!strcmp(c, "QUEUE")) {
        FILE *f = fopen(DATA_DIR "/playorder.m3u", "w");
        if (f) { for (int i = 0; i < P_.n; i++) fprintf(f, "%s\n", P_.q[i]); fclose(f); }
        snprintf(out, cap, "OK\t%d\t%d", P_.n, P_.qv);
    } else if (!strcmp(c, "SLEEP")) {
        P_.sleep = !strcmp(arg, "track") ? 2 : !strcmp(arg, "queue") ? 3 : atof(arg) > 0;
        P_.sleep_at = now_ms() + atof(arg) * 60000;
    } else if (!strcmp(c, "PLAYNEXT") || !strcmp(c, "ADD")) {
        int n, at = !strcmp(c, "ADD") ? P_.n : MIN(P_.cur + 1, P_.n), was = P_.n;
        char **l = p_list(arg, &n);
        if (!n) { snprintf(out, cap, "ERR empty"); return 0; }
        P_.q = xrealloc(P_.q, sizeof *P_.q * (size_t)(P_.n + n));
        memmove(P_.q + at + n, P_.q + at, sizeof *P_.q * (size_t)(P_.n - at));
        memcpy(P_.q + at, l, sizeof *l * (size_t)n);
        P_.n += n;
        P_.qv++;
        p_orig();
        if (!was) p_start(0, 0, 0);
    } else if (!strcmp(c, "REMOVE")) {
        int i = atoi(arg);
        if (i == P_.cur || i < 0 || i >= P_.n) { snprintf(out, cap, "ERR current"); return 0; }
        memmove(P_.q + i, P_.q + i + 1, sizeof *P_.q * (size_t)(P_.n - i - 1));
        P_.n--;
        if (i < P_.cur) P_.cur--;
        P_.qv++;
        p_orig();
    } else if (!strcmp(c, "MOVE")) {
        int a = 0, b = 0;
        sscanf(arg, "%d %d", &a, &b);
        if (a < 0 || a >= P_.n || b < 0 || b >= P_.n) { snprintf(out, cap, "ERR range"); return 0; }
        char *t = P_.q[a], *now = P_.q[P_.cur];
        memmove(P_.q + a, P_.q + a + 1, sizeof *P_.q * (size_t)(P_.n - a - 1));
        memmove(P_.q + b + 1, P_.q + b, sizeof *P_.q * (size_t)(P_.n - b - 1));
        P_.q[b] = t;
        for (int i = 0; i < P_.n; i++) if (P_.q[i] == now) P_.cur = i;
        P_.qv++;
    } else if (!strcmp(c, "STOP") || !strcmp(c, "QUIT")) { P_.st = ST_STOPPED; P_.pos = 0; }
    return 0;
}

/* ---------- what the page calls ---------- */

int web_threads_run(void);
static InputEvent in_[64];
static int nin_;
int  input_open(int w, int h) { return 0; }
int  input_pollfds(struct pollfd *fds, int max) { return 0; }
void input_close(void) {}
void input_rollover(int on) {}
int  input_read(InputEvent *ev, int max)
{
    int n = MIN(nin_, max);
    memcpy(ev, in_, sizeof *ev * (size_t)n);
    memmove(in_, in_ + n, sizeof *ev * (size_t)(nin_ - n));
    nin_ -= n;
    return n;
}
int daemon_main(int argc, char **argv) { return 1; }

void web_touch(int type, int x, int y)
{
    if (type == IN_MOVE && nin_ && in_[nin_ - 1].type == IN_MOVE) nin_--;   /* only where the finger is now */
    if (nin_ < (int)ARRAY_LEN(in_)) in_[nin_++] = (InputEvent){ type, x, y };
}

/* The song on when the demo opens. */
int web_start(void)
{
    char r[64];
    web_popen("lipc-get-prop com.lab126.powerd flIntensity 2>/dev/null");
    if (ui_open()) return -1;
    return 0;
}

/* Milliseconds until the next turn, -1 once Sleeve was left, -2 to start over. */
int web_turn(void)
{
    ui_turn(0, 0);
    if (web_threads_run()) M_.next_tick = now_ms();
    return restart_ ? -2 : quit_ ? -1 : ui_wait();
}

static unsigned char *bytes_;
static size_t nbytes_;
unsigned char *web_backup(size_t *len)
{
    free(bytes_);
    bytes_ = NULL;
    settings_save();   /* there is no file until something is changed */
    if (backup_bytes(0, &bytes_, &nbytes_)) return NULL;
    *len = nbytes_;
    return bytes_;
}
/* NULL when it is in place; then start over. */
const char *web_restore(const unsigned char *d, size_t n)
{
    char name[160];
    const char *err = backup_keep(d, n, name, sizeof name);
    return err ? err : backup_restore(name);
}
