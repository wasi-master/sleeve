/* Podcasts and internet radio: the two Library tabs, a show's episodes, the
 * two "find" screens, and what Now Playing shows for an episode or a
 * station. #included by ui.c, which owns the drawing helpers used here. */

/* ===================================================================== */
/* Caches: the files change under us (the phone page, the job threads)     */
/* ===================================================================== */

static long file_sig(const char *p)
{
    struct stat st;
    return stat(p, &st) ? 0 : (long)st.st_mtime * 1000003L + (long)st.st_size;
}

static PodFeed *feeds_;
static int nfeeds_;
static long feeds_sig_ = -1;
static void feeds_reload(void)
{
    long s = file_sig(POD_DIR "/feeds.tsv");
    if (s == feeds_sig_) return;
    feeds_sig_ = s;
    free(feeds_);
    nfeeds_ = pod_feeds(&feeds_);
}

static char ep_key_[12];
static PodEp *eps_;
static int neps_;
static long eps_sig_ = -1;
static void eps_reload(const char *key)
{
    char p[300];
    snprintf(p, sizeof p, "%s/%s.tsv", POD_DIR, key);
    long s = file_sig(p);
    if (s == eps_sig_ && !strcmp(key, ep_key_)) return;
    eps_sig_ = s;
    snprintf(ep_key_, sizeof ep_key_, "%s", key);
    free(eps_);
    neps_ = pod_episodes(key, &eps_);
}

static Station *stations_;
static int nstations_;
static long stations_sig_ = -1;
static void stations_reload(void)
{
    long s = file_sig(RADIO_DIR "/stations.tsv");
    if (s == stations_sig_) return;
    stations_sig_ = s;
    free(stations_);
    nstations_ = radio_saved(&stations_);
}

static int listen_saved(void)
{
    feeds_reload();
    stations_reload();
    return nfeeds_ + nstations_;
}

/* A downloaded episode, checked by its own extension (cheaper than trying all). */
static int ep_downloaded(const char *key, const PodEp *e)
{
    char p[400];
    snprintf(p, sizeof p, "%s/dl/%s/%s.%s", POD_DIR, key, e->id, e->ext);
    struct stat st;
    return !stat(p, &st) && st.st_size > 0;
}

static double resume_of(const char *path)
{
    resume_reload();
    for (int i = 0; i < nresume_; i++) if (!strcmp(resume_[i].path, path)) return resume_[i].pos;
    return 0;
}

static void fmt_day(char *out, size_t cap, long t)
{
    if (!t) { snprintf(out, cap, "Undated"); return; }
    time_t tt = t, now = time(NULL);
    struct tm a, b;
    localtime_r(&tt, &a);
    localtime_r(&now, &b);
    long days = (long)(now - tt) / 86400;
    if (days < 1 && a.tm_mday == b.tm_mday) snprintf(out, cap, "Today");
    else if (days < 2 && t < now) snprintf(out, cap, "Yesterday");
    else if (a.tm_year == b.tm_year) strftime(out, cap, "%e %b", &a);
    else strftime(out, cap, "%e %b %Y", &a);
    if (out[0] == ' ') memmove(out, out + 1, strlen(out));
}

static void fmt_minutes(char *out, size_t cap, int secs)
{
    if (secs <= 0) out[0] = 0;
    else if (secs >= 3600) snprintf(out, cap, "%d h %d min", secs / 3600, secs % 3600 / 60);
    else snprintf(out, cap, "%d min", MAX(1, (secs + 30) / 60));
}

/* ===================================================================== */
/* What is playing: an episode, a station, a song, or Spotify              */
/* ===================================================================== */

static int now_kind(void)
{
    if (!strncmp(S.path, "spotify:", 8)) return NK_SPOT;
    if (pod_is_path(S.path)) return NK_POD;
    if (is_stream_url(S.path)) return NK_RADIO;
    return NK_TRACK;
}

/* The last station played from a search, so its name shows before (or
 * instead of) the stream's own. */
static char played_name_[160], played_url_[600], played_logo_[400];

static void station_name(const char *url, char *out, size_t cap)
{
    Station st;
    if (!radio_find(url, &st)) snprintf(out, cap, "%s", st.name);
    else if (!strcmp(url, played_url_) && played_name_[0]) snprintf(out, cap, "%s", played_name_);
    else if (S.lname[0]) snprintf(out, cap, "%s", S.lname);
    else {   /* the host, at least */
        const char *h = strstr(url, "://");
        h = h ? h + 3 : url;
        snprintf(out, cap, "%.*s", (int)strcspn(h, "/:"), h);
    }
}

static void now_text(char *title, size_t tc, char *sub, size_t sc)
{
    title[0] = sub[0] = 0;
    if (now_kind() == NK_SPOT) {
        snprintf(title, tc, "%s", S.title);
        snprintf(sub, sc, "%s%s%s", S.artist, S.salbum[0] && S.artist[0] ? " \xc2\xb7 " : "", S.salbum);
    } else if (now_kind() == NK_POD) {
        PodFeed f;
        PodEp e;
        if (!pod_lookup(S.path, &f, &e)) {
            char d[32];
            fmt_day(d, sizeof d, e.date);
            snprintf(title, tc, "%s", e.title);
            snprintf(sub, sc, "%s \xc2\xb7 %s", f.title, d);
        } else snprintf(title, tc, "Podcast episode");
    } else if (now_kind() == NK_RADIO) {
        station_name(S.path, title, tc);
        snprintf(sub, sc, "%s", S.ltitle[0] ? S.ltitle : "Live radio");
    } else snprintf(title, tc, "%s", path_base(S.path));
}

/* Anything in the queue that isn't a library song. */
static void item_text(const char *path, char *title, size_t tc, char *sub, size_t sc, double *dur)
{
    char key[12], id[20];
    if (!pod_parse_path(path, key, id)) {
        snprintf(title, tc, "Podcast episode");
        feeds_reload();
        eps_reload(key);   /* kept between rows, so a page reads each show once */
        for (int i = 0; i < neps_; i++) {
            if (strcmp(eps_[i].id, id)) continue;
            char d[32];
            fmt_day(d, sizeof d, eps_[i].date);
            snprintf(title, tc, "%s", eps_[i].title);
            snprintf(sub, sc, "%s", d);
            *dur = eps_[i].dur;
            break;
        }
        for (int i = 0; i < nfeeds_; i++) {
            if (strcmp(feeds_[i].key, key)) continue;
            char d[32];
            snprintf(d, sizeof d, "%s", sub);
            snprintf(sub, sc, "%s%s%s", feeds_[i].title, d[0] ? " \xc2\xb7 " : "", d);
            break;
        }
    } else if (is_stream_url(path)) {
        station_name(path, title, tc);
        snprintf(sub, sc, "Radio");
    }
}

static cairo_surface_t *now_cover(int size)
{
    char t[300], s[300], p[400];
    now_text(t, sizeof t, s, sizeof s);
    if (now_kind() == NK_SPOT) return art_image(S.scover, S.salbum[0] ? S.salbum : t, S.artist, size);
    if (now_kind() == NK_POD) {
        char key[12], id[20];
        pod_parse_path(S.path, key, id);
        pod_cover(key, p, sizeof p);
        PodFeed f;
        return art_image(p, pod_feed(key, &f) ? t : f.title, "Podcast", size);
    }
    if (now_kind() == NK_RADIO) {
        radio_logo(S.path, p, sizeof p);
        return art_image(p, t, "Radio", size);
    }
    return art_drawn(fnv1a(S.path), path_base(S.path), "", size, 1);
}

static int now_station_saved(void) { return !radio_find(S.path, NULL); }

/* A round arrow with the seconds inside: skip back or forward in an episode. */
static void ic_skip_secs(cairo_t *cr, Icon ic, int secs, int fwd)
{
    double r = ic.px * 0.44;
    cairo_set_line_width(cr, MAX(3, ic.px / 18));
    cairo_new_path(cr);
    if (fwd) cairo_arc(cr, ic.cx, ic.cy, r, -M_PI / 2 + 0.5, -M_PI / 2 + 2 * M_PI - 0.2);
    else cairo_arc_negative(cr, ic.cx, ic.cy, r, -M_PI / 2 - 0.5, -M_PI / 2 - 2 * M_PI + 0.2);
    cairo_stroke(cr);
    /* the arrowhead at the top */
    double ax = ic.cx + (fwd ? 1 : -1) * r * 0.42, ay = ic.cy - r;
    double d = fwd ? -1 : 1;
    cairo_move_to(cr, ax + d * r * 0.36, ay - r * 0.30);
    cairo_line_to(cr, ax, ay);
    cairo_line_to(cr, ax + d * r * 0.36, ay + r * 0.30);
    cairo_stroke(cr);
    char n[8];
    snprintf(n, sizeof n, "%d", secs);
    Style st = { F_INTER_SEMI, ic.px * 0.36, 0, 0 };
    text(cr, &st, ic.cx, ic.cy + ic.px * 0.13, CENTER, 0, n);
}

/* ===================================================================== */
/* Library tabs                                                            */
/* ===================================================================== */

static int listen_count(int tab)
{
    if (tab == TAB_PODCASTS) { feeds_reload(); return nfeeds_ + 1; }   /* row 0: find */
    stations_reload();
    return nstations_ + 1;
}

static void find_row(cairo_t *cr, double y, const char *title, const char *sub, int act)
{
    gray(cr, 0);
    ic_search(cr, (Icon){ PADX + 44, y + LIST_ROW / 2.0, 52 });
    text(cr, &T_ROW_B, PADX + 112, y + 50, LEFT, CW - 200, title);
    gray(cr, 0x55);
    text(cr, &T_ROW_SUB, PADX + 112, y + 90, LEFT, CW - 200, sub);
    gray(cr, 0x88);
    ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
    hit(PADX, y, CW, LIST_ROW, act, 0, 1);
}

static void draw_podcasts_tab(cairo_t *cr, int page, int per)
{
    feeds_reload();
    PodStatus *ps;
    pod_status_lock(&ps);
    int refreshing = ps->busy && ps->kind == PJ_REFRESH, dl = ps->dl_queued;
    pod_status_unlock();
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i > nfeeds_) break;
        double y = LIST_TOP + k * LIST_ROW;
        if (i == 0) {
            char sub[120];
            if (refreshing) snprintf(sub, sizeof sub, "Looking for new episodes\xe2\x80\xa6");
            else if (dl) snprintf(sub, sizeof sub, "Downloading %d episode%s", dl, dl == 1 ? "" : "s");
            else snprintf(sub, sizeof sub, "Search, or browse what's popular");
            find_row(cr, y, "Find podcasts", sub, A_POD_FIND);
            row_divider(cr, y + LIST_ROW);
            continue;
        }
        PodFeed *f = &feeds_[i - 1];
        char cp[300], sub[300], d[32];
        pod_cover(f->key, cp, sizeof cp);
        cover_at(cr, art_image(cp, f->title, "Podcast", 88), PADX, y + 12, 88, 2);
        int fresh = pod_unplayed_new(f);
        fmt_day(d, sizeof d, f->latest);
        if (fresh) snprintf(sub, sizeof sub, "%d new \xc2\xb7 %s", fresh, f->author[0] ? f->author : d);
        else snprintf(sub, sizeof sub, "Latest %s%s%s", d, f->author[0] ? " \xc2\xb7 " : "", f->author);
        gray(cr, 0);
        text(cr, &T_ROW_B, PADX + 112, y + 50, LEFT, CW - 200, f->title);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + 112, y + 90, LEFT, CW - 200, sub);
        if (fresh) { gray(cr, 0); cairo_arc(cr, W - PADX - 70, y + LIST_ROW / 2.0, 9, 0, 2 * M_PI); cairo_fill(cr); }
        gray(cr, 0x88);
        ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
        hit(PADX, y, CW, LIST_ROW, A_POD_OPEN, i - 1, 1);
        row_divider(cr, y + LIST_ROW);
    }
    if (!nfeeds_) {
        double y = LIST_TOP + LIST_ROW + 80;
        gray(cr, 0);
        text(cr, &T_H1_IT_SM, PADX, y + 40, LEFT, CW, "No podcasts yet");
        gray(cr, 0x55);
        text_wrap(cr, &T_BODY, PADX, y + 120, CW, 52, 4, LEFT,
                  "Find a show, or import an OPML file through Upload over Wi-Fi.");
    }
}

static void draw_radio_tab(cairo_t *cr, int page, int per)
{
    stations_reload();
    int playing = now_kind() == NK_RADIO;
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i > nstations_) break;
        double y = LIST_TOP + k * LIST_ROW;
        if (i == 0) {
            find_row(cr, y, "Find stations", "By name or kind of music", A_RAD_FIND);
            row_divider(cr, y + LIST_ROW);
            continue;
        }
        Station *s = &stations_[i - 1];
        char lp[300], sub[300];
        radio_logo(s->url, lp, sizeof lp);
        cover_at(cr, art_image(lp, s->name, "Radio", 88), PADX, y + 12, 88, 2);
        radio_describe(s, sub, sizeof sub);
        int on = playing && !strcmp(S.path, s->url);
        gray(cr, 0);
        text(cr, on ? &T_ROW_ON : &T_ROW_B, PADX + 112, y + 50, LEFT, CW - 200, s->name);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + 112, y + 90, LEFT, CW - 200, sub);
        if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - 30, y + LIST_ROW / 2.0, 34 }); }
        hit(PADX, y, CW, LIST_ROW, A_RAD_PLAY, i - 1, 1);
        row_divider(cr, y + LIST_ROW);
    }
    if (!nstations_) {
        double y = LIST_TOP + LIST_ROW + 80;
        gray(cr, 0);
        text(cr, &T_H1_IT_SM, PADX, y + 40, LEFT, CW, "No stations yet");
        gray(cr, 0x55);
        text_wrap(cr, &T_BODY, PADX, y + 120, CW, 52, 4, LEFT,
                  "Find a station and tap Save to keep it here.");
    }
}

/* ===================================================================== */
/* A show                                                                  */
/* ===================================================================== */

#define EP_TOP 440
#define EP_ROW 124
#define EP_PER ((PAGER_Y - EP_TOP) / EP_ROW)

static char show_key_[12];

static void open_show(const char *key)
{
    snprintf(show_key_, sizeof show_key_, "%s", key);
    push(V_PODCAST, 0);
}

static void draw_show(cairo_t *cr)
{
    PodFeed f;
    if (pod_feed(show_key_, &f)) { draw_back(cr, "Podcasts"); return; }
    eps_reload(show_key_);
    draw_back(cr, "Podcasts");
    gray(cr, 0);
    ic_more(cr, (Icon){ W - PADX - 40, 80, 56 });
    hit(W - PADX - 96, 24, 112, 112, A_POD_MORE, 0, 1);

    char cp[300];
    pod_cover(f.key, cp, sizeof cp);
    cover_at(cr, art_image(cp, f.title, "Podcast", 240), PADX, 150, 240, 3);
    double tx = PADX + 272, tw = CW - 272;
    gray(cr, 0);
    Style ts = { F_DISPLAY, 60, -0.01, 0 };
    int lines = text_wrap(cr, &ts, tx, 210, tw, 64, 2, LEFT, f.title);
    gray(cr, 0x44);
    text(cr, &T_META, tx, 210 + (lines - 1) * 64 + 54, LEFT, tw, f.author);
    char sub[120];
    snprintf(sub, sizeof sub, "%d episode%s", neps_, neps_ == 1 ? "" : "s");
    gray(cr, 0x55);
    text(cr, &T_META, tx, 210 + (lines - 1) * 64 + 100, LEFT, tw, sub);

    PodStatus *ps;
    pod_status_lock(&ps);
    char dl_path[64];
    snprintf(dl_path, sizeof dl_path, "%s", ps->dl_path);
    int dl_pct = ps->dl_pct, refreshing = ps->busy && ps->kind == PJ_REFRESH;
    pod_status_unlock();
    draw_small_pill(cr, W - PADX, 300, refreshing ? "Checking\xe2\x80\xa6" : "Refresh", 0, refreshing ? A_NONE : A_POD_REFRESH, 0);

    gray(cr, 0);
    cairo_rectangle(cr, PADX, EP_TOP - 24, CW, 2);
    cairo_fill(cr);
    int pages = pages_for(neps_, EP_PER), page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    for (int k = 0; k < EP_PER; k++) {
        int i = page * EP_PER + k;
        if (i >= neps_) break;
        PodEp *e = &eps_[i];
        double y = EP_TOP + k * EP_ROW;
        char path[48], d[32], len[32], state[80] = "";
        pod_path(f.key, e->id, path, sizeof path);
        int played = pod_played(path), here = ep_downloaded(f.key, e), on = !strcmp(S.path, path);
        int getting = !strcmp(dl_path, path) || (on && S.fetch >= 0);
        fmt_day(d, sizeof d, e->date);
        fmt_minutes(len, sizeof len, e->dur);
        double at = played ? 0 : resume_of(path);
        if (getting) snprintf(state, sizeof state, "Downloading %d%%", on && S.fetch >= 0 ? S.fetch : dl_pct);
        else if (played) snprintf(state, sizeof state, "Played");
        else if (at > 0) { char t[24]; fmt_duration(t, sizeof t, at); snprintf(state, sizeof state, "Resume at %s", t); }
        else if (pod_job_downloading(path)) snprintf(state, sizeof state, "Waiting to download");
        char sub[200];
        snprintf(sub, sizeof sub, "%s%s%s%s%s", d, len[0] ? " \xc2\xb7 " : "", len, state[0] ? " \xc2\xb7 " : "", state);
        double rw = 96;
        gray(cr, played ? 0x77 : 0);
        text(cr, on ? &T_ROW_ON : played ? &T_ROW : &T_ROW_B, PADX, y + 52, LEFT, CW - rw, e->title);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX, y + 94, LEFT, CW - rw, sub);
        double ix = W - PADX - 34, iy = y + EP_ROW / 2.0;
        if (on) { gray(cr, 0); ic_bars(cr, (Icon){ ix, iy, 34 }); }
        else if (here) { gray(cr, 0x44); ic_check(cr, (Icon){ ix, iy, 40 }); }
        else if (!getting) {   /* a cloud: tap to download for later */
            gray(cr, 0x44);
            ic_download(cr, (Icon){ ix, iy, 44 });
            hit(W - PADX - 90, y, 100, EP_ROW, A_POD_DL, i, 1);
        }
        hit(PADX, y, CW - (here || getting || on ? 0 : 100), EP_ROW, A_POD_EP, i, 1);
        row_divider(cr, y + EP_ROW);
    }
    draw_pager(cr, page, pages);
    draw_mini(cr);
}

/* Plays an episode, then the following unplayed ones in the list (older),
 * 20 at most in all. The first plays even if already marked played. */
static void play_episode(int i)
{
    if (i < 0 || i >= neps_) return;
    FILE *q = fopen(QUEUE_FILE, "w");
    if (!q) return;
    for (int k = i, n = 0; k < neps_ && n < 20; k++) {
        char p[48];
        pod_path(ep_key_, eps_[k].id, p, sizeof p);
        if (k > i && pod_played(p)) continue;
        fprintf(q, "%s\n", p);
        n++;
    }
    fclose(q);
    ipcf("LOAD 0 0 %s", QUEUE_FILE);
    PodFeed f;
    snprintf(ctx_kind, sizeof ctx_kind, "PODCAST");
    snprintf(ctx_name, sizeof ctx_name, "%s", pod_feed(ep_key_, &f) ? "Podcast" : f.title);
    save_context();
    status_refresh();
    push(V_NOW, 0);
}

static void queue_paths(const char *cmd, char paths[][48], int n)
{
    char tmp[200];
    snprintf(tmp, sizeof tmp, "%s/pending.m3u", DATA_DIR);
    FILE *q = fopen(tmp, "w");
    if (!q) return;
    for (int i = 0; i < n; i++) fprintf(q, "%s\n", paths[i]);
    fclose(q);
    ipcf("%s %s", cmd, tmp);
    status_refresh();
}

/* ===================================================================== */
/* Finding podcasts and stations                                           */
/* ===================================================================== */

static int find_kb_;
static int find_seen_gen_ = -1;
static PodHit *phits_;
static int nphits_;
static Station *rhits_;
static int nrhits_;
static int rchip_ = 0;   /* the kind of station shown; -1 a name search */
static const char *const rchips_[] = { "Popular", "Jazz", "Classical", "News", "Rock", "Pop", "Chill", "Talk", "Dance", "Folk" };

static void open_pod_find(void)
{
    find_text_[0] = 0;
    find_kb_ = 0;
    PodStatus *ps;
    pod_status_lock(&ps);
    int have = ps->nhits > 0;
    pod_status_unlock();
    if (!have) pod_search("");
    push(V_POD_FIND, 0);
}

static void open_rad_find(void)
{
    find_text_[0] = 0;
    find_kb_ = 0;
    RadioStatus *rs;
    radio_status_lock(&rs);
    int have = rs->nhits > 0;
    radio_status_unlock();
    if (!have) { rchip_ = 0; radio_search(RQ_RADIO_POPULAR, ""); }
    push(V_RAD_FIND, 0);
}

static void find_run(void)
{
    if (TOP.v == V_POD_FIND) pod_search(find_text_);
    else if (find_text_[0]) { rchip_ = -1; radio_search(RQ_RADIO_NAME, find_text_); }
    TOP.page = 0;
}

/* Copies the latest results out of the job threads. */
static void hits_pull(void)
{
    PodStatus *ps;
    pod_status_lock(&ps);
    if (ps->nhits != nphits_ || (ps->hits && (!phits_ || memcmp(ps->hits, phits_, sizeof *phits_)))) {
        free(phits_);
        nphits_ = ps->nhits;
        phits_ = xmalloc(sizeof *phits_ * (nphits_ + 1));
        if (nphits_) memcpy(phits_, ps->hits, sizeof *phits_ * nphits_);
    }
    pod_status_unlock();
    RadioStatus *rs;
    radio_status_lock(&rs);
    if (rs->nhits != nrhits_ || (rs->hits && (!rhits_ || memcmp(rs->hits, rhits_, sizeof *rhits_)))) {
        free(rhits_);
        nrhits_ = rs->nhits;
        rhits_ = xmalloc(sizeof *rhits_ * (nrhits_ + 1));
        if (nrhits_) memcpy(rhits_, rs->hits, sizeof *rhits_ * nrhits_);
    }
    radio_status_unlock();
}

static double draw_find_field(cairo_t *cr, const char *back, const char *hint)
{
    draw_back(cr, back);
    double fy = 140;
    Style field = { F_INTER, 56, 0, 0 };
    gray(cr, 0);
    ic_search(cr, (Icon){ PADX + 26, fy + 62, 52 });
    double tx = PADX + 76;
    kb_field(cr, &field, tx, fy + 82, CW - 76 - 110, find_kb_, 0, hint);
    cairo_rectangle(cr, PADX, fy + 116, CW, 3);
    cairo_fill(cr);
    hit(PADX, fy, CW - 100, 120, A_FIND_FIELD, 0, 0);
    if (find_text_[0]) {
        ic_close(cr, (Icon){ W - PADX - 28, fy + 62, 48 });
        hit(W - PADX - 100, fy, 112, 120, A_FIND_CLEAR, 0, 1);
    }
    return fy + 150;
}

static void find_message(cairo_t *cr, double y, const char *msg)
{
    gray(cr, 0x55);
    text_wrap(cr, &T_BODY, PADX, y + 60, CW, 52, 3, LEFT, msg);
}

#define FIND_ROW 124

static void draw_pod_find(cairo_t *cr)
{
    hits_pull();
    feeds_reload();
    double top = draw_find_field(cr, "Podcasts", "Search podcasts") + 10;
    PodStatus *ps;
    pod_status_lock(&ps);
    int busy = ps->busy && (ps->kind == PJ_SEARCH || ps->kind == PJ_TOP), subscribing = ps->busy && ps->kind == PJ_SUBSCRIBE;
    char err[200], what[200];
    snprintf(err, sizeof err, "%s", ps->kind == PJ_SEARCH || ps->kind == PJ_TOP ? ps->err : "");
    snprintf(what, sizeof what, "%s", ps->what);
    pod_status_unlock();
    if (!find_text_[0] && !find_kb_) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, top + 26, LEFT, CW, "POPULAR NOW");
        top += 50;
    }
    double bottom = find_kb_ ? SR_KB_TOP - 24 : PAGER_Y;
    int per = MAX(1, (int)((bottom - top) / FIND_ROW));
    int pages = pages_for(nphits_, per), page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    if (busy && !nphits_) find_message(cr, top, "Searching\xe2\x80\xa6");
    else if (err[0] && !nphits_) find_message(cr, top, err);
    else if (!nphits_) find_message(cr, top, "Nothing found");
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= nphits_) break;
        PodHit *h = &phits_[i];
        double y = top + k * FIND_ROW;
        int have = 0;
        for (int j = 0; j < nfeeds_ && !have; j++) have = !strcmp(feeds_[j].url, h->url);
        int mine = subscribing && !strcmp(what, h->title);
        const char *label = have ? "Subscribed" : mine ? "Adding\xe2\x80\xa6" : "Subscribe";
        double pw = text_w(&T_BTN, label) + 56;
        char sub[300];
        snprintf(sub, sizeof sub, "%s%s%s", h->author, h->genre[0] ? " \xc2\xb7 " : "", h->genre);
        gray(cr, 0);
        row_glyph(cr, ic_podcast, y, FIND_ROW);
        text(cr, &T_ROW_B, PADX + ROW_IN, y + 52, LEFT, CW - ROW_IN - pw - 24, h->title);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 94, LEFT, CW - ROW_IN - pw - 24, sub);
        draw_small_pill(cr, W - PADX, y + (FIND_ROW - 76) / 2.0, label, have, have || mine ? A_NONE : A_POD_SUB, i);
        if (have) {   /* subscribed: the row opens the show */
            char key[12];
            snprintf(key, sizeof key, "%08x", fnv1a(h->url));
            hit(PADX, y, CW - pw - 24, FIND_ROW, A_POD_OPEN_HIT, i, 1);
        }
        row_divider(cr, y + FIND_ROW);
    }
    if (find_kb_) { gray(cr, 0); draw_keys(cr); }
    else { draw_pager(cr, page, pages); draw_mini(cr); }
}

static void draw_rad_find(cairo_t *cr)
{
    hits_pull();
    stations_reload();
    double top = draw_find_field(cr, "Radio", "Search stations") + 10;
    RadioStatus *rs;
    radio_status_lock(&rs);
    int busy = rs->busy;
    char err[200];
    snprintf(err, sizeof err, "%s", rs->err);
    radio_status_unlock();
    if (!find_kb_) {   /* kinds of music, as chips */
        double x = PADX, y = top;
        for (int i = 0; i < (int)ARRAY_LEN(rchips_); i++) {
            double w = text_w(&T_BTN, rchips_[i]) + 56;
            if (x + w > W - PADX) { x = PADX; y += 92; }
            gray(cr, 0);
            pill(cr, x, y, w, 76, rchip_ == i);
            gray(cr, rchip_ == i ? 0xff : 0);
            text(cr, &T_BTN, x + w / 2, y + 49, CENTER, 0, rchips_[i]);
            hit(x, y - 8, w, 92, A_RAD_CHIP, i, 1);
            x += w + 16;
        }
        top = y + 110;
    }
    double bottom = find_kb_ ? SR_KB_TOP - 24 : PAGER_Y;
    int per = MAX(1, (int)((bottom - top) / FIND_ROW));
    int pages = pages_for(nrhits_, per), page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    if (busy && !nrhits_) find_message(cr, top, "Searching\xe2\x80\xa6");
    else if (err[0] && !nrhits_) find_message(cr, top, err);
    else if (!nrhits_ && !find_kb_) find_message(cr, top, "No stations found");
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= nrhits_) break;
        Station *s = &rhits_[i];
        double y = top + k * FIND_ROW;
        int saved = !radio_find(s->url, NULL), on = !strcmp(S.path, s->url);
        const char *label = saved ? "Saved" : "Save";
        double pw = text_w(&T_BTN, label) + 56;
        char sub[300];
        radio_describe(s, sub, sizeof sub);
        gray(cr, 0);
        row_glyph(cr, ic_radio, y, FIND_ROW);
        text(cr, on ? &T_ROW_ON : &T_ROW_B, PADX + ROW_IN, y + 52, LEFT, CW - ROW_IN - pw - 24, s->name);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 94, LEFT, CW - ROW_IN - pw - 24, sub);
        draw_small_pill(cr, W - PADX, y + (FIND_ROW - 76) / 2.0, label, saved, A_RAD_SAVE, i);
        hit(PADX, y, CW - pw - 24, FIND_ROW, A_RAD_HIT, i, 1);
        row_divider(cr, y + FIND_ROW);
    }
    if (find_kb_) { gray(cr, 0); draw_keys(cr); }
    else { draw_pager(cr, page, pages); draw_mini(cr); }
}

/* ===================================================================== */
/* Stations                                                                */
/* ===================================================================== */

static void *logo_thread(void *arg)
{
    Station *s = arg;
    radio_fetch_logo(s);
    free(s);
    return NULL;
}

static void save_station(const Station *s)
{
    if (radio_save(s)) { toast("Couldn't save it. Is the Kindle full?"); return; }
    toast("Saved %s", s->name);
    Station *copy = xmalloc(sizeof *copy);
    *copy = *s;
    pthread_t t;
    if (pthread_create(&t, NULL, logo_thread, copy)) free(copy);
    else pthread_detach(t);
}

/* Plays stations: all of yours (so next and previous change station), or
 * one from a search. */
static void play_stations(const Station *s, int n, int start)
{
    FILE *q = fopen(QUEUE_FILE, "w");
    if (!q) return;
    for (int i = 0; i < n; i++) fprintf(q, "%s\n", s[i].url);
    fclose(q);
    snprintf(played_name_, sizeof played_name_, "%s", s[start].name);
    snprintf(played_url_, sizeof played_url_, "%s", s[start].url);
    snprintf(played_logo_, sizeof played_logo_, "%s", s[start].logo);
    ipcf("LOAD %d 0 %s", start, QUEUE_FILE);
    snprintf(ctx_kind, sizeof ctx_kind, "RADIO");
    snprintf(ctx_name, sizeof ctx_name, "%s", n > 1 ? "Your stations" : s[start].name);
    save_context();
    status_refresh();
    push(V_NOW, 0);
}

/* ===================================================================== */
/* Taps                                                                    */
/* ===================================================================== */

static char sheet_pod_[48], sheet_url_[600];

static enum Present listen_act(Hit *h, int x)
{
    switch (h->act) {
    case A_POD_FIND: open_pod_find(); return P_NAV;
    case A_RAD_FIND: open_rad_find(); return P_NAV;
    case A_POD_OPEN:
        feeds_reload();
        if (h->arg >= 0 && h->arg < nfeeds_) open_show(feeds_[h->arg].key);
        return P_NAV;
    case A_POD_OPEN_HIT: {
        if (h->arg < 0 || h->arg >= nphits_) return -1;
        feeds_reload();
        for (int j = 0; j < nfeeds_; j++) if (!strcmp(feeds_[j].url, phits_[h->arg].url)) { open_show(feeds_[j].key); return P_NAV; }
        return -1;
    }
    case A_POD_SUB:
        if (h->arg < 0 || h->arg >= nphits_) return -1;
        pod_job_subscribe(phits_[h->arg].url, phits_[h->arg].title);
        return P_UPDATE;
    case A_POD_EP: play_episode(h->arg); return P_NAV;
    case A_POD_DL: {
        if (h->arg < 0 || h->arg >= neps_) return -1;
        char p[48];
        pod_path(ep_key_, eps_[h->arg].id, p, sizeof p);
        pod_job_download(p);
        toast("Downloading %s", eps_[h->arg].title);
        return P_UPDATE;
    }
    case A_POD_REFRESH: pod_job_refresh(1); return P_UPDATE;
    case A_POD_MORE: {
        PodFeed f;
        if (pod_feed(show_key_, &f)) return -1;
        sheet_close();
        sheet_open(SH_ITEM, f.title, f.author);
        sheet_item("Mark every episode played", SA_POD_ALLPLAYED, 0, 0);
        sheet_item("Unsubscribe", SA_POD_UNSUB, 0, 0);
        return P_UPDATE;
    }
    case A_RAD_PLAY:
        stations_reload();
        if (h->arg >= 0 && h->arg < nstations_) play_stations(stations_, nstations_, h->arg);
        return P_NAV;
    case A_RAD_HIT:
        if (h->arg < 0 || h->arg >= nrhits_) return -1;
        play_stations(&rhits_[h->arg], 1, 0);
        return P_NAV;
    case A_RAD_SAVE: {
        if (h->arg < 0 || h->arg >= nrhits_) return -1;
        Station *s = &rhits_[h->arg];
        if (!radio_find(s->url, NULL)) { radio_remove(s->url); toast("Removed %s", s->name); }
        else save_station(s);
        return P_UPDATE;
    }
    case A_RAD_CHIP:
        rchip_ = h->arg;
        find_text_[0] = 0;
        radio_search(h->arg == 0 ? RQ_RADIO_POPULAR : RQ_RADIO_TAG, h->arg == 0 ? "" : rchips_[h->arg]);
        TOP.page = 0;
        return P_UPDATE;
    case A_FIND_FIELD: kb_alt_[0] = 0; kb_caret_to(x); if (find_kb_) return P_FAST; find_kb_ = 1; return P_NAV;
    case A_FIND_CLEAR: find_text_[0] = 0; find_kb_ = 1; return P_NAV;
    case A_SKIP_BACK: case A_SKIP_FWD: {
        if (S.dur <= 0) return -1;
        double t = h->act == A_SKIP_BACK ? MAX(0, S.pos - cfg.pod_skip_back) : MIN(S.dur - 2, S.pos + cfg.pod_skip_fwd);
        ipcf("SEEK %.1f", t);
        S.pos = seek_hold_pos_ = t;
        seek_hold_until_ = now_ms() + 10000;
        snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", S.path);
        return P_FAST;
    }
    case A_LIVE_FAV: {
        char name[160];
        station_name(S.path, name, sizeof name);
        if (now_station_saved()) { radio_remove(S.path); toast("Removed %s", name); }
        else {
            Station s = { 0 };
            snprintf(s.url, sizeof s.url, "%s", S.path);
            snprintf(s.name, sizeof s.name, "%s", name);
            for (int i = 0; i < nrhits_; i++) if (!strcmp(rhits_[i].url, S.path)) s = rhits_[i];
            if (!s.logo[0] && !strcmp(S.path, played_url_)) snprintf(s.logo, sizeof s.logo, "%s", played_logo_);
            save_station(&s);
        }
        return P_UPDATE;
    }
    }
    return -1;
}

/* Long presses: an episode, a show, a station. 1 when a menu opened. */
static enum Present open_playing_from(void);

static int listen_long_press(const Hit *h)
{
    if (h->act == A_NOW_MENU && pod_is_path(S.path)) {   /* the episode playing */
        PodFeed f;
        PodEp e;
        char p[400];
        if (pod_lookup(S.path, &f, &e)) return 0;
        snprintf(sheet_pod_, sizeof sheet_pod_, "%s", S.path);
        sheet_open(SH_ITEM, e.title, f.title);
        sheet_item("Go to show", SA_POD_SHOW, 0, 0);
        if (!pod_downloaded(sheet_pod_, p, sizeof p)) sheet_item("Download", SA_POD_GET, 0, 0);
        sheet_item(pod_played(sheet_pod_) ? "Mark as not played" : "Mark as played", SA_POD_PLAYED, 0, 0);
        return 1;
    }
    if (h->act == A_POD_EP && h->arg >= 0 && h->arg < neps_) {
        PodEp *e = &eps_[h->arg];
        pod_path(ep_key_, e->id, sheet_pod_, sizeof sheet_pod_);
        sheet_open(SH_ITEM, e->title, "Episode");
        sheet_item("Play next", SA_POD_NEXT, 0, 0);
        sheet_item("Add to queue", SA_POD_QUEUE, 0, 0);
        if (ep_downloaded(ep_key_, e)) sheet_item("Remove download", SA_POD_RMDL, 0, 0);
        else sheet_item("Download", SA_POD_GET, 0, 0);
        sheet_item(pod_played(sheet_pod_) ? "Mark as not played" : "Mark as played", SA_POD_PLAYED, 0, 0);
        return 1;
    }
    if (h->act == A_POD_OPEN && h->arg >= 0 && h->arg < nfeeds_) {
        snprintf(show_key_, sizeof show_key_, "%s", feeds_[h->arg].key);
        sheet_open(SH_ITEM, feeds_[h->arg].title, feeds_[h->arg].author);
        sheet_item("Mark every episode played", SA_POD_ALLPLAYED, 0, 0);
        sheet_item("Unsubscribe", SA_POD_UNSUB, 0, 0);
        return 1;
    }
    if (h->act == A_RAD_PLAY && h->arg >= 0 && h->arg < nstations_) {
        snprintf(sheet_url_, sizeof sheet_url_, "%s", stations_[h->arg].url);
        sheet_open(SH_ITEM, stations_[h->arg].name, "Station");
        sheet_item("Remove from your stations", SA_RAD_REMOVE, 0, 0);
        return 1;
    }
    return 0;
}

static enum Present listen_sheet_act(int act)
{
    switch (act) {
    case SA_POD_NEXT: case SA_POD_QUEUE: {
        char p[1][48];
        snprintf(p[0], sizeof p[0], "%s", sheet_pod_);
        queue_paths(act == SA_POD_NEXT ? "PLAYNEXT" : "ADD", p, 1);
        toast(act == SA_POD_NEXT ? "Plays next" : "Added to the queue");
        break;
    }
    case SA_POD_SHOW: sheet_close(); return open_playing_from();
    case SA_POD_GET: pod_job_download(sheet_pod_); toast("Downloading"); break;
    case SA_POD_RMDL:
        if (!strcmp(S.path, sheet_pod_)) { toast("That episode is playing"); break; }
        pod_remove_download(sheet_pod_);
        toast("Download removed");
        break;
    case SA_POD_PLAYED: pod_set_played(sheet_pod_, !pod_played(sheet_pod_)); break;
    case SA_POD_ALLPLAYED: {
        PodEp *e;
        int n = pod_episodes(show_key_, &e);
        for (int i = 0; i < n; i++) {
            char p[48];
            pod_path(show_key_, e[i].id, p, sizeof p);
            pod_set_played(p, 1);
        }
        free(e);
        toast("All marked played");
        break;
    }
    case SA_POD_UNSUB: {
        PodFeed f;
        char title[200] = "it";
        if (!pod_feed(show_key_, &f)) snprintf(title, sizeof title, "%s", f.title);
        pod_unsubscribe(show_key_);
        feeds_sig_ = -1;
        sheet_close();
        if (TOP.v == V_PODCAST) pop();
        toast("Unsubscribed from %s", title);
        return P_NAV;
    }
    case SA_RAD_REMOVE: radio_remove(sheet_url_); toast("Removed"); break;
    default: return -1;
    }
    sheet_close();
    return P_UPDATE;
}

/* ===================================================================== */
/* Background news: searches, subscribing, downloads, the phone page       */
/* ===================================================================== */

static int pod_gen_seen_ = -1, dl_gen_seen_ = -1, rad_gen_seen_ = -1;

static int listen_poll(void)
{
    int redraw = 0;
    PodStatus *ps;
    pod_status_lock(&ps);
    int gen = ps->gen, kind = ps->kind, ok = ps->ok, nnew = ps->nnew, dlg = ps->dl_gen;
    char err[200], what[200], dlerr[200];
    snprintf(err, sizeof err, "%s", ps->err);
    snprintf(what, sizeof what, "%s", ps->what);
    snprintf(dlerr, sizeof dlerr, "%s", ps->dl_err);
    pod_status_unlock();
    if (pod_gen_seen_ < 0) pod_gen_seen_ = gen, dl_gen_seen_ = dlg;
    if (gen != pod_gen_seen_) {
        pod_gen_seen_ = gen;
        feeds_sig_ = eps_sig_ = -1;
        if (kind == PJ_SUBSCRIBE) {
            if (ok) toast("Subscribed to %s", what);
            else toast("%s", err[0] ? err : "Couldn't subscribe");
        } else if (kind == PJ_REFRESH && (TOP.v == V_PODCAST || (TOP.v == V_LIBRARY && tab_ == TAB_PODCASTS))) {
            if (err[0] && !nnew) toast("%s", err);
            else if (nnew) toast("%d new episode%s", nnew, nnew == 1 ? "" : "s");
        }
        redraw = 1;
    }
    if (dlg != dl_gen_seen_) {
        dl_gen_seen_ = dlg;
        if (dlerr[0]) toast("Download failed: %s", dlerr);
        redraw = 1;
    }
    RadioStatus *rs;
    radio_status_lock(&rs);
    int rg = rs->gen;
    radio_status_unlock();
    if (rg != rad_gen_seen_) { rad_gen_seen_ = rg; redraw = 1; }
    if (phone_take_changed()) { feeds_sig_ = stations_sig_ = eps_sig_ = -1; redraw = 1; }
    return redraw;
}

/* Something under way that the screen shows progress for. */
static int listen_busy(void)
{
    PodStatus *ps;
    pod_status_lock(&ps);
    int b = ps->busy || ps->dl_queued;
    pod_status_unlock();
    RadioStatus *rs;
    radio_status_lock(&rs);
    b |= rs->busy;
    radio_status_unlock();
    return b && (TOP.v == V_PODCAST || TOP.v == V_POD_FIND || TOP.v == V_RAD_FIND ||
                 (TOP.v == V_LIBRARY && (tab_ == TAB_PODCASTS || tab_ == TAB_RADIO)));
}

static uint32_t listen_sig(void)
{
    if (TOP.v != V_PODCAST && TOP.v != V_POD_FIND && TOP.v != V_RAD_FIND &&
        !(TOP.v == V_LIBRARY && (tab_ == TAB_PODCASTS || tab_ == TAB_RADIO)))
        return 0;
    PodStatus *ps;
    pod_status_lock(&ps);
    char k[200];
    snprintf(k, sizeof k, "%d|%d|%d|%d|%d|%d|%s", ps->busy, ps->gen, ps->dl_queued, ps->dl_pct / 10, ps->dl_gen, ps->nhits, ps->dl_path);
    pod_status_unlock();
    RadioStatus *rs;
    radio_status_lock(&rs);
    uint32_t h = fnv1a(k) ^ (uint32_t)(rs->busy * 7 + rs->gen * 131);
    radio_status_unlock();
    return h ^ (uint32_t)(file_sig(POD_DIR "/feeds.tsv") + file_sig(RADIO_DIR "/stations.tsv") * 3 +
                          file_sig(POD_DIR "/played.txt") * 5);
}

/* Opening the Podcasts tab looks for new episodes now and then. */
static void podcasts_shown(void)
{
    feeds_reload();
    long oldest = 0;
    for (int i = 0; i < nfeeds_; i++) if (!oldest || feeds_[i].checked < oldest) oldest = feeds_[i].checked;
    if (nfeeds_ && time(NULL) - oldest > 3 * 3600) pod_job_refresh(0);
}
