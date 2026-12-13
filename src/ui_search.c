/* Search, on the Kindle and through a Sleeve Helper, and the queue screen.
 * Included by ui.c. */
/* ===================================================================== */
/* Search                                                                  */
/* ===================================================================== */

static int artist_of_album(int a);
enum { SR_ARTIST, SR_ALBUM, SR_SONG, SR_NET };
typedef struct { int type, idx, score; } SResult;
/* Internet search, through a Sleeve Helper: asked for with a tap, not per key */
static int net_have_ = -1;              /* a helper is set up; -1 not looked yet */
static char net_q_[80];                 /* the words the results below are for */
static int *net_tracks_, nnet_;         /* what it found, as library tracks */
static int net_seen_gen_;               /* online_status gen already handled */
static int net_radio_wanted_;           /* a radio asked for: play it when it comes */
static int srch_kb = 1;                 /* keyboard showing */
static SResult *sres_;
static int nsres_;
static int *srch_songs_, nsrch_songs_;  /* the song results, in order, to play from */
static char **fold_track_, **fold_album_, **fold_artist_;   /* folded names, built on first search */
static int fold_gen_ = -1;

static char *fold_dup(const char *s)
{
    char b[1024];
    str_fold(s, b, sizeof b);
    return xstrdup(b);
}

static void fold_build(void)
{
    if (fold_gen_ == lib_gen_ && fold_track_) return;   /* a reloaded lib may reuse the old address */
    if (fold_track_) {
        for (int i = 0; fold_track_[i]; i++) free(fold_track_[i]);
        for (int i = 0; fold_album_[i]; i++) free(fold_album_[i]);
        for (int i = 0; fold_artist_[i]; i++) free(fold_artist_[i]);
        free(fold_track_); free(fold_album_); free(fold_artist_);
    }
    fold_track_ = xcalloc(lib->ntracks + 1, sizeof(char *));
    for (int i = 0; i < lib->ntracks; i++) fold_track_[i] = fold_dup(track_title(&lib->tracks[i]));
    fold_album_ = xcalloc(lib->nalbums + 1, sizeof(char *));
    for (int i = 0; i < lib->nalbums; i++) fold_album_[i] = fold_dup(lib->albums[i].title);
    fold_artist_ = xcalloc(lib->nartists + 1, sizeof(char *));
    for (int i = 0; i < lib->nartists; i++) fold_artist_[i] = fold_dup(lib->artists[i].name);
    fold_gen_ = lib_gen_;
}

/* How well one query word fits a name: 3 at the very start, 2 at the start
 * of a word, 1 anywhere, 0 not at all. */
static int word_score(const char *hay, const char *w, size_t wl)
{
    int best = 0;
    for (const char *p = hay; (p = strstr(p, w)) != NULL; p++) {
        (void)wl;
        int sc = p == hay ? 3 : !isalnum((unsigned char)p[-1]) ? 2 : 1;
        if (sc > best) best = sc;
        if (best == 3) break;
    }
    return best;
}

/* Every word must match one of the names; the score adds up how well. */
static int match(const char *q, const char *a, const char *b, const char *c)
{
    char w[80];
    int total = 0;
    const char *p = q;
    while (*p) {
        while (*p == ' ') p++;
        size_t n = 0;
        while (p[n] && p[n] != ' ' && n + 1 < sizeof w) { w[n] = p[n]; n++; }
        if (!n) break;
        w[n] = 0;
        p += n;
        int sa = word_score(a, w, n) * 2;   /* the item's own name counts double */
        int sb = b ? word_score(b, w, n) : 0, sc = c ? word_score(c, w, n) : 0;
        int s = sa > sb ? sa : sb;
        if (sc > s) s = sc;
        if (!s) return 0;
        total += s;
    }
    return total;
}

static int sres_cmp(const void *x, const void *y)
{
    const SResult *a = x, *b = y;
    if (a->score != b->score) return b->score - a->score;
    return a->idx - b->idx;
}

static void search_net_append(void)
{
    if (net_have_ < 0) net_have_ = !online_helper(NULL);
    if (!net_have_ || !srch_text[0]) return;
    int same = !strcmp(net_q_, srch_text);
    int extra = (same ? nnet_ : 0) + 1;
    sres_ = xrealloc(sres_, sizeof *sres_ * (nsres_ + extra + 1));
    srch_songs_ = xrealloc(srch_songs_, sizeof(int) * (nsrch_songs_ + extra + 1));
    for (int i = 0; same && i < nnet_; i++) {
        int dup = 0;
        for (int k = 0; k < nsrch_songs_ && !dup; k++) dup = srch_songs_[k] == net_tracks_[i];
        if (dup) continue;
        srch_songs_[nsrch_songs_++] = net_tracks_[i];
        sres_[nsres_++] = (SResult){ SR_SONG, net_tracks_[i], -1 };   /* score -1: from the internet */
    }
    if (!same || !nnet_) sres_[nsres_++] = (SResult){ SR_NET, 0, 0 };
}

static void search_run(void)
{
    free(sres_); sres_ = NULL; nsres_ = 0;
    free(srch_songs_); srch_songs_ = NULL; nsrch_songs_ = 0;
    char q[256];
    str_fold(srch_text, q, sizeof q);
    if (!q[0] || !strcmp(q, " ")) return;
    fold_build();
    SResult *ar = xcalloc(lib->nartists + 1, sizeof *ar), *al = xcalloc(lib->nalbums + 1, sizeof *al),
            *so = xcalloc(lib->ntracks + 1, sizeof *so);
    int nar = 0, nal = 0, nso = 0;
    for (int i = 0; i < lib->nartists; i++) {
        int sc = match(q, fold_artist_[i], NULL, NULL);
        if (sc) ar[nar++] = (SResult){ SR_ARTIST, i, sc };
    }
    for (int i = 0; i < lib->nalbums; i++) {
        int a = artist_of_album(i);
        int sc = match(q, fold_album_[i], a >= 0 ? fold_artist_[a] : NULL, NULL);
        if (sc) al[nal++] = (SResult){ SR_ALBUM, i, sc };
    }
    for (int k = 0; k < lib->nsongs; k++) {
        int i = lib->songs[k];   /* A-Z order breaks ties */
        Track *t = &lib->tracks[i];
        int a = artist_of_album(t->alb);
        int sc = match(q, fold_track_[i], fold_album_[t->alb], a >= 0 ? fold_artist_[a] : NULL);
        if (sc) so[nso++] = (SResult){ SR_SONG, k, sc };
    }
    qsort(ar, nar, sizeof *ar, sres_cmp);
    qsort(al, nal, sizeof *al, sres_cmp);
    qsort(so, nso, sizeof *so, sres_cmp);
    /* a few artists and albums first, then the songs */
    int nar_show = nar < 3 ? nar : 3, nal_show = nal < 4 ? nal : 4;
    sres_ = xcalloc(nar_show + nal_show + nso + 1, sizeof *sres_);
    for (int i = 0; i < nar_show; i++) sres_[nsres_++] = ar[i];
    for (int i = 0; i < nal_show; i++) sres_[nsres_++] = al[i];
    srch_songs_ = xcalloc(nso + 1, sizeof(int));
    for (int i = 0; i < nso; i++) {
        so[i].idx = lib->songs[so[i].idx];
        srch_songs_[nsrch_songs_++] = so[i].idx;
        sres_[nsres_++] = so[i];
    }
    free(ar); free(al); free(so);
    search_net_append();
}

#define SR_TOP 300
#define SR_ROW 112

static void draw_search(cairo_t *cr)
{
    draw_back(cr, "Library");
    /* the field */
    double fy = 140;
    Style field = { F_INTER, 56, 0, 0 };
    gray(cr, 0);
    ic_search(cr, (Icon){ PADX + 26, fy + 62, 52 });
    double tx = PADX + 76;
    kb_field(cr, &field, tx, fy + 82, CW - 76 - 110, srch_kb, 0, "Songs, albums, artists");
    cairo_rectangle(cr, PADX, fy + 116, CW, 3);
    cairo_fill(cr);
    hit(PADX, fy, CW - 100, 120, A_SEARCH_FIELD, 0, 0);
    if (srch_text[0]) {
        ic_close(cr, (Icon){ W - PADX - 28, fy + 62, 48 });
        hit(W - PADX - 100, fy, 112, 120, A_SEARCH_CLEAR, 0, 1);
    }

    double bottom = srch_kb ? SR_KB_TOP - 24 : PAGER_Y;
    int per = (int)((bottom - SR_TOP) / SR_ROW);
    if (per < 1) per = 1;
    int pages = pages_for(nsres_, per);
    int page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    if (srch_kb) page = TOP.page = 0;

    if (srch_text[0] && (!nsres_ || (nsres_ == 1 && sres_[0].type == SR_NET))) {
        char msg[160];
        snprintf(msg, sizeof msg, "Nothing matches \xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, SR_TOP + 70 + (nsres_ ? SR_ROW + 20 : 0), LEFT, CW, msg);
    }
    int playing = cur_track();
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= nsres_) break;
        SResult *r = &sres_[i];
        double y = SR_TOP + k * SR_ROW;
        char sub[600], dur[32] = "";
        const char *title;
        int act, arg = r->idx, chevron = 1, on = 0;
        if (r->type == SR_ARTIST) {
            Artist *ar = &lib->artists[r->idx];
            title = ar->name;
            snprintf(sub, sizeof sub, "Artist \xc2\xb7 %d song%s", ar->ntracks, ar->ntracks == 1 ? "" : "s");
            act = A_OPEN_ARTIST;
        } else if (r->type == SR_ALBUM) {
            Album *al = &lib->albums[r->idx];
            title = al->title;
            snprintf(sub, sizeof sub, "Album \xc2\xb7 %s", al->artist);
            act = A_OPEN_ALBUM;
        } else if (r->type == SR_NET) {
            OnlineStatus os;
            online_status(&os);
            int busy = os.busy && os.kind == ON_SEARCH;
            static char nt[200];
            if (busy) snprintf(nt, sizeof nt, "Searching online\xe2\x80\xa6");
            else snprintf(nt, sizeof nt, "Search online for \xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
            title = nt;
            if (busy) snprintf(sub, sizeof sub, "YouTube Music");
            else if (!wifi_ok_) snprintf(sub, sizeof sub, "Wi-Fi is off");
            else if (!strcmp(net_q_, srch_text) && os.kind == ON_SEARCH && os.err[0]) snprintf(sub, sizeof sub, "%s", os.err);
            else if (!strcmp(net_q_, srch_text) && os.kind == ON_SEARCH && os.ok) snprintf(sub, sizeof sub, "Nothing found");
            else snprintf(sub, sizeof sub, "YouTube Music");
            act = busy ? A_NONE : A_NET_SEARCH;
        } else {
            Track *t = &lib->tracks[r->idx];
            title = track_title(t);
            if (r->score < 0) snprintf(sub, sizeof sub, "From the internet \xc2\xb7 %s", track_artist(t));
            else snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
            fmt_duration(dur, sizeof dur, t->dur);
            act = A_PLAY_SEARCH;
            arg = 0;   /* index among the songs */
            for (int k = 0; k < i; k++) arg += sres_[k].type == SR_SONG;
            chevron = 0;
            on = r->idx == playing;
        }
        double rw = chevron ? 80 : text_w(&T_TIME, dur) + 90;
        gray(cr, 0);
        row_glyph(cr, r->type == SR_ARTIST ? ic_person : r->type == SR_ALBUM ? ic_disc : r->type == SR_NET ? ic_globe : ic_note, y, SR_ROW);
        text(cr, r->type == SR_SONG ? (on ? &T_ROW_ON : &T_ROW) : &T_ROW_B, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - rw, title);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - rw, sub);
        if (chevron) { gray(cr, 0x88); ic_chevron_right(cr, (Icon){ W - PADX - 22, y + SR_ROW / 2.0, 44 }); }
        else {
            gray(cr, 0x44);
            text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
            if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - text_w(&T_TIME, dur) - 40, y + 56, 34 }); }
        }
        hit(PADX, y, CW, SR_ROW, act, arg, 1);
        row_divider(cr, y + SR_ROW);
    }
    if (srch_kb) {
        gray(cr, 0);
        draw_keys(cr);
    } else {
        draw_pager(cr, page, pages);
        draw_mini(cr);
    }
}

/* An internet search or a radio came back: its songs are in the library
 * after a reload, which keeps you on the screen you were on. */
static int online_busy(void) { OnlineStatus os; online_status(&os); return os.busy; }

static int online_poll(void)
{
    OnlineStatus os;
    online_status(&os);
    if (os.busy || os.gen == net_seen_gen_) return 0;
    net_seen_gen_ = os.gen;
    if (!os.ok) {
        if (os.kind == ON_RADIO && net_radio_wanted_) toast("No radio: %s", os.err);
        net_radio_wanted_ = 0;
        return 1;
    }
    char (*paths)[300] = xcalloc(os.n + 1, 300);
    int n = online_results(paths, os.n);
    int v = TOP.v, t = tab_, pg = TOP.page, kb = srch_kb;
    reload_library();
    tab_ = t;
    free(net_tracks_);
    net_tracks_ = xcalloc(n + 1, sizeof(int));
    nnet_ = 0;
    for (int i = 0; i < n; i++) {
        int k = library_find(lib, paths[i]);
        if (k >= 0) net_tracks_[nnet_++] = k;
    }
    free(paths);
    if (os.kind == ON_RADIO) net_q_[0] = 0;   /* these songs answer no search */
    if (os.kind == ON_RADIO && net_radio_wanted_) {
        net_radio_wanted_ = 0;
        if (!nnet_) { toast("No songs found"); return 1; }
        play_list(net_tracks_, nnet_, 0, 0, "RADIO", os.what);
        push(V_NOW, 0);
        return 1;
    }
    if (v == V_SEARCH) {
        push(V_SEARCH, 0);
        srch_kb = kb;
        search_run();
        TOP.page = pg;
    } else if (v == V_NOW) push(V_NOW, 0);
    return 1;
}

#define Q_TOP 340
#define Q_PER ((PAGER_Y - 12 - Q_TOP) / TRACK_ROW)

static void draw_queue(cairo_t *cr)
{
    Frame *f = &TOP;
    if (order_qv != S.qv) load_order();
    draw_back(cr, "Now playing");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 152 + 80, LEFT, CW, "Up next");
    char sub[96];
    snprintf(sub, sizeof sub, "%s %d of %d%s%s", now_kind() == NK_POD ? "Episode" : now_kind() == NK_RADIO ? "Station" : "Track", S.cur + 1, norder_, S.shuf ? " \xc2\xb7 Shuffle" : "",
             S.rep == 1 ? " \xc2\xb7 Repeat" : S.rep == 2 ? " \xc2\xb7 Repeat one" : "");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 152 + 80 + 56, LEFT, CW, sub);
    gray(cr, 0);
    cairo_rectangle(cr, PADX, Q_TOP, CW, 2);
    cairo_fill(cr);
    int pages = pages_for(norder_, Q_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    for (int k = 0; k < Q_PER; k++) {
        int i = f->page * Q_PER + k;
        if (i >= norder_) break;
        double ry = Q_TOP + 2 + k * TRACK_ROW;
        int on = i == S.cur;
        if (on) { gray(cr, 0xee); cairo_rectangle(cr, PADX - 24, ry, CW + 48, TRACK_ROW - 2); cairo_fill(cr); }
        Track *t = order_[i] >= 0 ? &lib->tracks[order_[i]] : NULL;
        char num[16], dur[32] = "", ititle[300] = "Missing file", isub[400] = "";
        double idur = 0;
        if (!t && order_path_) item_text(order_path_[i], ititle, sizeof ititle, isub, sizeof isub, &idur);
        snprintf(num, sizeof num, "%d", i + 1);
        if (t || idur > 0) fmt_duration(dur, sizeof dur, t ? t->dur : idur);
        double dw = text_w(&T_TIME, dur);
        if (on) { gray(cr, 0); ic_bars(cr, (Icon){ PADX + 20, ry + TRACK_ROW / 2.0, 40 }); }
        else { gray(cr, i < S.cur ? 0x88 : 0x55); text(cr, &T_NUM, PADX, ry + 66, LEFT, 0, num); }
        gray(cr, i < S.cur ? 0x88 : 0);
        text(cr, on ? &T_ROW_ON : &T_ROW, PADX + 84, ry + 50, LEFT, CW - 84 - dw - 32, t ? track_title(t) : ititle);
        gray(cr, i < S.cur ? 0x88 : 0x55);
        text(cr, &T_ROW_SUB, PADX + 84, ry + 88, LEFT, CW - 84 - dw - 32, t ? track_artist(t) : isub);
        gray(cr, 0x44);
        text(cr, &T_TIME, W - PADX, ry + 66, RIGHT, 0, dur);
        row_divider(cr, ry + TRACK_ROW);
        hit(PADX - 24, ry, CW + 48, TRACK_ROW - 2, A_JUMP, i, 1);
    }
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}
