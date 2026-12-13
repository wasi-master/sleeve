/* Spotify Connect in the player; included by daemon.c.
 *
 * When the Spotify app starts playing on the Kindle, the player steps aside:
 * your own queue is paused where it was, and the receiver's samples go down
 * the same path (equalizer, volume, Bluetooth). Buttons on the Kindle and on
 * the headphones go to Spotify meanwhile. Playing anything in Sleeve, or
 * moving playback to another device in the app, ends it. */

static struct {
    char uri[160], title[256], artist[256], album[256], from[96], cover[160];   /* cover: a file, once it's here */
    double pos, at, dur;     /* pos was right at now_ms() == at */
    int loading, ended;      /* ended: the track ran out by itself, so the next one follows on without a gap */
    int shuf, rep;
    int was;                 /* the player's own state before */
    double own_pos;
    char sleep_uri[160];     /* for "stop after this song" */
    double ignore_until;     /* Sleeve just took over: the app's last "playing" is old news */
    char user[96];
} sp_;

static int spot_volume(void) { return vol_pct; }   /* an int: no lock needed */

/* Must hold M. */
static double spot_pos(void)
{
    double p = sp_.pos + (state_ == ST_PLAYING && !sp_.loading ? (now_ms() - sp_.at) / 1000 : 0);
    return sp_.dur > 0 && p > sp_.dur ? sp_.dur : p;
}

static void spot_set_pos(double p) { sp_.pos = p; sp_.at = now_ms(); }

/* Must hold M. Throws away sound already on its way: after a skip or a seek. */
static void spot_flush(void)
{
    connect_drain();
    gen_++;
}

/* Must hold M. */
static void spot_enter(void)
{
    update_position();
    resume_tick();
    sp_.was = state_ == ST_STOPPED ? ST_STOPPED : ST_PAUSED;
    sp_.own_pos = pos_;
    spot_on_ = 1;
    nsegs_ = 0;
    ended_ = 0;
    fetch_cancel_ = 1;
    fetch_err_[0] = 0;
    state_ = ST_PLAYING;
    gen_++;
    snprintf(sp_.sleep_uri, sizeof sp_.sleep_uri, "%s", sp_.uri);
    logmsg("spotify: playing here");
    connect_send("volume %d", vol_pct * 65535 / 100);
    pthread_cond_signal(&C);
}

/* Must hold M. Back to the player's own queue, paused where it was. */
static void spot_leave(void)
{
    if (!spot_on_) return;
    spot_on_ = 0;
    logmsg("spotify: done here");
    int own = nq_ && cur_ >= 0 && cur_ < nq_;
    if (sp_.was == ST_PAUSED && own && !is_stream_url(q_[cur_])) request(cur_, sp_.own_pos, 1);
    else {
        double p = own && !is_stream_url(q_[cur_]) ? sp_.own_pos : 0;
        request(-1, 0, 0);
        pos_ = p;
    }
}

/* Must hold M. Something in Sleeve wants to play: tell the app to stop. */
static void spot_take_over(void)
{
    if (!spot_on_) return;
    sp_.ignore_until = now_ms() + 4000;
    connect_send("pause");
    spot_leave();
}

/* ---------- covers ---------- */

static void *spot_cover_thread(void *arg)
{
    char *url = arg, err[200], name[40], path[160];
    snprintf(name, sizeof name, "cover-%08x.img", fnv1a(url));
    snprintf(path, sizeof path, SPOTIFY_DIR "/%s", name);
    if (access(path, F_OK) && net_download(url, path, NULL, NULL, err, sizeof err)) {
        logmsg("spotify: cover: %s", err);
        free(url);
        return NULL;
    }
    pthread_mutex_lock(&M);
    if (!strcmp(sp_.cover, url)) {
        snprintf(sp_.cover, sizeof sp_.cover, "%s", path);
        DIR *d = opendir(SPOTIFY_DIR);   /* one cover is enough */
        for (struct dirent *e; d && (e = readdir(d));) {
            char old[400];
            if (strncmp(e->d_name, "cover-", 6) || !strcmp(e->d_name, name)) continue;
            snprintf(old, sizeof old, SPOTIFY_DIR "/%s", e->d_name);
            unlink(old);
        }
        if (d) closedir(d);
    }
    pthread_mutex_unlock(&M);
    free(url);
    return NULL;
}

/* ---------- events from the receiver (its thread) ---------- */

static void spot_event(char **f, int n)
{
    const char *ev = f[0], *a = n > 1 ? f[1] : "";
    pthread_mutex_lock(&M);
    if (!strcmp(ev, "track") && n >= 7) {
        int skipped = spot_on_ && !sp_.ended;
        snprintf(sp_.uri, sizeof sp_.uri, "%s", f[1]);
        snprintf(sp_.title, sizeof sp_.title, "%s", f[2]);
        snprintf(sp_.artist, sizeof sp_.artist, "%s", f[3]);
        snprintf(sp_.album, sizeof sp_.album, "%s", f[4]);
        sp_.dur = atof(f[5]) / 1000;
        sp_.ended = 0;
        spot_set_pos(0);
        snprintf(sp_.cover, sizeof sp_.cover, "%s", f[6]);   /* the address, until the file is here */
        if (f[6][0]) {
            pthread_t t;
            if (!pthread_create(&t, NULL, spot_cover_thread, xstrdup(f[6]))) pthread_detach(t);
        }
        if (skipped) spot_flush();
    } else if (!strcmp(ev, "playing")) {
        sp_.loading = 0;
        if (now_ms() >= sp_.ignore_until) {
            if (!spot_on_) spot_enter();
            else if (state_ != ST_PLAYING) { state_ = ST_PLAYING; gst.set_state(pipe_, GST_STATE_PLAYING); }
            spot_set_pos(atof(a) / 1000);
        } else connect_send("pause");
    } else if (!strcmp(ev, "paused")) {
        sp_.loading = 0;
        sp_.ignore_until = 0;
        if (spot_on_) {
            state_ = ST_PAUSED;
            gst.set_state(pipe_, GST_STATE_PAUSED);
            spot_set_pos(atof(a) / 1000);
        } else connect_drain();
    } else if (!strcmp(ev, "seeked")) {
        spot_set_pos(atof(a) / 1000);
        if (spot_on_) spot_flush();
    } else if (!strcmp(ev, "position")) {
        spot_set_pos(atof(a) / 1000);
    } else if (!strcmp(ev, "loading")) {
        spot_set_pos(spot_pos());
        sp_.loading = 1;
    } else if (!strcmp(ev, "end")) {
        sp_.ended = 1;
    } else if (!strcmp(ev, "volume")) {
        if (spot_on_) { vol_pct = CLAMP((atoi(a) * 100 + 32767) / 65535, 0, 100); apply_volume(); }
    } else if (!strcmp(ev, "shuffle")) {
        sp_.shuf = atoi(a);
    } else if (!strcmp(ev, "repeat")) {
        sp_.rep = atoi(a);
    } else if (!strcmp(ev, "client")) {
        snprintf(sp_.from, sizeof sp_.from, "%s", a);
    } else if (!strcmp(ev, "connected")) {
        snprintf(sp_.user, sizeof sp_.user, "%s", a);
    } else if (!strcmp(ev, "stopped") || !strcmp(ev, "disconnected") || !strcmp(ev, "gone")) {
        sp_.loading = sp_.ended = 0;
        sp_.ignore_until = 0;
        spot_leave();
    } else if (!strcmp(ev, "unavailable")) {
        logmsg("spotify: that track can't be played here");
    }
    pthread_cond_broadcast(&C);
    kick();
    pthread_mutex_unlock(&M);
}

/* ---------- commands ---------- */

/* Must hold M, with Spotify playing here. 1 when the command was for Spotify. */
static int spot_command(const char *cmd, const char *arg)
{
    if (!strcmp(cmd, "TOGGLE") || !strcmp(cmd, "PLAY") || !strcmp(cmd, "PAUSE")) {
        int play = !strcmp(cmd, "PLAY") || (!strcmp(cmd, "TOGGLE") && state_ != ST_PLAYING);
        if (play == (state_ == ST_PLAYING)) return 1;
        spot_set_pos(spot_pos());
        state_ = play ? ST_PLAYING : ST_PAUSED;   /* at once; the receiver confirms */
        gst.set_state(pipe_, play ? GST_STATE_PLAYING : GST_STATE_PAUSED);
        connect_send(play ? "play" : "pause");
    } else if (!strcmp(cmd, "NEXT") || !strcmp(cmd, "PREV")) {
        connect_send(cmd[0] == 'N' ? "next" : "prev");
    } else if (!strcmp(cmd, "SEEK")) {
        double p = CLAMP(atof(arg), 0, sp_.dur);
        spot_set_pos(p);
        connect_send("seek %ld", (long)(p * 1000));
    } else if (!strcmp(cmd, "SHUFFLE")) {
        sp_.shuf = atoi(arg) != 0;
        connect_send("shuffle %d", sp_.shuf);
    } else if (!strcmp(cmd, "REPEAT")) {
        sp_.rep = CLAMP(atoi(arg), 0, 2);
        connect_send("repeat %d", sp_.rep);
    } else return 0;
    return 1;
}

/* Must hold M. */
static void spot_status(char *out, size_t cap, int sleep_left)
{
    snprintf(out, cap, "OK\tst=%d\tcur=%d\tn=%d\tpos=%.2f\tdur=%.2f\tvol=%d\tshuf=%d\trep=%d\tqv=%d\tsleep=%d\tbt=%s\t"
                       "fetch=-1\tlive=%d\tlname=%s\tspot=%d\tsuser=%s\tsnd=%d\tsdev=%s\tsalbum=%s\tscover=%s\ttitle=%s\tartist=%s\tpath=%s",
             state_, cur_, nq_, spot_pos(), sp_.dur, vol_pct, sp_.shuf, sp_.rep, qv_, sleep_left, bt_, sp_.loading ? 2 : 0,
             sp_.from, connect_state(), sp_.user, sound_rev_, sound_dev_, sp_.album, sp_.cover[0] == '/' ? sp_.cover : "", sp_.title, sp_.artist, sp_.uri);
}

/* ---------- the audio thread while Spotify plays ---------- */

/* Called with M held, returns with it held: moves one block along. */
static void spot_audio(unsigned *my_gen, Decoder **dec, Decoder **xdec)
{
    static int16_t pcm[4096 * OUT_CH];
    static size_t have;   /* bytes kept from a read that ended inside a frame */
    if (gen_ != *my_gen) {   /* just begun, or flushed */
        *my_gen = gen_;
        Decoder *a = *dec, *b = *xdec;
        *dec = *xdec = NULL;
        have = 0;
        pthread_mutex_unlock(&M);
        gst.set_state(pipe_, GST_STATE_READY);
        decoder_close(a);
        decoder_close(b);
        pthread_mutex_lock(&M);
        if (gen_ != *my_gen) return;
        pushed_ = 0;
        gst.set_state(pipe_, state_ == ST_PLAYING ? GST_STATE_PLAYING : GST_STATE_PAUSED);
        return;
    }
    int paused = state_ != ST_PLAYING;
    pthread_mutex_unlock(&M);
    long got = 0;
    if (paused) {   /* spot_event signals C; the timeout is only a safety net */
        pthread_mutex_lock(&M);
        if (gen_ == *my_gen && state_ != ST_PLAYING) wait_ms(&C, 2000);
        pthread_mutex_unlock(&M);
    } else if (queue_wants(*my_gen)) got = connect_read((char *)pcm + have, sizeof pcm - have, 50);
    const size_t frame = OUT_CH * sizeof(int16_t);
    size_t total = have + (size_t)got, n = total / frame;
    int16_t rest[OUT_CH];
    if (got > 0) {
        have = total - n * frame;
        memcpy(rest, (char *)pcm + n * frame, have);
        if (n) dsp_process(pcm, (long)n);
    }
    pthread_mutex_lock(&M);
    if (got <= 0 || gen_ != *my_gen) return;
    if (n) {
        size_t bytes = n * frame;
        void *buf = gst.buffer_new_allocate(NULL, bytes, NULL);
        gst.buffer_fill(buf, 0, pcm, bytes);
        BUF_PTS(buf) = pushed_ * 1000000000ull / OUT_RATE;
        BUF_DURATION(buf) = (uint64_t)n * 1000000000ull / OUT_RATE;
        pushed_ += n;
        int fr = gst.push_buffer(src_, buf);
        if (fr != 0) logmsg("spotify: push_buffer returned %d", fr);
    }
    memcpy(pcm, rest, have);
}
