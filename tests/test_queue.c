/* Queue tests for the player. Includes daemon.c itself, with a fake GStreamer
 * whose clock the test moves and fake files that last four seconds each, so
 * the real audio thread runs. Build and run with tests/run.sh. */
#include <assert.h>
#include <sys/types.h>
#ifdef __APPLE__
#define SOCK_CLOEXEC 0
#define accept4(s, a, l, f) accept(s, a, l)
#endif
#define WAIT_SCALE 0.05   /* the fake clock below runs fast */
#include "../src/daemon.c"

/* ---------- fakes ---------- */

#define TRACK_SECS 4.0
struct Decoder { long at; char path[64]; };
static char opened[64][64];
static volatile int nopened;
static volatile int open_delay_ms;

Decoder *decoder_open(const char *p)
{
    if (open_delay_ms) usleep(open_delay_ms * 1000);
    if (strstr(p, "bad")) return NULL;
    Decoder *d = calloc(1, sizeof *d);
    snprintf(d->path, sizeof d->path, "%s", p);
    if (nopened < 64) snprintf(opened[nopened], sizeof opened[0], "%s", p);
    nopened++;
    return d;
}
Decoder *decoder_open_ex(const char *p, volatile int *c, char *e, int n) { (void)p; (void)c; snprintf(e, n, "no radio here"); return NULL; }
int decoder_is_live(Decoder *d) { (void)d; return 0; }
void decoder_live_info(DecoderLive *o) { memset(o, 0, sizeof *o); }
long decoder_read(Decoder *d, int16_t *pcm, long n)
{
    long left = (long)(TRACK_SECS * OUT_RATE) - d->at;
    if (n > left) n = left;
    memset(pcm, 0, n * OUT_CH * 2);
    d->at += n;
    return n;
}
int decoder_seek(Decoder *d, double s) { d->at = (long)(s * OUT_RATE); return 0; }
double decoder_length(Decoder *d) { (void)d; return TRACK_SECS; }
void decoder_close(Decoder *d) { free(d); }
double decode_duration(const char *p) { (void)p; return TRACK_SECS; }
int tags_read(const char *p, TagInfo *t) { (void)p; memset(t, 0, sizeof *t); return -1; }

static volatile int wifi_off;
int net_up(void) { return !wifi_off; }
int remote_cached(const char *p, char *o, int c) { if (!strstr(p, "kept")) return 0; snprintf(o, c, "%s", p + 4); return 1; }
int remote_fetch(const char *p, char *o, int c, volatile int *x, volatile int *pc, char *e, int n)
{ (void)p; (void)o; (void)c; (void)x; (void)pc; snprintf(e, n, "offline"); return -1; }
void remote_fetch_note(char *o, int c) { (void)c; o[0] = 0; }
void remote_cache_trim(long long m) { (void)m; }
int net_download(const char *u, const char *p, volatile int *c, void (*g)(long long, long long), char *e, int n)
{ (void)u; (void)p; (void)c; (void)g; (void)e; (void)n; return -1; }
int pod_is_path(const char *p) { return p && !strncmp(p, "pod:", 4); }
int pod_downloaded(const char *p, char *o, int c) { (void)p; (void)o; (void)c; return 0; }
int pod_fetch(const char *p, char *o, int c, volatile int *x, volatile int *pc, char *e, int n)
{ (void)p; (void)o; (void)c; (void)x; (void)pc; snprintf(e, n, "offline"); return -1; }
int pod_lookup(const char *p, PodFeed *f, PodEp *e) { (void)p; (void)f; (void)e; return -1; }
void pod_set_played(const char *p, int on) { (void)p; (void)on; }
void pod_remove_download(const char *p) { (void)p; }
int is_stream_url(const char *p) { return p && !strncmp(p, "http", 4); }
void scrobble_start(void) {}
void scrobble_tick(const char *p, int a, double d) { (void)p; (void)a; (void)d; }
void connect_start(ConnectEvent e, int (*v)(void)) { (void)e; (void)v; }
void connect_stop(void) {}
void connect_wake(void) {}
int connect_state(void) { return 0; }
void connect_send(const char *f, ...) { (void)f; }
long connect_read(void *b, size_t n, int ms) { (void)b; (void)n; (void)ms; return 0; }
void connect_drain(void) {}
int connect_signed_in(void) { return 0; }
void connect_forget(void) {}

static pthread_mutex_t gm = PTHREAD_MUTEX_INITIALIZER;
static double clock_s, pushed_s;
static int flushes;
static int f_state(void *p, int st)
{
    (void)p;
    pthread_mutex_lock(&gm);
    if (st == GST_STATE_READY) { clock_s = pushed_s = 0; flushes++; }
    pthread_mutex_unlock(&gm);
    return 1;
}
static int f_pos(void *p, int f, int64_t *o)
{
    (void)p; (void)f;
    pthread_mutex_lock(&gm);
    *o = (int64_t)(MIN(clock_s, pushed_s) * 1e9);
    pthread_mutex_unlock(&gm);
    return 1;
}
static size_t f_len;
static void *f_new(void *a, size_t n, void *b) { (void)a; (void)b; f_len = n; return calloc(1, 128); }
static size_t f_fill(void *b, size_t o, const void *s, size_t n) { (void)b; (void)o; (void)s; return n; }
static int f_push(void *s, void *b)
{
    (void)s;
    free(b);
    pthread_mutex_lock(&gm);
    pushed_s += (double)f_len / BYTES_PER_SEC;
    pthread_mutex_unlock(&gm);
    return 0;
}
static void f_set(void *o, const char *k, ...) { (void)o; (void)k; }
static volatile long level_reads;
static void f_get(void *o, const char *k, ...)
{
    va_list ap;
    (void)o;
    level_reads++;
    va_start(ap, k);
    uint64_t *v = va_arg(ap, uint64_t *);
    va_end(ap);
    pthread_mutex_lock(&gm);
    *v = pushed_s > clock_s ? (uint64_t)((pushed_s - clock_s) * BYTES_PER_SEC) : 0;
    pthread_mutex_unlock(&gm);
}

/* ---------- helpers ---------- */

static int fails_;
#define CHECK(c, ...) do { if (!(c)) { fails_++; printf("    FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *cmd(const char *fmt, ...)
{
    static char out[4096];
    char line[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    handle(line, out, sizeof out);
    return out;
}
static void write_queue(const char *file, const char *names)
{
    FILE *f = fopen(file, "w");
    char b[512], *s;
    snprintf(b, sizeof b, "%s", names);
    for (char *t = strtok_r(b, " ", &s); t; t = strtok_r(NULL, " ", &s)) fprintf(f, "%s\n", t);
    fclose(f);
}
static void load(const char *names, int start)
{
    write_queue(QUEUE_FILE, names);
    cmd("STOP");
    usleep(30000);
    shuffle_ = repeat_ = 0;
    nopened = 0;
    cmd("LOAD %d 0 %s", start, QUEUE_FILE);
    usleep(80000);
}
/* Moves the clock on in small steps, as the main loop sees it. */
static void run(double secs)
{
    for (double t = 0; t < secs; t += 0.25) {
        pthread_mutex_lock(&gm);
        if (clock_s < pushed_s) clock_s += 0.25;
        pthread_mutex_unlock(&gm);
        usleep(25000);
        pthread_mutex_lock(&M);
        update_position();
        pthread_mutex_unlock(&M);
    }
}
static const char *now(void) { return nq_ && state_ != ST_STOPPED ? q_[cur_] : "(stopped)"; }

/* What plays from here to the end must be the play order from here to the end. */
static void follows_order(const char *what)
{
    char want[32][64];
    int n = 0;
    for (int i = cur_; i < nq_ && n < 32; i++) snprintf(want[n++], 64, "%s", q_[i]);
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 40 && strcmp(now(), want[i]); k++) run(0.25);
        CHECK(!strcmp(now(), want[i]), "%s: song %d should be %s, got %s", what, i + 1, want[i], now());
        if (strcmp(now(), want[i])) return;
        run(1.5);
    }
}

/* ---------- tests ---------- */

static void t_plain(void) { load("a b c d", 0); follows_order("plain"); run(8); CHECK(state_ == ST_STOPPED, "should stop at the end"); }
static void t_shuffle(void)
{
    load("a b c d e f g h", 5);
    run(1);
    cmd("SHUFFLE 1");
    CHECK(!strcmp(now(), "f"), "shuffle keeps the song, got %s", now());
    follows_order("shuffle on in the first song");
}
static void t_unshuffle(void)
{
    load("a b c d e f", 3);
    run(1);
    cmd("SHUFFLE 1");
    run(0.5);
    cmd("SHUFFLE 0");
    follows_order("shuffle off again");
}
static void t_remove(void) { load("a b c d e", 2); run(1); cmd("REMOVE 0"); follows_order("remove an earlier song"); }
static void t_move(void) { load("a b c d e", 2); run(1); cmd("MOVE 0 4"); follows_order("move an earlier song to the end"); }
static void t_insert(void)
{
    load("a b c", 0);
    run(1);
    write_queue(DATA_DIR "/ins", "x y");
    cmd("PLAYNEXT %s", DATA_DIR "/ins");
    follows_order("play next");
}
static void t_bad(void)
{
    load("a bad1 bad2 b c", 0);
    run(8);
    CHECK(!strcmp(now(), "b") || !strcmp(now(), "c"), "broken files are skipped, got %s", now());
}
static void t_all_bad(void)
{
    load("bad1 bad2 bad3", 0);
    CHECK(state_ == ST_STOPPED, "nothing playable: stop");
    load("a bad1", 0);
    repeat_ = 1;
    run(10);
    CHECK(!strcmp(now(), "a"), "repeat all goes round a broken file, got %s", now());
    load("bad1 bad2", 0);
    repeat_ = 1;
    cmd("JUMP 0");
    usleep(150000);
    CHECK(state_ == ST_STOPPED, "repeat all with nothing playable: stop");
}
static void t_server(void)
{
    load("a srv:x/1 srv:x/2 srv:x/3 b", 0);
    run(8);
    CHECK(state_ == ST_STOPPED, "three server songs failing in a row: stop, got %s", now());
    load("a srv:x/1 b", 0);
    run(6);
    CHECK(!strcmp(now(), "b"), "one failing: carry on, got %s", now());
}
static void t_offline(void)
{
    wifi_off = 1;
    load("a srv:x/1 srv:x/2 srv:x/3 srv:x/4 srv:x/kept", 0);
    run(6);
    CHECK(!strcmp(now(), "srv:x/kept"), "no Wi-Fi: on to the next song that is here, got %s", now());
    load("a srv:x/1 srv:x/kept", 0);
    cmd("NEXT");
    run(1);
    CHECK(!strcmp(now(), "srv:x/kept"), "no Wi-Fi: Next skips what isn't here, got %s", now());
    load("srv:x/1 b", 0);
    run(1);
    CHECK(state_ == ST_STOPPED && fetch_err_[0], "no Wi-Fi: a song asked for says why it can't play, got %s", now());
    wifi_off = 0;
}
static void t_no_gap(void)
{
    load("a b c d e", 0);
    for (int k = 0; k < 60 && strcmp(now(), "b"); k++) run(0.25);
    run(1);
    int before = flushes;
    cmd("MOVE 3 4");
    cmd("REMOVE 4");
    usleep(50000);
    CHECK(flushes == before, "editing later songs cuts the sound (%d restarts)", flushes - before);
    follows_order("after an edit in the second song");
}
static void t_ahead(void)
{
    /* the next song is already decoding when the order changes */
    load("a b c d", 0);
    run(3.75);
    usleep(50000);
    CHECK(!strcmp(now(), "a"), "still in the first, got %s", now());
    cmd("MOVE 3 1");
    follows_order("edit while the next song is decoding");
    load("a", 0);
    run(3.75);
    write_queue(DATA_DIR "/ins", "z");
    cmd("ADD %s", DATA_DIR "/ins");
    follows_order("add a song in the last half second");
}
static void t_edit_while_opening(void)
{
    load("a b c d", 0);
    open_delay_ms = 400;   /* a slow card, or a server song being fetched */
    run(3.75);
    cmd("MOVE 3 1");
    usleep(900000);
    open_delay_ms = 0;
    follows_order("edit while the next song is opening");
}
static void t_crossfade(void)
{
    cfg.crossfade = 1;
    load("a b c d e f", 2);
    run(1);
    cmd("SHUFFLE 1");
    follows_order("shuffle with crossfade on");
    load("a b", 1);
    repeat_ = 1;
    run(2.75);   /* a is fading in, not heard yet: take it away */
    cmd("REMOVE 0");
    run(3);
    CHECK(nq_ == 1 && !strcmp(now(), "b"), "removing the song fading in, got %s", now());
    cfg.crossfade = 0;
}
static void t_full_disk(void)
{
    /* a write that fails must leave the old file alone */
    const char *p = DATA_DIR "/keep";
    write_queue(p, "precious");
    FILE *f = fopen(DATA_DIR "/keep.tmp", "w");
    fputs("half", f);
    fflush(f);
    close(fileno(f));      /* the next write to it fails, as on a full drive */
    fputs(" a file", f);
    CHECK(commit_file(f, DATA_DIR "/keep.tmp", p) != 0, "a failed write must be noticed");
    char *d = NULL;
    CHECK(!read_file(p, &d, NULL) && !strcmp(d, "precious\n"), "the old file must survive");
    CHECK(access(DATA_DIR "/keep.tmp", F_OK), "the half-written file must go");
    free(d);
}
static void t_sounds(void)
{
    /* each pair of headphones gets its own sound; the rest share one */
    unlink(SOUND_FILE);
    Sound shared, own;
    sound_simple(&shared, 1, (int[5]){ 0 }, 0);
    sound_simple(&own, 7, (int[]){ 1, 2, 3, 4, 5 }, -2);
    own.balance = 3; own.mono = 1;
    pthread_mutex_lock(&M);
    cfg.bass = 4;
    bt_set("Buds", 0);
    CHECK(cfg.bass == 4 && !sound_dev_[0], "nothing stored: the sound stays");
    sound_shared_set(&shared);
    sound_device_set("Buds", &own);
    int rev = sound_rev_;
    sound_for(bt_);
    CHECK(cfg.bass == 7 && cfg.mono == 1 && !strcmp(sound_dev_, "Buds") && sound_rev_ == rev + 1, "their own sound comes on");
    bt_set("", 0);
    CHECK(cfg.bass == 7, "an empty answer from Bluetooth is not a disconnect");
    bt_set("Buds", 0);
    bt_set("", 1);
    CHECK(cfg.bass == 1 && !cfg.mono && !sound_dev_[0], "gone: back to the shared sound");
    bt_set("Buds", 0);
    bt_set("Speaker", 0);
    CHECK(cfg.bass == 1, "another pair has the shared one");
    bt_set("", 1);
    cfg.bass = 0;
    pthread_mutex_unlock(&M);
    unlink(SOUND_FILE);
}
static void t_bookmark(void)
{
    /* what the UI sends to play a bookmark in a book with a saved place */
    write_queue(QUEUE_FILE, "a b c");
    cmd("LOAD 1 0 %s", QUEUE_FILE);
    cmd("SEEK 2.5");
    cmd("PLAY");
    usleep(80000);
    run(0.5);
    CHECK(!strcmp(now(), "b") && pos_ >= 2.5 && pos_ < 3.6, "plays b from the bookmark, got %s at %.1f", now(), pos_);
}
static void t_sleep_queue(void)
{
    load("a b c d", 2);
    run(1);
    cmd("SLEEP queue");
    cmd("SHUFFLE 1");
    pthread_mutex_lock(&M);
    sleep_tick(now_ms());
    pthread_mutex_unlock(&M);
    CHECK(state_ == ST_PLAYING, "shuffling must not set off the end-of-queue timer");
    cmd("SLEEP 0");
}

static volatile long level_reads;
/* Nothing playing must cost nothing: no looking at the queue, no waking up. */
static void t_idle(void)
{
    load("a b c d e f", 0);
    run(1);
    cmd("PAUSE");
    usleep(150000);
    long before = level_reads;
    usleep(600000);
    CHECK(level_reads - before <= 1, "paused: the player woke %ld times", level_reads - before);
    double at = pos_;
    pthread_mutex_lock(&M);
    park();
    update_position();
    pthread_mutex_unlock(&M);
    CHECK(parked_ && fabs(pos_ - at) < 0.3 && !strcmp(now(), "a"), "closing the output keeps the place, got %s at %.1f", now(), pos_);
    cmd("VOL 50");
    cmd("REMOVE 5");
    cmd("PLAY");
    usleep(80000);
    run(0.5);
    CHECK(!parked_ && state_ == ST_PLAYING && pos_ >= at && pos_ < at + 1.5, "plays on from there, got %.1f, was %.1f", pos_, at);
    follows_order("after the output was closed");
    load("a b c", 0);
    run(1);
    cmd("PAUSE");
    pthread_mutex_lock(&M);
    park();
    pthread_mutex_unlock(&M);
    cmd("NEXT");
    CHECK(!strcmp(now(), "b") && state_ == ST_PAUSED, "Next while closed stays paused, got %s", now());
    cmd("TOGGLE");
    usleep(80000);
    follows_order("next, then play");
}
/* What the headphone buttons do is a setting, and a press of play waits only
 * when pressing it twice does something. */
static void press(int code) { char ev[40]; snprintf(ev, sizeof ev, "BTavrcpCommand %d", code); bt_event(ev); }
static void t_buttons(void)
{
    settings_reset();
    load("a b c d", 0);
    press(3); CHECK(!strcmp(now(), "b"), "next");
    press(0); CHECK(state_ == ST_PAUSED && !play_due_, "play acts at once");
    press(0); CHECK(state_ == ST_PLAYING, "and again");
    cfg.button[0][HB_PLAY2] = HA_PREV;
    cfg.button[0][HB_NEXT] = HA_QUIETER;
    cfg.button[0][HB_PREV] = HA_BOOKMARK;
    settings_save(); cfg.button[0][HB_NEXT] = 0; settings_load();
    CHECK(cfg.button[0][HB_NEXT] == HA_QUIETER && cfg.button[1][HB_NEXT] == HA_SAME, "settings kept");
    press(1); CHECK(state_ == ST_PLAYING && button_tick(now_ms()) < 1000, "waits for a second press");
    pthread_mutex_lock(&M); pos_ = 0; pthread_mutex_unlock(&M);
    press(1); CHECK(!strcmp(now(), "a") && !play_due_, "twice: previous, got %s", now());
    press(1); button_tick(now_ms() + PLAY_TWICE_MS + 1);
    CHECK(state_ == ST_PAUSED && !play_due_, "once: pauses");
    vol_pct = 50; press(3); CHECK(vol_pct == 40, "quieter");
    unlink(DATA_DIR "/bookmarks.tsv");
    press(4);
    char *d = NULL;
    CHECK(!read_file(DATA_DIR "/bookmarks.tsv", &d, NULL) && strstr(d, q_[cur_]), "bookmarked");
    free(d);
    unlink(DATA_DIR "/bookmarks.tsv");
    dur_ = 3000; cfg.button[1][HB_NEXT] = HA_FWD;
    CHECK(button_action(HB_NEXT) == HA_FWD && button_action(HB_PREV) == HA_BOOKMARK, "long files have their own");
    settings_reset();
}
/* How far ahead songs are fetched is a setting. */
static void t_fetch_ahead(void)
{
    settings_reset();
    load("a b c d e", 0);
    pthread_mutex_lock(&M);
    char *was = q_[3];
    q_[3] = "srv:00000000/none";
    char *w2 = fetch_next(cfg.ahead), *w3 = fetch_next(3), *w50 = fetch_next(50);
    CHECK(cfg.ahead == 2 && !w2, "two ahead doesn't reach it");
    CHECK(w3 && !strcmp(w3, q_[3]) && w50, "three ahead does");
    cur_ = 3;
    char *w0 = fetch_next(0);
    CHECK(w0 != NULL, "the one that plays is always fetched");
    state_ = ST_STOPPED;
    CHECK(!fetch_next(50), "nothing while stopped");
    cur_ = 0; q_[3] = was;
    free(w0); free(w3); free(w50);
    pthread_mutex_unlock(&M);
}
/* Nothing connected: no point in playing on. */
static void t_alone(void)
{
    load("a b c d", 0);
    run(1);
    pthread_mutex_lock(&M);
    bt_[0] = 0;
    double from = pos_;
    CHECK(!alone_tick(1000) && alone_at_ > 0, "starts counting");
    pthread_mutex_unlock(&M);
    cmd("REMOVE 3");
    run(5);
    pthread_mutex_lock(&M);
    CHECK(!strcmp(now(), "b") && alone_tick(1000 + ALONE_MS + 1), "a minute later it is time to pause");
    alone_pause();
    CHECK(state_ == ST_PAUSED && !strcmp(now(), "a") && fabs(pos_ - from) < 0.01, "pauses where that began, got %s at %.1f", now(), pos_);
    alone_tick(90000);
    CHECK(no_phones_, "and says why");
    pthread_mutex_unlock(&M);
    cmd("PLAY");
    pthread_mutex_lock(&M);
    snprintf(bt_, sizeof bt_, "Buds");
    CHECK(!alone_tick(99000) && !no_phones_ && !alone_at_, "connected: plays on");
    pthread_mutex_unlock(&M);
    follows_order("after the headphones came");
    bt_[0] = 0;
}
/* Screen asleep: seconds of sound are decoded at a time, and edits still hold. */
static void t_far(void)
{
    cmd("SCREEN 0");
    load("a b c d e f g h", 0);
    CHECK(pushed_s > 6, "fills far ahead, got %.1f s", pushed_s);
    long before = level_reads;
    run(4);
    CHECK(level_reads - before < 12, "decodes in bursts, looked %ld times", level_reads - before);
    cmd("MOVE 7 2");
    follows_order("edit with songs decoded far ahead");
    load("a b c d e f", 3);
    cmd("SHUFFLE 1");
    follows_order("shuffle with songs decoded far ahead");
    cmd("SCREEN 1");
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*f)(void); } tests[] = {
        { "plain", t_plain }, { "shuffle", t_shuffle }, { "unshuffle", t_unshuffle }, { "remove", t_remove },
        { "move", t_move }, { "insert", t_insert }, { "broken files", t_bad }, { "nothing playable", t_all_bad },
        { "server songs", t_server }, { "no Wi-Fi", t_offline }, { "no gap on edits", t_no_gap }, { "edit while decoding ahead", t_ahead },
        { "edit while opening", t_edit_while_opening }, { "sleep at queue end", t_sleep_queue },
        { "headphone sounds", t_sounds }, { "bookmark", t_bookmark }, { "crossfade", t_crossfade }, { "full disk", t_full_disk },
        { "idle costs nothing", t_idle }, { "no headphones", t_alone }, { "headphone buttons", t_buttons }, { "fetching ahead", t_fetch_ahead }, { "decoding far ahead", t_far },
    };
    mkdir_p(DATA_DIR);
    settings_load();
    cfg.crossfade = 0;
    screen_on_ = clients_ = 1;
    gst.set_state = f_state; gst.query_position = f_pos; gst.buffer_new_allocate = f_new; gst.buffer_fill = f_fill;
    gst.push_buffer = f_push; gst.g_object_set = f_set; gst.g_object_get = f_get;
    pthread_t th;
    pthread_create(&th, NULL, audio_thread, NULL);
    int bad = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (size_t i = 0; i < ARRAY_LEN(tests); i++) {
        if (argc > 1 && !strstr(tests[i].name, argv[1])) continue;
        int was = fails_;
        tests[i].f();
        printf("%s  %s\n", fails_ == was ? "ok  " : "FAIL", tests[i].name);
        bad += fails_ != was;
    }
    printf("%d of %zu failed\n", bad, ARRAY_LEN(tests));
    return bad != 0;
}
