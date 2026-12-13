/* sleeve daemon: plays the queue in the background, gapless, and answers
 * one-line commands on a Unix socket. Audio path: miniaudio decodes to
 * S16/44.1k/stereo, buffers go into GStreamer `appsrc ! volume ! mixersink`
 * (Amazon's sink, which routes to the connected Bluetooth headphones).
 * GStreamer is loaded with dlopen so no SDK headers are needed. */
#include "common.h"
#include "decode.h"
#include "library.h"
#include "settings.h"
#include "remote.h"
#include "dsp.h"
#include "stretch.h"
#include "podcast.h"
#include "scrobble.h"
#include "stream.h"
#include "connect.h"
#include "net.h"
#include "plays.h"
#include "sound.h"
#include <utime.h>

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* ===================================================================== */
/* GStreamer, by hand                                                      */
/* ===================================================================== */

typedef struct { uint32_t domain; int code; char *message; } GErr;
static struct {
    void (*init)(int *, char ***);
    void *(*parse_launch)(const char *, GErr **);
    void *(*bin_get_by_name)(void *, const char *);
    int (*set_state)(void *, int);
    int (*query_position)(void *, int, int64_t *);
    void *(*buffer_new_allocate)(void *, size_t, void *);
    size_t (*buffer_fill)(void *, size_t, const void *, size_t);
    int (*push_buffer)(void *, void *);
    void *(*get_bus)(void *);
    void *(*bus_pop_filtered)(void *, int);
    void (*parse_error)(void *, GErr **, char **);
    void (*mini_unref)(void *);
    void (*g_object_set)(void *, const char *, ...);
    void (*g_object_get)(void *, const char *, ...);
    void (*g_error_free)(GErr *);
    void (*g_free)(void *);
} gst;

enum { GST_STATE_NULL = 1, GST_STATE_READY = 2, GST_STATE_PAUSED = 3, GST_STATE_PLAYING = 4 };
#define GST_FORMAT_TIME 3
#define GST_MESSAGE_EOS 1
#define GST_MESSAGE_ERROR 2
/* GstBuffer is ABI-stable in 1.x: GstMiniObject is 36 bytes on 32-bit ARM,
 * then the pool pointer, then pts/dts/duration as 64-bit values. */
#define BUF_PTS(b)      (*(uint64_t *)((uint8_t *)(b) + 40))
#define BUF_DURATION(b) (*(uint64_t *)((uint8_t *)(b) + 56))

static int gst_load(void)
{
    void *core = dlopen("libgstreamer-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    void *app = dlopen("libgstapp-1.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    void *gobj = dlopen("libgobject-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    void *glib = dlopen("libglib-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
    if (!core || !app || !gobj || !glib) { logmsg("dlopen: %s", dlerror()); return -1; }
#define SYM(lib, field, name) if (!(*(void **)&gst.field = dlsym(lib, name))) { logmsg("missing %s", name); return -1; }
    SYM(core, init, "gst_init");
    SYM(core, parse_launch, "gst_parse_launch");
    SYM(core, bin_get_by_name, "gst_bin_get_by_name");
    SYM(core, set_state, "gst_element_set_state");
    SYM(core, query_position, "gst_element_query_position");
    SYM(core, buffer_new_allocate, "gst_buffer_new_allocate");
    SYM(core, buffer_fill, "gst_buffer_fill");
    SYM(app, push_buffer, "gst_app_src_push_buffer");
    SYM(core, get_bus, "gst_element_get_bus");
    SYM(core, bus_pop_filtered, "gst_bus_pop_filtered");
    SYM(core, parse_error, "gst_message_parse_error");
    SYM(core, mini_unref, "gst_mini_object_unref");
    SYM(gobj, g_object_set, "g_object_set");
    SYM(gobj, g_object_get, "g_object_get");
    SYM(glib, g_error_free, "g_error_free");
    SYM(glib, g_free, "g_free");
#undef SYM
    gst.init(NULL, NULL);
    return 0;
}

static void *pipe_, *src_, *vol_, *bus_;
#define BYTES_PER_SEC (OUT_RATE * OUT_CH * 2)
/* Sound is decoded in bursts: fill up to the high mark, then sleep until the
 * low one, so the processor rests in between. With the screen in use the marks
 * stay low, since a sound setting is only heard once the queue has played out. */
#define NEAR_HIGH (BYTES_PER_SEC * 3 / 4)
#define NEAR_LOW (BYTES_PER_SEC * 7 / 20)
#define FAR_HIGH (BYTES_PER_SEC * 8)
#define FAR_LOW (BYTES_PER_SEC * 3 / 2)
#ifndef WAIT_SCALE
#define WAIT_SCALE 1.0   /* the tests run a faster clock */
#endif

static int pipeline_create(void)
{
    GErr *err = NULL;
    char desc[512];
    snprintf(desc, sizeof desc,
             "appsrc name=src format=time is-live=false block=false max-bytes=%d "
             "caps=\"audio/x-raw,format=S16LE,layout=interleaved,rate=%d,channels=%d\" "
             "! volume name=vol ! mixersink",
             FAR_HIGH * 2, OUT_RATE, OUT_CH);
    pipe_ = gst.parse_launch(desc, &err);
    if (!pipe_) { logmsg("pipeline: %s", err ? err->message : "?"); return -1; }
    src_ = gst.bin_get_by_name(pipe_, "src");
    vol_ = gst.bin_get_by_name(pipe_, "vol");
    bus_ = gst.get_bus(pipe_);
    return 0;
}

/* ===================================================================== */
/* Player state                                                            */
/* ===================================================================== */

enum { ST_STOPPED, ST_PLAYING, ST_PAUSED };

typedef struct { double t; int idx; double offset, dur, rate; } Segment; /* timeline piece */

static pthread_mutex_t M = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t C = PTHREAD_COND_INITIALIZER;

static char **orig_; static int norig_;   /* queue as loaded */
static char **q_; static int nq_;         /* play order (pointers into orig_) */
static int state_ = ST_STOPPED;
static int vol_pct = 70, shuffle_, repeat_; /* repeat: 0 off, 1 all, 2 one */
static int qv_;                             /* bumps when the queue changes */

/* request from the control thread to the audio thread */
static unsigned gen_;
/* Server songs: the file is fetched before it plays. */
static volatile int fetch_cancel_, fetch_pct_ = -1;
static char fetch_err_[200];
static int fetch_pod_;                     /* the download under way is a podcast episode */
static int connecting_;                    /* opening a radio station */
static int req_idx = -1;
static double req_pos;
static int req_paused;

/* written by the audio thread */
static Segment segs_[8]; static int nsegs_;
static uint64_t pushed_;                   /* frames since the last flush */
static int ended_;                         /* decoder ran out of queue */
/* Queue places the audio thread works from. Queue edits move songs, so these
 * live here, where remap() can keep them on the same song. Under M. */
static int dec_idx_ = -1;                  /* the song being decoded */
static int fade_idx_ = -1;                 /* the one fading in */
static int open_idx_ = -1;                 /* the one being opened to follow on */
static double end_t_;
static int quit_;
static int parked_;                        /* paused a while: the sound output is closed, playing on reopens it */
/* Playing with nothing connected: the Kindle has no speaker, so after a while
 * it pauses where that began. Under M. */
static double alone_at_;                   /* since when; 0 while someone can hear it */
static const char *alone_song_;            /* the q_ entry then */
static double alone_pos_;
static int no_phones_;                     /* it paused for this, for STATUS */
static int screen_on_;                     /* someone is looking at Sleeve (SCREEN 1) */
static int clients_;

/* Wakes the main loop, which otherwise sleeps until something is due. */
static int kick_[2] = { -1, -1 };
static void kick(void)
{
    if (kick_[1] >= 0 && write(kick_[1], "k", 1) < 0) { /* full: it is waking already */ }
}

/* Must hold M. */
static void wait_ms(pthread_cond_t *c, double ms)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    long long ns = ts.tv_nsec + (long long)(ms * 1e6);
    ts.tv_sec += ns / 1000000000;
    ts.tv_nsec = ns % 1000000000;
    pthread_cond_timedwait(c, &M, &ts);
}

/* Called without M. 1 when the queue wants more sound; otherwise it has slept
 * for as long as the queue allows, or until C is signalled. */
static pthread_cond_t FC = PTHREAD_COND_INITIALIZER;   /* for prefetch_thread: the queue, the song or the state changed */
static unsigned fetch_rev_;

static int queue_wants(unsigned my_gen)
{
    static int filling;
    uint64_t level = 0;
    gst.g_object_get(src_, "current-level-bytes", &level, NULL);
    pthread_mutex_lock(&M);
    int near = screen_on_ && clients_;
    uint64_t high = near ? NEAR_HIGH : FAR_HIGH, low = near ? NEAR_LOW : FAR_LOW;
    if (level <= low) filling = 1;
    else if (level >= high) filling = 0;
    int want = filling && !parked_;
    if (!want && gen_ == my_gen && !quit_) {   /* a request that came in meanwhile has already signalled */
        if (state_ == ST_PLAYING) wait_ms(&C, CLAMP((double)(level - MIN(level, low)) / BYTES_PER_SEC * 1000, 20, 5000) * WAIT_SCALE);
        else pthread_cond_wait(&C, &M);   /* paused, and enough is ready */
    }
    pthread_mutex_unlock(&M);
    return want;
}

/* last known position, for STATUS and saving */
static int cur_ = 0;
static double pos_ = 0, dur_ = 0;
static char bt_[128];
static char sound_dev_[128];                /* the headphones whose own sound is on; "" for the shared one */
static int sound_rev_;                      /* bumps when the player changed the sound: the UI rereads it */
static int spot_on_;                        /* the Spotify app plays here: see daemon_spotify.c */
static char tag_path[1024], tag_title[256], tag_artist[256]; /* tags of the current track */

/* sleep timer */
enum { SLEEP_OFF, SLEEP_TIMER, SLEEP_TRACK, SLEEP_QUEUE };
static int sleep_mode;
static double sleep_at;          /* now_ms() deadline for SLEEP_TIMER */
static const char *sleep_track;  /* q_ entry playing when SLEEP_TRACK was set */
static int sleep_last_idx = -1;  /* for SLEEP_QUEUE: index seen last tick */
static double fade_ = 1.0;       /* 1.0 normally, ramps down before the timer stops play */

/* where long files (audiobooks, podcasts) were left */
#define RESUME_MIN_DUR 1200.0
typedef struct { char *path; double pos; } Resume;
static Resume *resume_; static int nresume_;

/* Speeds set for audiobooks, as the UI wrote them. Podcasts share one, a setting. */
typedef struct { char *path; int pct; } Speed;
static Speed *speeds_; static int nspeeds_;

/* Must hold M. */
static void speeds_load(void)
{
    for (int i = 0; i < nspeeds_; i++) free(speeds_[i].path);
    nspeeds_ = 0;
    char *d;
    if (read_file(SPEED_FILE, &d, NULL)) return;
    int cap = 0;
    free(speeds_);
    speeds_ = NULL;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *tab = strchr(line, '\t');
        int pct = atoi(line);
        if (tab && pct >= 50 && pct <= 300) {
            if (nspeeds_ == cap) { cap = cap ? cap * 2 : 32; speeds_ = xrealloc(speeds_, sizeof(Speed) * cap); }
            speeds_[nspeeds_++] = (Speed){ xstrdup(tab + 1), pct };
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
}

/* Must hold M. Percent of the recorded speed a file plays at. */
static volatile int speed_dirty_;          /* a speed changed: the audio thread looks again */
static int speed_of(const char *path)
{
    if (!path || is_stream_url(path)) return 100;
    if (pod_is_path(path)) return cfg.pod_speed;
    for (int i = 0; i < nspeeds_; i++) if (!strcmp(speeds_[i].path, path)) return speeds_[i].pct;
    return 100;
}

static int next_index(int i, int manual)
{
    if (nq_ <= 0) return -1;
    if (repeat_ == 2 && !manual) return i;
    if (i + 1 < nq_) return i + 1;
    return repeat_ == 1 || manual ? 0 : -1;
}

/* Plays without a network: a file, a fetched server song, a downloaded episode. */
static int on_kindle(const char *path)
{
    char tmp[700];
    if (!strncmp(path, "srv:", 4)) return remote_cached(path, tmp, sizeof tmp);
    if (pod_is_path(path)) return pod_downloaded(path, tmp, sizeof tmp);
    return !is_stream_url(path);
}

/* next_index, but with Wi-Fi off the next song that is on the Kindle. With M held. */
static int next_ready(int i, int manual)
{
    int first = next_index(i, manual);
    if (first < 0 || net_up()) return first;
    for (int n = first, k = 0; n >= 0 && k < nq_; n = next_index(n, manual), k++)
        if (on_kindle(q_[n])) return n;
    return first;
}

/* ---------- audio thread ---------- */

/* Volume levelling: the ReplayGain multiplier for a file, 1.0 when off or
 * untagged. Album mode falls back to the track's value. Peaks cap the gain
 * so loud masters are not pushed into clipping. */
static volatile int levelling_dirty;
static float track_gain(const char *path)
{
    if (!path || cfg.levelling == RG_OFF) return 1.0f;
    TagInfo ti;
    if (tags_read(path, &ti) || !ti.has_rg) return 1.0f;
    int album = cfg.levelling == RG_ALBUM && (ti.has_rg & 2);
    float db = album ? ti.rg_album : (ti.has_rg & 1) ? ti.rg_track : ti.rg_album;
    float peak = album ? ti.rg_apeak : ti.rg_tpeak;
    float g = powf(10.0f, db / 20.0f);
    if (peak > 0 && g * peak > 1.0f) g = 1.0f / peak;
    return g;
}

static void apply_gain(int16_t *pcm, long n, float g)
{
    if (g > 0.999f && g < 1.001f) return;
    for (long i = 0; i < n; i++) {
        float v = pcm[i] * g;
        pcm[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

/* Parts of the playing song to jump over: <file>.skip, "start end" a line.
 * A Sleeve Helper without ffmpeg writes these instead of cutting the
 * non-music parts (talk, intros) out of the file. Decode thread only. */
static double sk_[16][2];
static int nsk_;

static void skip_load(const char *file)
{
    nsk_ = 0;
    if (!file) return;
    char p[800];
    snprintf(p, sizeof p, "%s.skip", file);
    FILE *f = fopen(p, "r");
    if (!f) return;
    double a, b;
    while (nsk_ < (int)ARRAY_LEN(sk_) && fscanf(f, "%lf %lf", &a, &b) == 2)
        if (b > a) { sk_[nsk_][0] = a; sk_[nsk_][1] = b; nsk_++; }
    fclose(f);
}

static void skip_load_idx(int idx)   /* M held */
{
    char buf[700];
    const char *p = idx >= 0 && idx < nq_ ? q_[idx] : NULL;
    if (p && !strncmp(p, "srv:", 4)) p = remote_cached(p, buf, sizeof buf) ? buf : NULL;
    skip_load(p);
}

static void push_seg(double t, int idx, double off, double dur, double rate)
{
    if (nsegs_ == (int)ARRAY_LEN(segs_)) { memmove(segs_, segs_ + 1, sizeof(Segment) * (nsegs_ - 1)); nsegs_--; }
    segs_[nsegs_++] = (Segment){ t, idx, off, dur, rate };
}

/* A path the decoder can open: srv: songs come from the cache, fetched
 * now if the prefetcher hasn't got them yet. NULL if that fails. Called
 * without M held; can take a while. */
static const char *local_path(const char *path, char *buf, size_t cap)
{
    if (pod_is_path(path)) {
        if (pod_downloaded(path, buf, (int)cap)) return buf;
        char err[200] = "";
        fetch_cancel_ = 0;
        fetch_pod_ = 1;
        fetch_pct_ = 0;
        int rc = pod_fetch(path, buf, (int)cap, &fetch_cancel_, &fetch_pct_, err, sizeof err);
        fetch_pct_ = -1;
        fetch_pod_ = 0;
        if (rc && !fetch_cancel_) snprintf(fetch_err_, sizeof fetch_err_, "%s", err);
        return rc ? NULL : buf;
    }
    if (!path || strncmp(path, "srv:", 4)) return path;
    if (remote_cached(path, buf, (int)cap)) { utime(buf, NULL); return buf; }
    char err[200] = "";
    fetch_cancel_ = 0;
    fetch_pct_ = 0;
    int rc = remote_fetch(path, buf, (int)cap, &fetch_cancel_, &fetch_pct_, err, sizeof err);
    fetch_pct_ = -1;
    if (rc && !fetch_cancel_) snprintf(fetch_err_, sizeof fetch_err_, "%s", err);
    return rc ? NULL : buf;
}

/* Opens a local file, or connects to a radio station (which can take a
 * while; a new request cancels it). Called without M held. */
static Decoder *open_track(const char *lp)
{
    if (!lp) return NULL;
    if (!is_stream_url(lp)) return decoder_open(lp);
    char err[200] = "";
    fetch_cancel_ = 0;
    connecting_ = 1;
    Decoder *d = decoder_open_ex(lp, &fetch_cancel_, err, sizeof err);
    connecting_ = 0;
    if (!d && !fetch_cancel_) snprintf(fetch_err_, sizeof fetch_err_, "%s", err);
    return d;
}

static float gain_for(const char *lp) { return lp && !is_stream_url(lp) ? track_gain(lp) : 1.0f; }

static void spot_audio(unsigned *my_gen, Decoder **dec, Decoder **xdec);

static void *audio_thread(void *arg)
{
    (void)arg;
    unsigned my_gen = 0;
    Decoder *dec = NULL;
    int fetch_fails = 0, skips = 0;
    float gain = 1.0f;
    static int16_t pcm[4096 * OUT_CH], pcm2[4096 * OUT_CH], fast[STRETCH_OUT * OUT_CH];
    double rate = 1;            /* speed of this track */
    int stretching = 0;         /* it goes through stretch.c: any speed but 1, and back at 1 after a change */
    long a_frames = 0;          /* frames of this track read so far, counting a seek */
    double a_len = 0;
    /* crossfade: the next track, opened while this one fades out */
    Decoder *xdec = NULL;
    int xtried = 0;
    float xgain = 1.0f;
    long xframes = 0, xtotal = 1;
    double xlen = 0;

    pthread_mutex_lock(&M);
    while (!quit_) {
        if (spot_on_) { spot_audio(&my_gen, &dec, &xdec); continue; }
        if (gen_ != my_gen) {
            my_gen = gen_;
            dec_idx_ = req_idx;
            double pos = req_pos;
            int paused = req_paused;
            char *path = dec_idx_ >= 0 && dec_idx_ < nq_ ? q_[dec_idx_] : NULL;
            pthread_mutex_unlock(&M);

            gst.set_state(pipe_, GST_STATE_READY);  /* drops everything queued */
            decoder_close(dec);
            decoder_close(xdec);
            xdec = NULL;
            xtried = 0;
            char *want = path ? xstrdup(path) : NULL, lbuf[700];
            const char *lp = local_path(want, lbuf, sizeof lbuf);
            dec = open_track(lp);
            int live = decoder_is_live(dec);
            skip_load(dec && !live ? lp : NULL);
            double dur = dec ? decoder_length(dec) : 0;
            if (dec && pos > 0 && !live) decoder_seek(dec, pos);
            if (live) pos = 0;
            gain = dec ? gain_for(lp) : 1.0f;
            if (dec) fetch_err_[0] = 0;
            free(want);
            a_frames = (long)(pos * OUT_RATE);
            a_len = dur;

            pthread_mutex_lock(&M);
            if (my_gen != gen_) continue;          /* superseded while opening */
            kick();
            nsegs_ = 0; pushed_ = 0; ended_ = 0;
            if (dec) {
                fetch_fails = skips = 0;
                rate = speed_of(q_[dec_idx_]) / 100.0;
                stretch_reset(rate);
                stretching = rate != 1;
                push_seg(0, dec_idx_, pos, dur, rate);
                pthread_mutex_unlock(&M);
                gst.set_state(pipe_, paused ? GST_STATE_PAUSED : GST_STATE_PLAYING);
                pthread_mutex_lock(&M);
            } else if (path && (is_stream_url(path) || (pod_is_path(path) && fetch_err_[0]))) {
                /* a station that won't play, or an episode that won't download:
                 * say so rather than skipping on to something else */
                if (!fetch_err_[0]) snprintf(fetch_err_, sizeof fetch_err_, "Couldn't play that");
                state_ = ST_STOPPED;
            } else if (path && !strncmp(path, "srv:", 4) && fetch_err_[0] && !net_up()) {
                state_ = ST_STOPPED;   /* this song was asked for: say why, don't play another */
                fetch_fails = skips = 0;
            } else if (path && !strncmp(path, "srv:", 4) && fetch_err_[0] && ++fetch_fails >= 3) {
                logmsg("three server songs in a row failed (%s): stopping", fetch_err_);
                state_ = ST_STOPPED;   /* offline, most likely: the rest would fail too */
                fetch_fails = skips = 0;
            } else if (path) {
                logmsg("skipping unplayable %s", path);
                int n = next_index(dec_idx_, 0);
                if (n >= 0 && n != dec_idx_ && ++skips < nq_) { req_idx = n; req_pos = 0; gen_++; }
                else { state_ = ST_STOPPED; skips = 0; }   /* been all the way round: nothing plays */
            }
            continue;
        }
        if (!dec) {   /* every request signals C */
            pthread_cond_wait(&C, &M);
            continue;
        }
        pthread_mutex_unlock(&M);

        if (!queue_wants(my_gen)) {
            pthread_mutex_lock(&M);
            continue;
        }
        if (levelling_dirty) {
            levelling_dirty = 0;
            char lbuf[700];
            pthread_mutex_lock(&M);
            char *own = dec_idx_ >= 0 && dec_idx_ < nq_ ? xstrdup(q_[dec_idx_]) : NULL;
            pthread_mutex_unlock(&M);
            const char *p = own;
            if (p && !strncmp(p, "srv:", 4)) p = remote_cached(p, lbuf, sizeof lbuf) ? lbuf : NULL;
            gain = gain_for(p);
            free(own);
        }
        if (speed_dirty_ && !xdec) {
            /* carry on at the new speed from here. Reopening and seeking would
             * be silent for seconds, far into a long MP3. */
            speed_dirty_ = 0;
            pthread_mutex_lock(&M);
            double want = dec_idx_ >= 0 && dec_idx_ < nq_ ? speed_of(q_[dec_idx_]) / 100.0 : 1;
            if (gen_ == my_gen && want != rate) {
                double held = 0;
                if (!stretching) stretch_reset(want);
                else held = stretch_rate(want);
                stretching |= want != 1;
                rate = want;
                push_seg((double)pushed_ / OUT_RATE, dec_idx_, (a_frames - held) / OUT_RATE, a_len, rate);
            }
            pthread_mutex_unlock(&M);
        }
        /* crossfade: near the end, open the next track to fade into */
        int xf = cfg.crossfade;
        if (xf > 0 && !xdec && !xtried && a_len > 2 * xf && (double)a_frames / OUT_RATE >= a_len - xf) {
            xtried = 1;
            pthread_mutex_lock(&M);
            int nx = next_index(dec_idx_, 0);
            /* no fade at another speed: the two would need stretching apart */
            open_idx_ = nx;
            char *np = nx >= 0 && nx != dec_idx_ && !stretching && speed_of(q_[nx]) == 100 ? xstrdup(q_[nx]) : NULL;
            pthread_mutex_unlock(&M);
            Decoder *d2 = NULL;
            char lbuf[700];
            const char *lp = NULL;
            /* a server song not fetched yet would stall this one: skip the fade */
            if (np) lp = !strncmp(np, "srv:", 4) ? (remote_cached(np, lbuf, sizeof lbuf) ? lbuf : NULL)
                       : pod_is_path(np) ? (pod_downloaded(np, lbuf, sizeof lbuf) ? lbuf : NULL)
                       : is_stream_url(np) ? NULL : np;   /* no fading into a station */
            if (lp) d2 = decoder_open(lp);
            double l2 = d2 ? decoder_length(d2) : 0;
            if (d2 && l2 <= 2 * xf) { decoder_close(d2); d2 = NULL; }
            float g2 = d2 ? track_gain(lp) : 1.0f;
            free(np);
            pthread_mutex_lock(&M);
            if (gen_ != my_gen) { decoder_close(d2); continue; }
            if (d2 && (open_idx_ < 0 || open_idx_ != next_index(dec_idx_, 0))) {   /* the queue changed meanwhile */
                decoder_close(d2);
                d2 = NULL;
                xtried = 0;
            }
            if (d2) {
                xdec = d2; fade_idx_ = open_idx_; xgain = g2; xlen = l2; xframes = 0;
                xtotal = MAX(1, (long)((a_len * OUT_RATE) - a_frames));
                push_seg((double)pushed_ / OUT_RATE, fade_idx_, 0, xlen, 1);
            }
            pthread_mutex_unlock(&M);
        }
        if (nsk_ && !xdec) {   /* inside a part to skip: jump to its end */
            double cur = (double)a_frames / OUT_RATE;
            for (int i = 0; i < nsk_; i++) {
                if (cur < sk_[i][0] || cur >= sk_[i][1] - 0.25) continue;
                double to = sk_[i][1];
                if (a_len > 0 && to > a_len) to = a_len;
                decoder_seek(dec, to);
                a_frames = (long)(to * OUT_RATE);
                stretch_reset(rate);
                pthread_mutex_lock(&M);
                if (gen_ == my_gen) push_seg((double)pushed_ / OUT_RATE, dec_idx_, to, a_len, rate);
                pthread_mutex_unlock(&M);
                break;
            }
        }
        long n = decoder_read(dec, pcm, 4096);
        if (n == DEC_WAIT) {   /* a station buffering: nothing to push yet */
            pthread_mutex_lock(&M);
            continue;
        }
        if (n > 0) {
            apply_gain(pcm, n * OUT_CH, gain);
            a_frames += n;
            if (xdec) {
                long m = decoder_read(xdec, pcm2, n);
                if (m > 0) apply_gain(pcm2, m * OUT_CH, xgain);
                for (long f = 0; f < n; f++) {   /* equal-power curves */
                    float t = (float)(xframes + f) / xtotal;
                    t = t < 0 ? 0 : t > 1 ? 1 : t;
                    float ga = cosf(t * (float)M_PI_2), gb = sinf(t * (float)M_PI_2);
                    for (int c = 0; c < OUT_CH; c++) {
                        float v = pcm[f * OUT_CH + c] * ga + (f < m ? pcm2[f * OUT_CH + c] : 0) * gb;
                        pcm[f * OUT_CH + c] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
                    }
                }
                if (m > 0) xframes += m;
            }
        }
        const int16_t *snd = pcm;
        long m = MAX(n, 0);         /* frames to play */
        if (stretching) {           /* at the end of the file, what stretch.c still holds */
            m = n > 0 ? stretch_run(pcm, n, fast) : stretch_flush(fast);
            snd = fast;
        }
        dsp_process((int16_t *)snd, m);
        pthread_mutex_lock(&M);
        if (gen_ != my_gen) continue;
        if (n > 0 && xdec && xframes >= xtotal) {   /* faded all the way: the next track carries on alone */
            decoder_close(dec);
            dec = xdec; dec_idx_ = fade_idx_; gain = xgain; a_frames = xframes; a_len = xlen;
            xdec = NULL; xtried = 0;
            skip_load_idx(dec_idx_);
        }
        if (n > 0 && !m) continue;  /* stretch.c wants more first */
        if (m > 0) {
            size_t bytes = (size_t)m * OUT_CH * 2;
            void *buf = gst.buffer_new_allocate(NULL, bytes, NULL);
            gst.buffer_fill(buf, 0, snd, bytes);
            BUF_PTS(buf) = pushed_ * 1000000000ull / OUT_RATE;
            BUF_DURATION(buf) = (uint64_t)m * 1000000000ull / OUT_RATE;
            pushed_ += m;
            pthread_mutex_unlock(&M);
            int fr = gst.push_buffer(src_, buf);
            pthread_mutex_lock(&M);
            if (fr != 0 && gen_ == my_gen) logmsg("push_buffer returned %d", fr);
            continue;
        }
        /* this track is done: continue straight into the next one (gapless) */
        if (decoder_is_live(dec)) {   /* a station has no end: it went away */
            DecoderLive li;
            decoder_live_info(&li);
            snprintf(fetch_err_, sizeof fetch_err_, "%s", li.err[0] ? li.err : "The station stopped sending");
            decoder_close(dec);
            dec = NULL;
            ended_ = 1;
            end_t_ = (double)pushed_ / OUT_RATE;
            continue;
        }
        decoder_close(dec);
        dec = NULL;
        if (xdec) {   /* already fading in */
            dec = xdec; dec_idx_ = fade_idx_; gain = xgain; a_frames = xframes; a_len = xlen;
            xdec = NULL; xtried = 0;
            skip_load_idx(dec_idx_);
            continue;
        }
        xtried = 0;
        int from = dec_idx_, tries = 0;
        for (;;) {
            int nx = next_ready(from, 0);
            if (nx < 0 || tries > nq_ || (tries && nx == from)) {   /* the end, or nothing left that plays */
                ended_ = 1;
                end_t_ = (double)pushed_ / OUT_RATE;
                break;
            }
            open_idx_ = nx;
            dec_idx_ = from;
            char *path = xstrdup(q_[nx]), lbuf[700];
            int own_fail = is_stream_url(path) || pod_is_path(path), server = !strncmp(path, "srv:", 4);
            pthread_mutex_unlock(&M);
            const char *lp = local_path(path, lbuf, sizeof lbuf);
            Decoder *d2 = open_track(lp);
            double dur = d2 ? decoder_length(d2) : 0;
            float g2 = d2 ? gain_for(lp) : 1.0f;
            skip_load(d2 && !decoder_is_live(d2) ? lp : NULL);
            pthread_mutex_lock(&M);
            if (gen_ != my_gen) { decoder_close(d2); free(path); break; }
            from = dec_idx_;
            if (open_idx_ < 0 || open_idx_ != next_ready(from, 0)) {   /* the queue changed meanwhile: look again */
                decoder_close(d2);
                free(path);
                continue;
            }
            if (d2) {
                dec = d2;
                dec_idx_ = open_idx_;
                gain = g2;
                a_frames = 0;
                a_len = dur;
                fetch_fails = 0;
                if (tries) fetch_err_[0] = 0;
                rate = speed_of(q_[dec_idx_]) / 100.0;
                stretch_reset(rate);
                stretching = rate != 1;
                push_seg((double)pushed_ / OUT_RATE, dec_idx_, 0, dur, rate);
                free(path);
                break;
            }
            logmsg("skipping unplayable %s", path);
            free(path);
            /* as when one is picked by hand: a station or an episode that won't
             * play ends it, and so do three server songs in a row (offline) */
            if (own_fail || (server && ++fetch_fails >= 3)) {
                fetch_fails = 0;
                ended_ = 1;
                end_t_ = (double)pushed_ / OUT_RATE;
                break;
            }
            from = open_idx_;
            tries++;
        }
        open_idx_ = -1;
    }
    pthread_mutex_unlock(&M);
    decoder_close(dec);
    decoder_close(xdec);
    return NULL;
}

/* ---------- resume positions ---------- */

static void resume_save_file(void)
{
    FILE *f = fopen(DATA_DIR "/resume.tsv.tmp", "w");
    if (!f) return;
    for (int i = 0; i < nresume_; i++) fprintf(f, "%.1f\t%s\n", resume_[i].pos, resume_[i].path);
    commit_file(f, DATA_DIR "/resume.tsv.tmp", DATA_DIR "/resume.tsv");
}

static void resume_load(void)
{
    char *d;
    if (read_file(DATA_DIR "/resume.tsv", &d, NULL)) return;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *tab = strchr(line, '\t');
        if (tab) {
            resume_ = xrealloc(resume_, sizeof(Resume) * (nresume_ + 1));
            resume_[nresume_++] = (Resume){ xstrdup(tab + 1), atof(line) };
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
}

static double resume_get(const char *path)
{
    if (!cfg.resume) return 0;
    for (int i = 0; i < nresume_; i++) if (!strcmp(resume_[i].path, path)) return resume_[i].pos;
    return 0;
}

/* pos <= 0 forgets the file (finished, or never really started) */
static void resume_set(const char *path, double pos)
{
    int at = -1;
    for (int i = 0; i < nresume_; i++) if (!strcmp(resume_[i].path, path)) { at = i; break; }
    if (pos <= 0) {
        if (at < 0) return;
        free(resume_[at].path);
        resume_[at] = resume_[--nresume_];
    } else if (at >= 0) {
        if (fabs(resume_[at].pos - pos) < 1) return;
        resume_[at].pos = pos;
    } else {
        resume_ = xrealloc(resume_, sizeof(Resume) * (nresume_ + 1));
        resume_[nresume_++] = (Resume){ xstrdup(path), pos };
    }
    resume_save_file();
}

static void update_position(void);

/* Must hold M. Restart audio at queue index idx, position pos. */
static void request(int idx, double pos, int paused)
{
    req_idx = idx;
    req_pos = pos;
    req_paused = paused;
    gen_++;
    fetch_cancel_ = 1;
    cur_ = idx >= 0 ? idx : cur_;
    pos_ = pos;
    dur_ = 0;
    /* forget the old track's timeline now: while a server song downloads,
     * the position must not keep counting from the song before */
    nsegs_ = 0;
    parked_ = 0;
    state_ = idx < 0 ? ST_STOPPED : paused ? ST_PAUSED : ST_PLAYING;
    pthread_cond_broadcast(&C);
    kick();
}

/* Must hold M. Closes the sound output, which keeps Bluetooth streaming
 * silence while it is open. Playing on starts again from pos_. */
static void park(void)
{
    if (parked_ || spot_on_ || state_ == ST_PLAYING) return;
    update_position();
    parked_ = 1;
    nsegs_ = 0;   /* pos_ stays as it is */
    gst.set_state(pipe_, GST_STATE_NULL);
}

/* Must hold M. Start a track the listener picked, from where they left it
 * if it is a long file they were partway through. */
static void start_track(int idx, int paused)
{
    double at = idx >= 0 && idx < nq_ ? resume_get(q_[idx]) : 0;
    request(idx, at, paused);
}

/* Must hold M. A file heard to its end: forget its place; an episode is also
 * marked played, and its download goes if the setting says so. */
static void heard_to_end(const char *path, double dur)
{
    int pod = pod_is_path(path);
    if (dur >= RESUME_MIN_DUR || pod) resume_set(path, 0);
    if (pod) {
        pod_set_played(path, 1);
        if (cfg.pod_delete_played) pod_remove_download(path);
    }
}

/* Must hold M. Works out which track is audible right now. */
static void update_position(void)
{
    if (spot_on_ || state_ == ST_STOPPED || !nsegs_) return;
    int64_t ns = 0;
    double p;
    if (gst.query_position(pipe_, GST_FORMAT_TIME, &ns) && ns >= 0) {
        p = ns / 1e9;
    } else {
        uint64_t level = 0;
        gst.g_object_get(src_, "current-level-bytes", &level, NULL);
        p = (double)pushed_ / OUT_RATE - (double)level / BYTES_PER_SEC - 0.3;
        if (p < 0) p = 0;
    }
    const Segment *s = &segs_[0];
    for (int i = 0; i < nsegs_; i++) if (segs_[i].t <= p) s = &segs_[i];
    cur_ = s->idx;
    pos_ = (p - s->t) * s->rate + s->offset;
    dur_ = s->dur;
    if (dur_ > 0 && pos_ > dur_) pos_ = dur_;
    if (ended_ && p >= end_t_ - 0.05) {
        /* reached the end of the queue */
        logmsg("queue finished");
        /* the last file played out: resume_tick won't see it move on */
        if (dur_ > 0 && cur_ >= 0 && cur_ < nq_ && !is_stream_url(q_[cur_])) heard_to_end(q_[cur_], dur_);
        int first = 0;
        request(-1, 0, 0);
        cur_ = first;
        pos_ = 0;
        gst.set_state(pipe_, GST_STATE_READY);
    }
}

/* ===================================================================== */
/* Queue and persistence                                                   */
/* ===================================================================== */

static void free_queue(void)
{
    for (int i = 0; i < norig_; i++) free(orig_[i]);
    free(orig_); free(q_);
    orig_ = q_ = NULL; norig_ = nq_ = 0;
}

static int load_list(const char *file)
{
    char *data;
    if (read_file(file, &data, NULL)) return -1;
    free_queue();
    int cap = 0;
    char *save, *line = strtok_r(data, "\n", &save);
    while (line) {
        str_trim(line);
        if (line[0] && line[0] != '#') {
            if (norig_ == cap) { cap = cap ? cap * 2 : 64; orig_ = xrealloc(orig_, sizeof(char *) * cap); }
            orig_[norig_++] = xstrdup(line);
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(data);
    q_ = xmalloc(sizeof(char *) * (norig_ ? norig_ : 1));
    memcpy(q_, orig_, sizeof(char *) * norig_);
    nq_ = norig_;
    qv_++;
    return 0;
}

static void shuffle_rest(int keep)
{
    /* keep q_[keep] first, shuffle everything else from the original order */
    char *k = keep >= 0 && keep < nq_ ? q_[keep] : NULL;
    int n = 0;
    if (k) q_[n++] = k;
    for (int i = 0; i < norig_; i++) if (orig_[i] != k) q_[n++] = orig_[i];
    for (int i = nq_ - 1; i > (k ? 1 : 0); i--) {
        int lo = k ? 1 : 0, j = lo + rand() % (i - lo + 1);
        char *t = q_[i]; q_[i] = q_[j]; q_[j] = t;
    }
}

/* After reordering, point the timeline at the same files' new positions. */
static void remap(char **old, int nold)
{
    for (int s = 0; s < nsegs_; s++) {
        int oi = segs_[s].idx;
        if (oi < 0 || oi >= nold) continue;
        segs_[s].idx = -1;   /* removed */
        for (int i = 0; i < nq_; i++) if (q_[i] == old[oi]) { segs_[s].idx = i; break; }
    }
    if (cur_ >= 0 && cur_ < nold)
        for (int i = 0; i < nq_; i++) if (q_[i] == old[cur_]) { cur_ = i; break; }
    if (req_idx >= 0 && req_idx < nold)
        for (int i = 0; i < nq_; i++) if (q_[i] == old[req_idx]) { req_idx = i; break; }
    int *at[] = { &dec_idx_, &fade_idx_, &open_idx_ };
    for (size_t k = 0; k < ARRAY_LEN(at); k++) {
        int oi = *at[k], i = 0;
        if (oi < 0 || oi >= nold) continue;
        while (i < nq_ && q_[i] != old[oi]) i++;
        *at[k] = i < nq_ ? i : -1;   /* removed */
    }
    sleep_last_idx = cur_;   /* the song moved, not the music: no reason to stop */
}

/* Must hold M, after an edit to the queue. A song after the current one may
 * be decoded already (or the decoder found the queue's end): if so, start
 * again from here so the new order is heard. Otherwise leave the sound alone. */
static void resync(void)
{
    if (state_ == ST_STOPPED || !nsegs_) return;
    if (ended_ || segs_[nsegs_ - 1].idx != cur_)
        request(cur_, is_stream_url(q_[cur_]) ? 0 : pos_, state_ == ST_PAUSED);
}

static void set_shuffle(int on)
{
    char **old = xmalloc(sizeof(char *) * (nq_ ? nq_ : 1));
    memcpy(old, q_, sizeof(char *) * nq_);
    shuffle_ = on;
    if (on) shuffle_rest(cur_);
    else memcpy(q_, orig_, sizeof(char *) * nq_);
    remap(old, nq_);
    free(old);
    qv_++;
    resync();
}

/* Must hold M. Read an m3u into a fresh array of strings. */
static char **read_list(const char *file, int *n)
{
    char *data;
    *n = 0;
    if (read_file(file, &data, NULL)) return NULL;
    char **v = NULL;
    int cap = 0;
    char *save, *line = strtok_r(data, "\n", &save);
    while (line) {
        str_trim(line);
        if (line[0] && line[0] != '#') {
            if (*n == cap) { cap = cap ? cap * 2 : 16; v = xrealloc(v, sizeof(char *) * cap); }
            v[(*n)++] = xstrdup(line);
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(data);
    return v;
}

/* Must hold M. Insert files into the play order at qpos (and into the
 * original order next to the track they follow). */
static void queue_insert(char **files, int n, int qpos)
{
    if (n <= 0) return;
    char **old = xmalloc(sizeof(char *) * (nq_ + 1));
    memcpy(old, q_, sizeof(char *) * nq_);
    int nold = nq_;
    char *after = qpos > 0 && qpos <= nq_ ? q_[qpos - 1] : NULL;
    int opos = norig_;
    if (after) for (int i = 0; i < norig_; i++) if (orig_[i] == after) { opos = i + 1; break; }
    if (qpos >= nq_) opos = norig_;
    orig_ = xrealloc(orig_, sizeof(char *) * (norig_ + n));
    q_ = xrealloc(q_, sizeof(char *) * (nq_ + n));
    memmove(orig_ + opos + n, orig_ + opos, sizeof(char *) * (norig_ - opos));
    memmove(q_ + qpos + n, q_ + qpos, sizeof(char *) * (nq_ - qpos));
    for (int i = 0; i < n; i++) { orig_[opos + i] = files[i]; q_[qpos + i] = files[i]; }
    norig_ += n;
    nq_ += n;
    remap(old, nold);
    free(old);
    qv_++;
    resync();
}

static void queue_remove(int i)
{
    if (i < 0 || i >= nq_ || i == cur_) return;
    char **old = xmalloc(sizeof(char *) * nq_);
    memcpy(old, q_, sizeof(char *) * nq_);
    int nold = nq_;
    char *gone = q_[i];
    memmove(q_ + i, q_ + i + 1, sizeof(char *) * (nq_ - i - 1));
    nq_--;
    for (int k = 0; k < norig_; k++)
        if (orig_[k] == gone) { memmove(orig_ + k, orig_ + k + 1, sizeof(char *) * (norig_ - k - 1)); norig_--; break; }
    remap(old, nold);
    free(old);
    if (sleep_track == gone) sleep_track = NULL;
    free(gone);
    qv_++;
    resync();
}

static void queue_move(int from, int to)
{
    if (from < 0 || from >= nq_ || to < 0 || to >= nq_ || from == to) return;
    char **old = xmalloc(sizeof(char *) * nq_);
    memcpy(old, q_, sizeof(char *) * nq_);
    char *t = q_[from];
    if (from < to) memmove(q_ + from, q_ + from + 1, sizeof(char *) * (to - from));
    else memmove(q_ + to + 1, q_ + to, sizeof(char *) * (from - to));
    q_[to] = t;
    remap(old, nq_);
    free(old);
    qv_++;
    resync();
}

static void apply_volume(void)
{
    double v = vol_pct / 100.0 * fade_;
    gst.g_object_set(vol_, "volume", v * v, NULL);
}

static void save_state(void)
{
    mkdir_p(DATA_DIR);
    FILE *f = fopen(STATE_FILE ".tmp", "w");
    if (!f) return;
    fprintf(f, "%d %.2f %d %d %d\n", cur_, pos_, vol_pct, shuffle_, repeat_);
    for (int i = 0; i < nq_; i++) fprintf(f, "%s\n", q_[i]);
    commit_file(f, STATE_FILE ".tmp", STATE_FILE);
}

static void restore_state(void)
{
    char *data;
    if (read_file(STATE_FILE, &data, NULL)) return;
    char *nl = strchr(data, '\n');
    if (!nl) { free(data); return; }
    *nl = 0;
    int cur = 0, vol = 70, sh = 0, rep = 0;
    double pos = 0;
    sscanf(data, "%d %lf %d %d %d", &cur, &pos, &vol, &sh, &rep);
    FILE *t = fopen(DATA_DIR "/restore.tmp", "w");
    if (t) { fputs(nl + 1, t); fclose(t); }
    free(data);
    if (load_list(DATA_DIR "/restore.tmp") == 0 && nq_) {
        cur_ = CLAMP(cur, 0, nq_ - 1);
        pos_ = pos;
        vol_pct = CLAMP(vol, 0, 100);
        shuffle_ = sh;
        repeat_ = CLAMP(rep, 0, 2);
    }
    unlink(DATA_DIR "/restore.tmp");
}

/* Must hold M. Puts on the sound that belongs to what is connected: the
 * headphones' own if they have one, else the one every other pair shares. */
static void sound_for(const char *dev)
{
    Sound s;
    int own = sound_device(dev, &s);
    snprintf(sound_dev_, sizeof sound_dev_, "%s", own ? dev : "");
    if (!own && !sound_shared(&s)) return;   /* nobody has asked for separate sounds */
    settings_load();                         /* the UI may have saved since */
    if (!sound_use(&s)) return;
    settings_save();
    dsp_configure();
    sound_rev_++;
    logmsg("sound: %s", own ? dev : "shared");
}

/* Must hold M. What Bluetooth says is connected. An empty name alone may be
 * a hiccup in the service; only a disconnect event takes their sound off. */
static void bt_set(const char *name, int gone)
{
    static char last[128];
    snprintf(bt_, sizeof bt_, "%s", name);
    for (char *c = bt_; *c; c++) if (*c == '\t') *c = ' ';
    if ((!bt_[0] && !gone) || !strcmp(bt_, last)) return;
    snprintf(last, sizeof last, "%s", bt_);
    sound_for(bt_);
}

static void resume_tick(void);
#include "daemon_spotify.c"

/* ===================================================================== */
/* Commands                                                                */
/* ===================================================================== */

static void handle(char *line, char *out, size_t cap)
{
    char cmd[16] = { 0 };
    char *arg = line;
    sscanf(line, "%15s", cmd);
    arg += strlen(cmd);
    while (*arg == ' ') arg++;
    pthread_mutex_lock(&M);
    update_position();
    snprintf(out, cap, "OK");

    if (spot_on_) {   /* the buttons are Spotify's; starting something of your own ends it */
        if (spot_command(cmd, arg)) { pthread_cond_broadcast(&C); pthread_mutex_unlock(&M); return; }
        if (!strcmp(cmd, "LOAD") || !strcmp(cmd, "JUMP") || !strcmp(cmd, "STOP")) spot_take_over();
    }
    if (!strcmp(cmd, "STATUS") && spot_on_) {
        spot_status(out, cap, sleep_mode == SLEEP_TIMER ? MAX(1, (int)((sleep_at - now_ms()) / 1000))
                              : sleep_mode == SLEEP_TRACK ? -1 : sleep_mode == SLEEP_QUEUE ? -2 : 0);
    } else if (!strcmp(cmd, "STATUS")) {
        const char *path = nq_ && cur_ >= 0 && cur_ < nq_ ? q_[cur_] : "";
        if (strcmp(path, tag_path)) {
            /* cheap: one tag read per track change, for clients without a library */
            TagInfo ti;
            snprintf(tag_path, sizeof tag_path, "%s", path);
            tag_title[0] = tag_artist[0] = 0;
            char lbuf[700];
            const char *tp = !strncmp(path, "srv:", 4) ? (remote_cached(path, lbuf, sizeof lbuf) ? lbuf : "")
                           : pod_is_path(path) || is_stream_url(path) ? "" : path;
            PodFeed pf;
            PodEp pe;
            if (pod_is_path(path) && !pod_lookup(path, &pf, &pe)) {
                snprintf(tag_title, sizeof tag_title, "%s", pe.title);
                snprintf(tag_artist, sizeof tag_artist, "%s", pf.title);
            } else if (tp[0] && tags_read(tp, &ti) == 0) {
                snprintf(tag_title, sizeof tag_title, "%s", ti.title);
                snprintf(tag_artist, sizeof tag_artist, "%s", ti.artist[0] ? ti.artist : ti.albumartist);
            }
            if (!tag_title[0] && is_stream_url(path)) snprintf(tag_title, sizeof tag_title, "%s", path);
            else if (!tag_title[0] && path[0]) {
                snprintf(tag_title, sizeof tag_title, "%s", path_base(path));
                char *dot = strrchr(tag_title, '.');
                if (dot) *dot = 0;
            }
            for (char *c = tag_title; *c; c++) if (*c == '\t') *c = ' ';
            for (char *c = tag_artist; *c; c++) if (*c == '\t') *c = ' ';
        }
        int sl = sleep_mode == SLEEP_TIMER ? MAX(1, (int)((sleep_at - now_ms()) / 1000))
               : sleep_mode == SLEEP_TRACK ? -1 : sleep_mode == SLEEP_QUEUE ? -2 : 0;
        char note[200] = "";
        if (fetch_pct_ >= 0 && !fetch_pod_) remote_fetch_note(note, sizeof note);
        for (char *c = note; *c; c++) if (*c == '\t') *c = ' ';
        /* radio: live=1 playing, 2 connecting or buffering; ltitle what the station says is on */
        int live = 0;
        DecoderLive li = { 0 };
        if (is_stream_url(path)) {
            decoder_live_info(&li);
            live = connecting_ || (li.live && li.buffering) ? 2 : 1;
            for (char *c = li.title; *c; c++) if (*c == '\t') *c = ' ';
            for (char *c = li.name; *c; c++) if (*c == '\t') *c = ' ';
        }
        snprintf(out, cap, "OK\tst=%d\tcur=%d\tn=%d\tpos=%.2f\tdur=%.2f\tvol=%d\tshuf=%d\trep=%d\tqv=%d\tsleep=%d\tspeed=%d\tbt=%s\tfetch=%d\tferr=%s\tfnote=%s\tlive=%d\tltitle=%s\tlname=%s\tspot=%d\tsuser=%s\tsnd=%d\tsdev=%s\ttitle=%s\tartist=%s\tpath=%s",
                 state_, cur_, nq_, pos_, dur_, vol_pct, shuffle_, repeat_, qv_, sl, speed_of(path), bt_, fetch_pct_, no_phones_ ? "No headphones connected" : fetch_err_, note, live,
                 li.title, li.name, connect_state(), sp_.user, sound_rev_, sound_dev_, tag_title, tag_artist, path);
    } else if (!strcmp(cmd, "LOAD")) {
        /* LOAD <start> <shuffle> <file> */
        int start = 0, sh = 0;
        char file[512] = { 0 };
        sscanf(arg, "%d %d %511[^\n]", &start, &sh, file);
        if (load_list(file) == 0 && nq_) {
            start = CLAMP(start, 0, nq_ - 1);
            shuffle_ = sh;
            if (sh) { shuffle_rest(start); start = 0; }
            start_track(start, 0);
            dur_ = 0;
            /* a new queue keeps the sleep timer, aimed at what plays now */
            sleep_track = q_[cur_];
            sleep_last_idx = cur_;
        } else snprintf(out, cap, "ERR empty");
    } else if (!strcmp(cmd, "TOGGLE") || !strcmp(cmd, "PLAY") || !strcmp(cmd, "PAUSE")) {
        int want_play = !strcmp(cmd, "PLAY") || (!strcmp(cmd, "TOGGLE") && state_ != ST_PLAYING);
        if (want_play) {
            int live = nq_ && cur_ >= 0 && cur_ < nq_ && is_stream_url(q_[cur_]);
            if (state_ == ST_PAUSED && parked_) request(cur_, live ? 0 : pos_, 0);
            else if (state_ == ST_PAUSED && live) request(cur_, 0, 0);   /* a station picks up live, not from where it paused */
            else if (state_ == ST_PAUSED) { state_ = ST_PLAYING; gst.set_state(pipe_, GST_STATE_PLAYING); pthread_cond_broadcast(&C); }
            else if (state_ == ST_STOPPED && nq_) { fetch_err_[0] = 0; request(cur_, pos_, 0); }
        } else if (state_ == ST_PLAYING) {
            state_ = ST_PAUSED;
            gst.set_state(pipe_, GST_STATE_PAUSED);
            save_state();
        }
    } else if (!strcmp(cmd, "NEXT")) {
        if (nq_) start_track(next_ready(cur_, 1), state_ == ST_PAUSED);
    } else if (!strcmp(cmd, "PREV")) {
        if (nq_ && pos_ > 3) request(cur_, 0, state_ == ST_PAUSED);
        else if (nq_) start_track(MAX(cur_ - 1, 0), state_ == ST_PAUSED);
    } else if (!strcmp(cmd, "SEEK")) {
        if (nq_ && !is_stream_url(q_[cur_])) request(cur_, MAX(0, atof(arg)), state_ == ST_PAUSED);
    } else if (!strcmp(cmd, "JUMP")) {
        int i = atoi(arg);
        if (i >= 0 && i < nq_) start_track(i, 0);
    } else if (!strcmp(cmd, "SETTINGS")) {   /* settings.conf changed */
        settings_load();
        dsp_configure();
        connect_wake();
        fetch_rev_++;   /* maybe more to fetch ahead */
        pthread_cond_broadcast(&FC);
        levelling_dirty = 1;
        speed_dirty_ = 1;
        sound_for(bt_[0] ? bt_ : sound_dev_);   /* the UI may have saved just before the headphones changed */
        if (nresume_ && access(DATA_DIR "/resume.tsv", F_OK)) {   /* history cleared: forget the places too */
            for (int i = 0; i < nresume_; i++) free(resume_[i].path);
            nresume_ = 0;
        }
    } else if (!strcmp(cmd, "SOUND")) {      /* sound.tsv changed who has a sound of their own */
        sound_for(bt_);
    } else if (!strcmp(cmd, "SPEEDS")) {     /* speeds.tsv changed */
        speeds_load();
        speed_dirty_ = 1;
    } else if (!strcmp(cmd, "VOLUP") || !strcmp(cmd, "VOLDOWN")) {
        vol_pct = CLAMP(vol_pct + (cmd[3] == 'U' ? 10 : -10), 0, 100);
        apply_volume();
        if (spot_on_) connect_send("volume %d", vol_pct * 65535 / 100);
    } else if (!strcmp(cmd, "VOL")) {
        vol_pct = CLAMP(atoi(arg), 0, 100);
        apply_volume();
        if (spot_on_) connect_send("volume %d", vol_pct * 65535 / 100);
    } else if (!strcmp(cmd, "SHUFFLE")) {
        set_shuffle(atoi(arg) != 0);
    } else if (!strcmp(cmd, "REPEAT")) {
        repeat_ = CLAMP(atoi(arg), 0, 2);
    } else if (!strcmp(cmd, "QUEUE")) {
        /* writes the play order to a file the UI reads */
        FILE *f = fopen(DATA_DIR "/playorder.m3u", "w");
        if (f) { for (int i = 0; i < nq_; i++) fprintf(f, "%s\n", q_[i]); fclose(f); }
        snprintf(out, cap, "OK\t%d\t%d", nq_, qv_);
    } else if (!strcmp(cmd, "SLEEP")) {
        /* SLEEP <minutes> | SLEEP track | SLEEP queue | SLEEP 0 */
        fade_ = 1.0;
        apply_volume();
        if (!strcmp(arg, "track")) { sleep_mode = SLEEP_TRACK; snprintf(sp_.sleep_uri, sizeof sp_.sleep_uri, "%s", sp_.uri); sleep_track = nq_ ? q_[cur_] : NULL; }
        else if (!strcmp(arg, "queue")) { sleep_mode = SLEEP_QUEUE; sleep_last_idx = cur_; }
        else if (atof(arg) > 0) { sleep_mode = SLEEP_TIMER; sleep_at = now_ms() + atof(arg) * 60000; }
        else sleep_mode = SLEEP_OFF;
        logmsg("sleep timer: mode %d %s", sleep_mode, arg);
    } else if (!strcmp(cmd, "PLAYNEXT") || !strcmp(cmd, "ADD")) {
        /* PLAYNEXT <m3u> | ADD <m3u>: put files after the current track or at the end */
        int n;
        char **files = read_list(arg, &n);
        if (!n) snprintf(out, cap, "ERR empty");
        else if (!nq_) {
            spot_take_over();
            orig_ = files; norig_ = n;
            q_ = xmalloc(sizeof(char *) * n);
            memcpy(q_, orig_, sizeof(char *) * n);
            nq_ = n;
            qv_++;
            start_track(0, 0);
            files = NULL;
        } else {
            queue_insert(files, n, !strcmp(cmd, "ADD") ? nq_ : cur_ + 1);
        }
        free(files);
    } else if (!strcmp(cmd, "REMOVE")) {
        int i = atoi(arg);
        if (i == cur_) snprintf(out, cap, "ERR current");
        else queue_remove(i);
    } else if (!strcmp(cmd, "MOVE")) {
        int a = -1, b = -1;
        sscanf(arg, "%d %d", &a, &b);
        queue_move(a, b);
    } else if (!strcmp(cmd, "SPOTFORGET")) {   /* drop the Spotify sign-in */
        sp_.user[0] = 0;
        connect_forget();
    } else if (!strcmp(cmd, "SCREEN")) {     /* 1: someone is looking, 0: the screen sleeps */
        screen_on_ = atoi(arg) != 0;
        pthread_cond_broadcast(&C);
    } else if (!strcmp(cmd, "STOP")) {
        request(-1, 0, 0);
        gst.set_state(pipe_, GST_STATE_READY);
    } else if (!strcmp(cmd, "QUIT")) {
        quit_ = 1;
    } else {
        snprintf(out, cap, "ERR unknown");
    }
    pthread_mutex_unlock(&M);
}

/* ===================================================================== */

static void bus_check(void)
{
    void *msg;
    while ((msg = gst.bus_pop_filtered(bus_, GST_MESSAGE_ERROR))) {
        GErr *err = NULL;
        char *dbg = NULL;
        gst.parse_error(msg, &err, &dbg);
        logmsg("gstreamer error: %s (%s)", err ? err->message : "?", dbg ? dbg : "");
        if (err) gst.g_error_free(err);
        if (dbg) gst.g_free(dbg);
        gst.mini_unref(msg);
        pthread_mutex_lock(&M);
        if (spot_on_) { if (state_ == ST_PLAYING) spot_command("PAUSE", ""); gen_++; }
        else if (state_ == ST_PLAYING) request(cur_, pos_, 1); /* rebuild, paused, same place */
        pthread_mutex_unlock(&M);
    }
}

/* Must hold M. 1 once music has played to nobody for too long. */
#define ALONE_MS 60000.0
static int alone_tick(double now)
{
    if (state_ != ST_PLAYING || bt_[0]) {
        if (bt_[0] || state_ == ST_PLAYING) no_phones_ = 0;
        alone_at_ = 0;
        return 0;
    }
    const char *song = !spot_on_ && nq_ && cur_ >= 0 && cur_ < nq_ ? q_[cur_] : NULL;
    if (!alone_at_) {
        alone_at_ = now;
        alone_song_ = song;
        alone_pos_ = pos_;
        no_phones_ = 0;
    }
    return now - alone_at_ > ALONE_MS;
}

/* Must hold M. Pauses, back where nobody was listening yet. */
static void alone_pause(void)
{
    logmsg("no headphones: pausing");
    alone_at_ = 0;
    if (spot_on_) spot_command("PAUSE", "");
    else {
        int i = 0;
        while (i < nq_ && q_[i] != alone_song_) i++;
        if (i < nq_) request(i, is_stream_url(q_[i]) ? 0 : alone_pos_, 1);
        else { state_ = ST_PAUSED; gst.set_state(pipe_, GST_STATE_PAUSED); }
    }
    no_phones_ = 1;
    save_state();
}

/* Must hold M. Runs every loop: the sleep timer (a 10 s fade only for timed sleep; end-of-track/queue pause at once). */
static void pause_for_sleep(void)
{
    logmsg("sleep timer: pausing");
    sleep_mode = SLEEP_OFF;
    fade_ = 1.0;
    if (spot_on_) spot_command("PAUSE", "");
    else if (state_ == ST_PLAYING) { state_ = ST_PAUSED; gst.set_state(pipe_, GST_STATE_PAUSED); }
    apply_volume();
    save_state();
}

static void sleep_tick(double now)
{
    if (sleep_mode == SLEEP_TIMER) {
        double left = (sleep_at - now) / 1000;
        if (left <= 0) { pause_for_sleep(); return; }
        double f = left < 10 ? left / 10 : 1.0;
        if (fabs(f - fade_) > 0.02) { fade_ = f; apply_volume(); }
    } else if (spot_on_) {   /* no queue of ours to watch: only the song's end */
        if (sleep_mode == SLEEP_TRACK && strcmp(sp_.uri, sp_.sleep_uri)) pause_for_sleep();
    } else if (sleep_mode == SLEEP_TRACK) {
        if (!sleep_track || !nq_ || q_[cur_] != sleep_track || state_ == ST_STOPPED) {
            pause_for_sleep();
            if (nq_ && state_ != ST_STOPPED) request(cur_, 0, 1); /* sit at the start of the next one */
        }
    } else if (sleep_mode == SLEEP_QUEUE) {
        if (state_ == ST_STOPPED || cur_ < sleep_last_idx) pause_for_sleep();
        else sleep_last_idx = cur_;
    }
}

/* Recently played files, newest last, for Continue listening. Keeps the
 * file short by rewriting it once it passes 400 lines. */
#define HISTORY_FILE DATA_DIR "/history.tsv"
static void history_add(const char *path)
{
    FILE *f = fopen(HISTORY_FILE, "a");
    if (!f) return;
    fprintf(f, "%ld\t%s\n", (long)time(NULL), path);
    long size = ftell(f);
    fclose(f);
    if (size < 400 * 120) return;
    char *d = NULL; size_t n = 0;
    if (read_file(HISTORY_FILE, &d, &n)) return;
    char *keep = d + n / 2;
    keep = strchr(keep, '\n');
    if (keep) {
        FILE *w = fopen(HISTORY_FILE ".tmp", "w");
        if (w) { fputs(keep + 1, w); commit_file(w, HISTORY_FILE ".tmp", HISTORY_FILE); }
    }
    free(d);
}

/* Must hold M. Remember positions in long files; forget finished ones. */
static void resume_tick(void)
{
    static char last_path[1024];
    static double last_pos, last_dur;
    if (spot_on_) return;
    const char *path = nq_ && cur_ >= 0 && cur_ < nq_ ? q_[cur_] : NULL;
    if (last_path[0] && (!path || strcmp(path, last_path))) {
        /* moved on: a long file that got near its end counts as finished */
        int near_end = last_dur > 0 && last_pos > last_dur - MIN(60, last_dur * 0.1);
        if (near_end) heard_to_end(last_path, last_dur);
        last_path[0] = 0;
    }
    if (!path || state_ == ST_STOPPED) return;
    if (strcmp(path, last_path)) history_add(path);
    if (!cfg.resume) { snprintf(last_path, sizeof last_path, "%s", path); return; }
    snprintf(last_path, sizeof last_path, "%s", path);
    last_pos = pos_;
    last_dur = dur_;
    if (dur_ >= RESUME_MIN_DUR || (pod_is_path(path) && dur_ > 0))   /* episodes resume whatever their length */
        resume_set(path, pos_ > 30 && pos_ < dur_ - MIN(60, dur_ * 0.1) ? pos_ : 0);
}

static int listen_sock(void)
{
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
    unlink(SOCK_PATH);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 4)) { logmsg("socket: %s", strerror(errno)); return -1; }
    return s;
}

static int charging(void)
{
#ifdef SLEEVE_HOST
    return getenv("SLEEVE_CHARGING") != NULL;
#else
    char st[32] = "";
    FILE *f = fopen("/sys/class/power_supply/bd71827_bat/status", "r");
    if (f) { if (!fgets(st, sizeof st, f)) st[0] = 0; fclose(f); }
    return !strncmp(st, "Charging", 8) || !strncmp(st, "Full", 4);
#endif
}

/* Must hold M. The first server song or episode to fetch among the one that
 * plays and the next `most`; NULL when they are all here. Free it. */
static char *fetch_next(int most)
{
    int i = state_ == ST_STOPPED ? -1 : cur_;
    for (int k = 0; k <= most && k < nq_ && i >= 0 && i < nq_; k++) {
        char tmp[700];
        if (!strncmp(q_[i], "srv:", 4) && !remote_cached(q_[i], tmp, sizeof tmp)) return xstrdup(q_[i]);
        if (pod_is_path(q_[i]) && k > 0 && !pod_downloaded(q_[i], tmp, sizeof tmp)) return xstrdup(q_[i]);
        i = next_index(i, 0);
    }
    return NULL;
}

/* Keeps the current and next server songs fetched so they play without a wait,
 * and prefetches upcoming podcast episodes in the queue. How many is a setting:
 * a song costs about a minute of hard work when the helper runs on the Kindle. */

static void *prefetch_thread(void *arg)
{
    (void)arg;
    volatile int never = 0;
    int fetched = 0, fails = 0;
    while (!quit_) {
        int more = cfg.ahead_charging > cfg.ahead, plugged = more && charging();
        pthread_mutex_lock(&M);
        unsigned rev = fetch_rev_;
        char *want = fetch_next(plugged ? cfg.ahead_charging : cfg.ahead);
        int watch = more && !plugged && state_ != ST_STOPPED;   /* nothing says when it gets plugged in */
        pthread_mutex_unlock(&M);
        if (!want) {
            if (fetched) { remote_cache_trim((long long)cfg.cache_gb << 30); fetched = 0; }   /* the cache limit is a setting */
            pthread_mutex_lock(&M);
            if (watch && !quit_ && rev == fetch_rev_) wait_ms(&FC, 300000);
            else while (!quit_ && rev == fetch_rev_) pthread_cond_wait(&FC, &M);
            pthread_mutex_unlock(&M);
            continue;
        }
        char out[700], err[200];
        int rc = pod_is_path(want) ? pod_fetch(want, out, sizeof out, &never, NULL, err, sizeof err)
                                   : remote_fetch(want, out, sizeof out, &never, NULL, err, sizeof err);
        if (!rc) { fetched = 1; fails = 0; }
        else {   /* offline or failing: ask less and less often, or when something changes */
            fails = MIN(fails + 1, 5);
            pthread_mutex_lock(&M);
            if (rev == fetch_rev_ && !quit_) wait_ms(&FC, net_up() ? 8000 << fails : 4000 << fails);
            pthread_mutex_unlock(&M);
        }
        free(want);
    }
    return NULL;
}


/* Headphone buttons and Bluetooth (dis)connects, as the Kindle's Bluetooth
 * service announces them over lipc:
 *   BTavrcpCommand 0|1  pause / play: earbuds alternate these on their own,
 *                       so either one toggles
 *   BTavrcpCommand 2    stop
 *   BTavrcpCommand 3|4  next / previous
 * What play, next and previous do is a setting (cfg.button).
 *   btavDisconnected    the headphones went (case, out of range, turned off)
 * Seen on FW 5.20.2 with some earbuds. */
static pid_t btev_pid_ = -1;

static void bt_refresh_name(void)
{
    char name[128] = "";
    run_cmd("lipc-get-prop -s com.lab126.btfd BTconnectedDevName 2>/dev/null", name, sizeof name);
    pthread_mutex_lock(&M);
    bt_set(name, 0);
    pthread_mutex_unlock(&M);
}

#define PLAY_TWICE_MS 600.0
static double play_due_;   /* play was pressed once: what it does waits for a second press. Under M */

static int button_action(int b)
{
    pthread_mutex_lock(&M);
    const char *p = !spot_on_ && nq_ && cur_ >= 0 && cur_ < nq_ ? q_[cur_] : NULL;
    int spoken = p && !is_stream_url(p) && (pod_is_path(p) || dur_ >= RESUME_MIN_DUR || speed_of(p) != 100);
    int a = cfg.button[spoken][b];
    if (a == HA_SAME) a = cfg.button[0][b];
    pthread_mutex_unlock(&M);
    return a;
}

/* Must hold M. Adds the place that plays to the UI's bookmarks (ui_marks.c). */
static void bookmark_here(void)
{
    if (spot_on_ || state_ == ST_STOPPED || !nq_ || cur_ < 0 || cur_ >= nq_ || is_stream_url(q_[cur_])) return;
    FILE *f = fopen(DATA_DIR "/bookmarks.tsv", "a");
    if (!f) return;
    fprintf(f, "%.1f\t%ld\t%s\t\n", pos_, (long)time(NULL), q_[cur_]);
    if (fclose(f)) logmsg("couldn't write the bookmark");
}

static void button_run(int a)
{
    char line[40] = "", out[64];
    pthread_mutex_lock(&M);
    update_position();
    double pos = spot_on_ ? spot_pos() : pos_, dur = spot_on_ ? sp_.dur : dur_;
    switch (a) {
    case HA_TOGGLE: strcpy(line, "TOGGLE"); break;
    case HA_NEXT: strcpy(line, "NEXT"); break;
    case HA_PREV: strcpy(line, "PREV"); break;
    case HA_FWD:
        if (dur > 0 && pos + cfg.pod_skip_fwd > dur - 1) strcpy(line, "NEXT");
        else snprintf(line, sizeof line, "SEEK %.1f", pos + cfg.pod_skip_fwd);
        break;
    case HA_BACK: snprintf(line, sizeof line, "SEEK %.1f", MAX(0, pos - cfg.pod_skip_back)); break;
    case HA_LOUDER: strcpy(line, "VOLUP"); break;
    case HA_QUIETER: strcpy(line, "VOLDOWN"); break;
    case HA_SHUFFLE: snprintf(line, sizeof line, "SHUFFLE %d", !(spot_on_ ? sp_.shuf : shuffle_)); break;
    case HA_BOOKMARK: bookmark_here(); break;
    case HA_SLEEP: strcpy(line, sleep_mode == SLEEP_OFF ? "SLEEP 30" : "SLEEP 0"); break;
    }
    if ((a == HA_FWD || a == HA_BACK) && state_ == ST_STOPPED) line[0] = 0;
    pthread_mutex_unlock(&M);
    logmsg("headphones: %s", line[0] ? line : a == HA_BOOKMARK ? "bookmark" : "nothing to do");
    if (line[0]) handle(line, out, sizeof out);
}

static void button_press(int b)
{
    if (b != HB_PLAY) { button_run(button_action(b)); return; }
    int twice = button_action(HB_PLAY2);
    if (twice == HA_NONE) { button_run(button_action(HB_PLAY)); return; }   /* nothing to wait for */
    pthread_mutex_lock(&M);
    int second = play_due_ > 0;
    play_due_ = second ? 0 : now_ms() + PLAY_TWICE_MS;
    pthread_mutex_unlock(&M);
    if (second) button_run(twice);
    else kick();
}

/* From the main loop: one press it was. Returns how long to wait for a second, or a huge number. */
static double button_tick(double now)
{
    pthread_mutex_lock(&M);
    double left = play_due_ > 0 ? play_due_ - now : 1e9;
    if (left <= 0) play_due_ = 0;
    pthread_mutex_unlock(&M);
    if (left > 0) return left;
    button_run(button_action(HB_PLAY));
    return 0;   /* look again at once: the state changed */
}

static void bt_event(const char *ev)
{
    char out[64];
    int code;
    if (sscanf(ev, "BTavrcpCommand %d", &code) == 1) {
        logmsg("headphones: button %d", code);
        if (code == 0 || code == 1) button_press(HB_PLAY);
        else if (code == 3) button_press(HB_NEXT);
        else if (code == 4) button_press(HB_PREV);
        else if (code == 2) { char line[16] = "PAUSE"; handle(line, out, sizeof out); }
    } else if (!strncmp(ev, "btavDisconnected", 16)) {
        pthread_mutex_lock(&M);
        bt_set("", 1);
        int playing = state_ == ST_PLAYING;
        pthread_mutex_unlock(&M);
        if (playing) {   /* the Kindle has no speaker: the music would play to nobody */
            logmsg("headphones: disconnected, pausing");
            char line[16] = "PAUSE";
            handle(line, out, sizeof out);
        }
    } else if (!strncmp(ev, "btavConnected", 13) || !strncmp(ev, "audioDeviceConnected", 20) ||
               !strncmp(ev, "Connect_Result", 14) || !strncmp(ev, "BTstateChanged", 14)) {
        bt_refresh_name();
    }
    kick();
}

static void *bt_events_thread(void *arg)
{
    (void)arg;
    while (!quit_) {
        int fd[2];
        if (pipe(fd)) return NULL;
        pid_t p = fork();
        if (p == 0) {
            dup2(fd[1], 1);
            close(fd[0]); close(fd[1]);
            int nul = open("/dev/null", O_WRONLY);
            if (nul >= 0) dup2(nul, 2);
            execlp("lipc-wait-event", "lipc-wait-event", "-m", "com.lab126.btfd", "*", (char *)NULL);
            _exit(127);
        }
        close(fd[1]);
        if (p < 0) { close(fd[0]); return NULL; }
        btev_pid_ = p;
        FILE *f = fdopen(fd[0], "r");
        char line[256];
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            bt_event(line);
        }
        if (f) fclose(f);
        waitpid(p, NULL, 0);
        btev_pid_ = -1;
        if (!quit_) sleep(3);   /* lipc not up yet, or it went away: try again */
    }
    return NULL;
}

#define PARK_MS 30000.0              /* paused or stopped this long: close the sound output */
#define IDLE_EXIT_MS (15 * 60000.0)

int daemon_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    signal(SIGPIPE, SIG_IGN);
    mkdir_p(DATA_DIR);
    log_open(DATA_DIR "/daemon.log");
    settings_load();
    dsp_configure();
    logmsg("sleeve daemon %s starting", SLEEVE_VERSION);
    srand((unsigned)time(NULL));
    if (gst_load() || pipeline_create()) return 1;
    int ls = listen_sock();
    if (ls < 0) return 1;

    restore_state();
    resume_load();
    speeds_load();
    plays_compact();
    apply_volume();
    run_cmd("lipc-set-prop com.lab126.btfd ensureBTconnection 1 2>/dev/null", NULL, 0);

    pthread_t th;
    pthread_create(&th, NULL, audio_thread, NULL);
    scrobble_start();
    connect_start(spot_event, spot_volume);
    pthread_t pf;
    pthread_create(&pf, NULL, prefetch_thread, NULL);
    pthread_detach(pf);
#ifndef SLEEVE_HOST
    pthread_t bte;
    pthread_create(&bte, NULL, bt_events_thread, NULL);
    pthread_detach(bte);
#endif

    if (pipe(kick_)) return 1;
    for (int i = 0; i < 2; i++) { fcntl(kick_[i], F_SETFL, O_NONBLOCK); fcntl(kick_[i], F_SETFD, FD_CLOEXEC); }

    enum { FIX = 2, MAXFD = 10 };   /* the listening socket, the kick pipe, then clients */
    struct pollfd fds[MAXFD];
    int nfds = FIX;
    fds[0] = (struct pollfd){ ls, POLLIN, 0 };
    fds[1] = (struct pollfd){ kick_[0], POLLIN, 0 };
    char bufs[MAXFD][512];
    int blen[MAXFD] = { 0 }, watch[MAXFD] = { 0 };
    double last_bt = -1e9, last_defer = -1e9, last_save = now_ms(), idle_since = now_ms(), quiet_since = now_ms(), save_at = 0;
    int last_cur = -1, last_st = -1, wait = 0;
    uint32_t seen = 0;

    while (!quit_) {
        int got = poll(fds, (nfds_t)nfds, wait);
        if (got > 0 && (fds[1].revents & POLLIN)) { char k[64]; while (read(kick_[0], k, sizeof k) > 0) {} }
        if (got > 0 && (fds[0].revents & POLLIN)) {
            int c = accept4(ls, NULL, NULL, SOCK_CLOEXEC);
            if (c >= 0 && nfds < MAXFD) { fds[nfds] = (struct pollfd){ c, POLLIN, 0 }; blen[nfds] = watch[nfds] = 0; nfds++; }
            else if (c >= 0) close(c);
        }
        for (int i = FIX; i < nfds && got > 0; i++) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t r = read(fds[i].fd, bufs[i] + blen[i], sizeof bufs[i] - 1 - blen[i]);
            if (r <= 0) {
                close(fds[i].fd);
                fds[i] = fds[nfds - 1];
                memcpy(bufs[i], bufs[nfds - 1], blen[nfds - 1]);
                blen[i] = blen[nfds - 1];
                watch[i] = watch[nfds - 1];
                nfds--; i--;
                continue;
            }
            blen[i] += r;
            bufs[i][blen[i]] = 0;
            char *nl;
            while ((nl = strchr(bufs[i], '\n'))) {
                *nl = 0;
                char reply[4096];
                if (!strcmp(bufs[i], "WATCH")) { watch[i] = 1; snprintf(reply, sizeof reply, "OK"); }
                else {
                    handle(bufs[i], reply, sizeof reply);
                    if (strncmp(bufs[i], "STATUS", 6) && strncmp(bufs[i], "SCREEN", 6) && strncmp(bufs[i], "QUEUE", 5)) save_at = now_ms() + 5000;
                }
                size_t rl = strlen(reply);
                reply[rl++] = '\n';
                if (write(fds[i].fd, reply, rl) < 0) {}
                size_t rest = blen[i] - (nl + 1 - bufs[i]);
                memmove(bufs[i], nl + 1, rest + 1);
                blen[i] = (int)rest;
            }
            if (blen[i] >= (int)sizeof bufs[i] - 1) blen[i] = 0; /* garbage */
        }
        bus_check();

        double now = now_ms(), press = button_tick(now);
        pthread_mutex_lock(&M);
        if (clients_ != nfds - FIX) { clients_ = nfds - FIX; pthread_cond_broadcast(&C); }
        update_position();
        sleep_tick(now);
        int was_alone = alone_at_ > 0, alone = alone_tick(now), starts_alone = !was_alone && alone_at_ > 0;
        int st = state_, cur = cur_;
        char spath[1024];
        snprintf(spath, sizeof spath, "%s", nq_ && cur_ >= 0 && cur_ < nq_ ? q_[cur_] : "");
        if (spot_on_) spath[0] = 0;   /* Spotify reports its own plays */
        double sdur = dur_, fade_in = sleep_mode == SLEEP_TIMER && st == ST_PLAYING ? sleep_at - now : 1e9;
        /* anything a screen shows, apart from the time: watchers are told, and the fetcher looks again */
        char sig[2048];
        snprintf(sig, sizeof sig, "%s|%d|%d|%d|%d|%u|%d|%d|%d|%s|%s|%s|%d|%d|%d|%s", spath, st, cur, nq_, qv_, gen_, vol_pct, shuffle_, repeat_,
                 bt_, no_phones_ ? "alone" : fetch_err_, sound_dev_, sound_rev_, sleep_mode, spot_on_, spot_on_ ? sp_.uri : "");
        uint32_t h = fnv1a(sig);
        int changed = h != seen;
        seen = h;
        if (changed) { fetch_rev_++; pthread_cond_broadcast(&FC); }
        if (st == ST_PLAYING || changed) quiet_since = now;
        else if (now - quiet_since > PARK_MS) park();
        int parked = parked_ || spot_on_;
        pthread_mutex_unlock(&M);
        for (int i = FIX; i < nfds && changed; i++)
            if (watch[i] && send(fds[i].fd, "*\n", 2, MSG_DONTWAIT) < 0) { /* gone, or it has plenty to read already */ }
        scrobble_tick(spath[0] ? spath : NULL, st == ST_PLAYING, sdur);
        plays_tick(spath[0] ? spath : NULL, st == ST_PLAYING, sdur);

        /* Bluetooth tells us when it changes. Ask when a client arrives, and
         * now and then while playing in case an event went missing. */
        static int had;
        if ((nfds - FIX > had && now - last_bt > 5000) || (st == ST_PLAYING && now - last_bt > 120000)) {
            bt_refresh_name();
            last_bt = now;
        }
        had = nfds - FIX;
        if (starts_alone) {   /* reach for the headphones used last */
            bt_refresh_name();
            last_bt = now;
            run_cmd("lipc-set-prop com.lab126.btfd ensureBTconnection 1 2>/dev/null", NULL, 0);
        }
        if (alone) {          /* ask before believing it: an event may have gone missing */
            char on[16] = "";
            bt_refresh_name();
            run_cmd("lipc-get-prop com.lab126.btfd BTstate 2>/dev/null", on, sizeof on);
            pthread_mutex_lock(&M);
            if (on[0] && atoi(on) != 2 && !bt_[0] && state_ == ST_PLAYING) alone_pause();
            else alone_at_ = now;   /* connected after all, or no answer: look again in a minute */
            pthread_mutex_unlock(&M);
        }
        if (st == ST_PLAYING) {
            /* keep the Kindle awake while music plays, even behind the screensaver */
            if (now - last_defer > 240000) {
                run_cmd("lipc-set-prop com.lab126.powerd deferSuspend 300 2>/dev/null", NULL, 0);
                last_defer = now;
            }
        } else last_defer = -1e9;
        if (st == ST_PLAYING || nfds > FIX) idle_since = now;
        if (cur != last_cur || st != last_st || (st == ST_PLAYING && now - last_save > 60000) || (save_at > 0 && now >= save_at)) {
            pthread_mutex_lock(&M);
            resume_tick();
            save_state();
            pthread_mutex_unlock(&M);
            last_cur = cur;
            last_st = st;
            last_save = now;
            save_at = 0;
        }
        if (now - idle_since > IDLE_EXIT_MS) {
            logmsg("idle for 15 minutes, exiting");
            break;
        }
        /* sleep until something is due; with nothing playing that is usually never */
        double due = 1e9;
        if (st == ST_PLAYING) due = fade_in < 11000 ? 250 : 1000;
        else if (!parked) due = quiet_since + PARK_MS - now + 50;
        if (save_at > 0) due = MIN(due, save_at - now + 10);
        due = MIN(due, press);
        if (nfds == FIX) due = MIN(due, idle_since + IDLE_EXIT_MS - now + 50);
        wait = due >= 1e9 ? -1 : (int)MAX(due, 0);
    }

    pthread_mutex_lock(&M);
    quit_ = 1;
    resume_tick();
    save_state();
    pthread_cond_broadcast(&C);
    pthread_cond_broadcast(&FC);
    pthread_mutex_unlock(&M);
    pthread_join(th, NULL);
    connect_stop();
    if (btev_pid_ > 0) kill(btev_pid_, SIGTERM);   /* the lipc listener ends with us */
    gst.set_state(pipe_, GST_STATE_NULL);
    unlink(SOCK_PATH);
    logmsg("daemon stopped");
    return 0;
}
