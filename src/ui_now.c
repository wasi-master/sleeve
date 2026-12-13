/* Now Playing, lyrics and playback speed. Included by ui.c. */
/* ===================================================================== */
/* Now playing                                                             */
/* ===================================================================== */

#define ART_Y 180
/* Laid out for the full 1696-pixel screen. A shorter page (the status bar
 * is on) shrinks the cover and lifts everything under it by the difference. */
#define NP_DH (H < 1696 ? 1696 - H : 0)
#define ART_S (780 - NP_DH)
#define SCRUB_Y (1176 - NP_DH)

static cairo_surface_t *vinyl_;

static cairo_surface_t *vinyl(void)
{
    if (vinyl_) return vinyl_;
    int d = 760;
    double r = d / 2.0;
    vinyl_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, d, d);
    cairo_t *cr = cairo_create(vinyl_);
    for (double rr = r; rr > r * 0.16; rr -= 3) {
        gray(cr, ((int)((r - rr) / 3) % 2) ? 0x33 : 0x11);
        cairo_arc(cr, r, r, rr, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    gray(cr, 0); cairo_arc(cr, r, r, r * 0.16, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, r, r, r * 0.15, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0); cairo_arc(cr, r, r, 7, 0, 2 * M_PI); cairo_fill(cr);
    cairo_destroy(cr);
    return vinyl_;
}

/* ===================================================================== */
/* Lyrics: a .lrc beside the file, else lyrics in the tags                 */
/* ===================================================================== */

typedef struct { double t; char *s; } LLine;
static struct { char path[1024]; LLine *l; int n, synced; } lyr_;
static int lyrics_on_, lyr_page_;
static char looked_up_[1024];   /* the last song whose cover and lyrics were looked up unasked */

static int lline_cmp(const void *a, const void *b)
{
    double d = ((const LLine *)a)->t - ((const LLine *)b)->t;
    return d < 0 ? -1 : d > 0;
}

static void lyr_parse(char *txt)
{
    double offset = 0;
    int cap = 0;
    char *save = NULL;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t ll = strlen(line);
        while (ll && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = 0;
        double ts[16];
        int nts = 0;
        char *p = line;
        while (*p == '[') {
            char *close = strchr(p, ']');
            if (!close) break;
            int mm; double ss;
            if (sscanf(p, "[%d:%lf]", &mm, &ss) == 2 && nts < 16) ts[nts++] = mm * 60 + ss;
            else if (!strncasecmp(p, "[offset:", 8)) offset = atof(p + 8) / 1000.0;
            else if (nts == 0) { p = close + 1; goto meta; }
            p = close + 1;
        }
        if (nts) lyr_.synced = 1;
        while (*p == ' ') p++;
        for (int k = 0; k < (nts ? nts : 1); k++) {
            if (lyr_.n == cap) { cap = cap ? cap * 2 : 64; lyr_.l = xrealloc(lyr_.l, sizeof(LLine) * cap); }
            lyr_.l[lyr_.n++] = (LLine){ nts ? ts[k] : -1, xstrdup(p) };
        }
        continue;
    meta:   /* [ar:...], [ti:...] and the like */
        continue;
    }
    if (lyr_.synced) {
        int m = 0;   /* untimed lines in a timed file are dropped */
        for (int i = 0; i < lyr_.n; i++) {
            if (lyr_.l[i].t >= 0) { lyr_.l[i].t -= offset; lyr_.l[m++] = lyr_.l[i]; }
            else free(lyr_.l[i].s);
        }
        lyr_.n = m;
        qsort(lyr_.l, lyr_.n, sizeof(LLine), lline_cmp);
    } else {
        while (lyr_.n && !lyr_.l[lyr_.n - 1].s[0]) free(lyr_.l[--lyr_.n].s);
    }
}

/* Loads lyrics for a file once; 1 if there are any. */
static int lyr_load(const char *path)
{
    if (!path || !path[0]) return 0;
    if (!strcmp(path, lyr_.path)) return lyr_.n > 0;
    char cached[700];
    const char *file = path;   /* a server song: its cached copy, once fetched */
    if (!strncmp(path, "srv:", 4)) { if (!remote_cached(path, cached, sizeof cached)) return 0; file = cached; }
    for (int i = 0; i < lyr_.n; i++) free(lyr_.l[i].s);
    free(lyr_.l);
    memset(&lyr_, 0, sizeof lyr_);
    snprintf(lyr_.path, sizeof lyr_.path, "%s", path);
    lyr_page_ = 0;
    char lrc[1100], *txt = NULL;
    snprintf(lrc, sizeof lrc, "%s", file);
    char *dot = strrchr(lrc, '.'), *slash = strrchr(lrc, '/');
    if (dot && (!slash || dot > slash)) strcpy(dot, ".lrc");
    if (read_file(lrc, &txt, NULL)) txt = tags_lyrics(file);
    if (!txt) {   /* looked up earlier (lookup.c) */
        lookup_lyrics_path(path, lrc, sizeof lrc);
        if (read_file(lrc, &txt, NULL)) txt = NULL;
    }
    if (txt) {
        lyr_parse(txt[0] == '\xef' && txt[1] == '\xbb' && txt[2] == '\xbf' ? txt + 3 : txt);   /* skip a BOM */
        free(txt);
    }
    return lyr_.n > 0;
}

/* Lyrics of its own: beside the file or in it. */
static int own_lyrics(const char *path)
{
    char lrc[1100], cached[700];
    if (!strncmp(path, "srv:", 4)) { if (!remote_cached(path, cached, sizeof cached)) return 0; path = cached; }
    snprintf(lrc, sizeof lrc, "%s", path);
    char *dot = strrchr(lrc, '.'), *slash = strrchr(lrc, '/');
    if (dot && (!slash || dot > slash) && dot + 5 < lrc + sizeof lrc) strcpy(dot, ".lrc");
    if (!access(lrc, F_OK)) return 1;
    char *txt = tags_lyrics(path);
    free(txt);
    return txt != NULL;
}

/* Greedy word wrap into out[]; returns how many lines. */
static int wrap_text(const Style *st, const char *s, double maxw, char out[][256], int max)
{
    int n = 0;
    char cur[256] = "";
    const char *p = s;
    if (!*s) { if (max) out[0][0] = 0; return max ? 1 : 0; }
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ' ') e++;
        char trial[256];
        snprintf(trial, sizeof trial, "%s%s%.*s", cur, cur[0] ? " " : "", (int)(e - p), p);
        if (cur[0] && text_w(st, trial) > maxw) {
            snprintf(out[n++], 256, "%s", cur);
            snprintf(cur, sizeof cur, "%.*s", (int)(e - p), p);
        } else {
            snprintf(cur, sizeof cur, "%s", trial);
        }
        p = e;
    }
    if (cur[0] && n < max) snprintf(out[n++], 256, "%s", cur);
    return n;
}

#define LYR_ROWS ((ART_S - 30) / LYR_LH)   /* 12 on a full screen */
#define LYR_LH 62
static void draw_lyrics(cairo_t *cr)
{
    static const Style T_LYR = { F_INTER, 40, 0, 0 }, T_LYR_ON = { F_INTER_SEMI, 42, 0, 0 };
    double top = ART_Y + 20, maxw = CW - 20;
    /* lay every line out, remembering which source line each row came from */
    static char rows[400][256];
    static int src[400];
    int nr = 0, cur = -1;
    if (lyr_.synced) for (int i = 0; i < lyr_.n; i++) if (lyr_.l[i].t <= S.pos + 0.3) cur = i;
    for (int i = 0; i < lyr_.n && nr < 400; i++) {
        int k = wrap_text(i == cur ? &T_LYR_ON : &T_LYR, lyr_.l[i].s, maxw, rows + nr, 400 - nr);
        for (int j = 0; j < k; j++) src[nr + j] = i;
        nr += k;
    }
    int nrows = LYR_ROWS;
    if (!lyr_.synced && nr > nrows) nrows--;   /* the page count gets a row of its own */
    int first;
    if (lyr_.synced) {
        int r0 = 0;
        while (r0 < nr && src[r0] < cur) r0++;
        first = cur < 0 ? 0 : MAX(0, MIN(r0 - 3, nr - nrows));
    } else {
        int pages = MAX(1, (nr + nrows - 1) / nrows);
        lyr_page_ %= pages;
        first = lyr_page_ * nrows;
    }
    for (int r = first; r < nr && r < first + nrows; r++) {
        int on = lyr_.synced && src[r] == cur;
        gray(cr, !lyr_.synced ? 0 : on ? 0 : src[r] < cur ? 0xaa : 0x55);
        text(cr, on ? &T_LYR_ON : &T_LYR, PADX, top + 44 + (r - first) * LYR_LH, LEFT, maxw, rows[r]);
    }
    if (!lyr_.synced && nr > nrows) {
        char pg[32];
        snprintf(pg, sizeof pg, "%d / %d \xe2\x80\x94 tap for more", lyr_page_ + 1, (nr + nrows - 1) / nrows);
        gray(cr, 0x88);
        text(cr, &T_SMALL, PADX, ART_Y + ART_S - 10, LEFT, CW, pg);
    }
    hit(PADX, ART_Y, CW, ART_S, lyr_.synced ? A_TOGGLE : A_LYRICS_PAGE, 0, 0);
}

/* ---------- playback speed ---------- */

static void fmt_speed(char *out, size_t cap, int pct)
{
    int n = snprintf(out, cap, "%d.%02d", pct / 100, pct % 100);
    while (n > 0 && out[n - 1] == '0') out[--n] = 0;
    if (n > 0 && out[n - 1] == '.') out[--n] = 0;
    snprintf(out + n, cap - n, "\xc3\x97");
}

/* Says itself that it's spoken: the file type, the genre or the folder. */
static int marked_book(const Track *t)
{
    const char *dot = strrchr(t->path, '.');
    if (dot && !strcasecmp(dot, ".m4b")) return 1;
    if (strcasestr(t->path, "/audiobook") || strcasestr(t->path, "/audio book")) return 1;
    return t->genre && (strcasestr(t->genre, "audiobook") || strcasestr(t->genre, "audio book") ||
                        strcasestr(t->genre, "spoken") || strcasestr(t->genre, "speech"));
}

/* Chapters of a quarter of an hour on average: a book nobody tagged as one. */
static int long_chapters(const Track *t)
{
    const Album *al = &lib->albums[t->alb];
    return al->ntracks > 0 && al->dur / al->ntracks >= 900;
}

static int is_book(const Track *t) { return marked_book(t) || t->dur >= 1200 || long_chapters(t); }

/* The speed button shows for episodes and books, and for anything already
 * changed, so it can always be put back. */
static int has_speed(const Track *t)
{
    return now_kind() == NK_POD || (t && (is_book(t) || S.speed != 100));
}

/* Keeps a speed for the whole book, or for one long file among other music. */
static void set_book_speed(int ti, int pct)
{
    const Track *t = &lib->tracks[ti];
    const Album *al = &lib->albums[t->alb];
    const int *set = &ti;
    int n = 1;
    if (marked_book(t) || long_chapters(t)) { set = al->tracks; n = al->ntracks; }
    char *old = NULL;
    if (read_file(SPEED_FILE, &old, NULL)) old = NULL;
    FILE *f = fopen(SPEED_FILE ".tmp", "w");
    if (!f) { free(old); toast("Couldn't save the speed"); return; }
    char *save, *line = old ? strtok_r(old, "\n", &save) : NULL;
    while (line) {
        char *tab = strchr(line, '\t');
        int drop = !tab;
        for (int i = 0; i < n && !drop; i++) drop = !strcmp(tab + 1, lib->tracks[set[i]].path);
        if (!drop) fprintf(f, "%s\n", line);
        line = strtok_r(NULL, "\n", &save);
    }
    free(old);
    if (pct != 100) for (int i = 0; i < n; i++) fprintf(f, "%d\t%s\n", pct, lib->tracks[set[i]].path);
    if (commit_file(f, SPEED_FILE ".tmp", SPEED_FILE)) { toast("Couldn't save the speed"); return; }
    ipcf("SPEEDS");
}

static void draw_now(cairo_t *cr)
{
    int t = cur_track();
    Track *tk = t >= 0 ? &lib->tracks[t] : NULL;

    gray(cr, 0);
    ic_chevron_down(cr, (Icon){ PADX + 56, 96, 56 });
    hit(PADX, 40, 112, 112, A_BACK, 0, 1);
    int nk = tk ? NK_TRACK : now_kind();
    if (tk || nk == NK_POD) {
        ic_more(cr, (Icon){ W - PADX - 56, 96, 56 });
        hit(W - PADX - 112, 40, 112, 112, A_NOW_MENU, 0, 1);
    }
    char over[64];
    snprintf(over, sizeof over, "PLAYING FROM %s", nk == NK_SPOT ? "SPOTIFY" : ctx_kind);
    gray(cr, 0x55);
    text(cr, &T_OVERLINE, W / 2.0, 83, CENTER, MIN(760, W - 2 * (PADX + 124)), over);
    gray(cr, 0);
    text(cr, &T_CONTEXT, W / 2.0, 127, CENTER, MIN(760, W - 2 * (PADX + 124)), nk == NK_SPOT ? (S.lname[0] ? S.lname : "Spotify app") : ctx_name[0] ? ctx_name : "Queue");
    if (nk != NK_SPOT) hit(PADX + 124, 40, W - 2 * (PADX + 124), 112, A_PLAYING_FROM, 0, 1);

    int has_lyr = lyr_load(S.path);
    if (lyrics_on_ && has_lyr) {
        draw_lyrics(cr);
    } else {
        double k = ART_S / 780.0;   /* the record shrinks with the cover */
        cairo_save(cr);
        cairo_translate(cr, PADX + 352 * k, ART_Y + 10 * k);
        cairo_scale(cr, k, k);
        cairo_set_source_surface(cr, vinyl(), 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_t *cov = tk ? art_album(lib, tk->alb, ART_S) : now_cover(ART_S);
        cover_at(cr, cov, PADX, ART_Y, ART_S, 3);
        hit(PADX, ART_Y, ART_S, ART_S, A_TOGGLE, 0, 0);
    }

    /* title + heart */
    char ntitle[300] = "", nsub[400] = "";
    if (!tk) now_text(ntitle, sizeof ntitle, nsub, sizeof nsub);
    const char *title = tk ? track_title(tk) : ntitle;
    /* a place to keep in anything long; episodes have no heart, so it goes there */
    int markable = nk == NK_POD || (tk && is_book(tk));
    double tmax = CW - 112 - 16 - (tk && markable ? 112 : 0);
    if (markable) {
        double bx = W - PADX - 56 - (tk ? 112 : 0);
        gray(cr, 0);
        ic_bookmark(cr, (Icon){ bx, 1090 - NP_DH, 56 });
        hit(bx - 56, 1034 - NP_DH, 112, 112, A_MARKS, 0, 1);
    }
    gray(cr, 0);
    const Style *ts = text_w(&T_TITLE, title) <= tmax ? &T_TITLE : &T_TITLE_SM;
    text(cr, ts, PADX, 1069 - NP_DH, LEFT, tmax, title);
    if (tk) {
        char sub[600];
        if (lib->albums[tk->alb].year) snprintf(sub, sizeof sub, "%s \xc2\xb7 %d", track_artist(tk), lib->albums[tk->alb].year);
        else snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(tk), lib->albums[tk->alb].title);
        gray(cr, 0x44);
        text(cr, &T_SUB, PADX, 1136 - NP_DH, LEFT, tmax, sub);
        gray(cr, 0);
        ic_heart(cr, (Icon){ W - PADX - 56, 1090 - NP_DH, 60 }, library_is_fav(lib, t));
        hit(W - PADX - 112, 1034 - NP_DH, 112, 112, A_FAV, 0, 1);
    } else if (nsub[0]) {
        gray(cr, 0x44);
        text(cr, &T_SUB, PADX, 1136 - NP_DH, LEFT, tmax, nsub);
        if (nk == NK_RADIO) {   /* the heart keeps the station */
            gray(cr, 0);
            ic_heart(cr, (Icon){ W - PADX - 56, 1090 - NP_DH, 60 }, now_station_saved());
            hit(W - PADX - 112, 1034 - NP_DH, 112, 112, A_LIVE_FAV, 0, 1);
        }
    }

    /* scrubber; a station has none: it says it's live instead */
    double x0 = PADX, x1 = W - PADX, ty = SCRUB_Y + 20;
    if (nk == NK_RADIO) {
        gray(cr, 0xbb); cairo_rectangle(cr, x0, ty - 2, x1 - x0, 4); cairo_fill(cr);
        double bw = text_w(&T_BTN, "LIVE") + 48;
        gray(cr, 0); pill(cr, x0, ty - 30, bw, 60, 1);
        gray(cr, 0xff); text(cr, &T_BTN, x0 + bw / 2, ty + 11, CENTER, 0, "LIVE");
        char m[260] = "";
        if (S.st != ST_PLAYING && S.ferr[0]) snprintf(m, sizeof m, "%s", S.ferr);
        else if (S.live == 2) snprintf(m, sizeof m, "%s", S.pos < 1 ? "Connecting\xe2\x80\xa6" : "Buffering\xe2\x80\xa6");
        else if (S.st == ST_PAUSED) snprintf(m, sizeof m, "Paused \xc2\xb7 picks up live");
        gray(cr, 0);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, m);
    } else {
    double pct = S.dur > 0 ? CLAMP(S.pos / S.dur, 0, 1) : 0, kx = x0 + pct * (x1 - x0);
    gray(cr, 0xbb); cairo_rectangle(cr, x0, ty - 2, x1 - x0, 4); cairo_fill(cr);
    gray(cr, 0); cairo_rectangle(cr, x0, ty - 4, kx - x0, 8); cairo_fill(cr);
    cairo_arc(cr, kx, ty, 20, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, kx, ty, 18, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0); cairo_arc(cr, kx, ty, 14, 0, 2 * M_PI); cairo_fill(cr);
    char a[24], b[24];
    fmt_duration(a, sizeof a, S.pos);
    b[0] = 0;
    if (S.dur > 0) { strcpy(b, "\xe2\x88\x92"); fmt_duration(b + 3, sizeof b - 3, S.dur - S.pos); }
    gray(cr, 0x44);
    if (S.fetch >= 0) {   /* a server song on its way */
        char m[220];
        if (S.fnote[0]) snprintf(m, sizeof m, "%s", S.fnote);   /* the computer is still getting it */
        else if (nk == NK_POD) snprintf(m, sizeof m, "Downloading the episode \xc2\xb7 %d%%", S.fetch);
        else snprintf(m, sizeof m, "Downloading \xc2\xb7 %d%%", S.fetch / 10 * 10);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, m);
    } else if (S.st != ST_PLAYING && S.ferr[0]) {
        gray(cr, 0);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, S.ferr);
    } else {
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, 0, a);
        text(cr, &T_TIME, x1, SCRUB_Y + 79, RIGHT, 0, b);
    }
    hit(x0 - 20, SCRUB_Y - 30, x1 - x0 + 40, 90, A_SEEK, 0, 0);
    }

    /* transport */
    double cy = 1384 - NP_DH, play = W / 2.0, gap = (CW - (4 * 112 + 196)) / 4.0;
    double c1 = PADX + 56, c2 = c1 + 56 + gap + 56, c4 = W - PADX - 56 - 112 - gap, c5 = W - PADX - 56;
    if (nk == NK_POD) {   /* episodes: jump back and forward instead of shuffle and repeat */
        gray(cr, 0);
        ic_skip_secs(cr, (Icon){ c1, cy, 72 }, cfg.pod_skip_back, 0);
        ic_skip_secs(cr, (Icon){ c5, cy, 72 }, cfg.pod_skip_fwd, 1);
    } else if (nk == NK_TRACK || nk == NK_SPOT) {
        gray(cr, S.shuf ? 0 : 0x88);
        ic_shuffle(cr, (Icon){ c1, cy, 52 });
        if (S.shuf) { cairo_arc(cr, c1, cy + 44, 5, 0, 2 * M_PI); cairo_fill(cr); }
        gray(cr, S.rep ? 0 : 0x88);
        ic_repeat(cr, (Icon){ c5, cy, 52 });
        if (S.rep) { cairo_arc(cr, c5, cy + 44, 5, 0, 2 * M_PI); cairo_fill(cr); }
        if (S.rep == 2) {
            gray(cr, 0); cairo_arc(cr, c5 + 26, cy - 24, 15, 0, 2 * M_PI); cairo_fill(cr);
            gray(cr, 0xff);
            Style one = { F_INTER_SEMI, 20, 0, 0 };
            text(cr, &one, c5 + 26, cy - 17, CENTER, 0, "1");
        }
    }
    gray(cr, 0);
    ic_skip(cr, (Icon){ c2, cy, 76 }, 0);
    cairo_arc(cr, play, cy, 98, 0, 2 * M_PI);
    cairo_fill(cr);
    gray(cr, 0xff);
    if (S.st == ST_PLAYING) ic_pause(cr, (Icon){ play, cy, 84 });
    else ic_play(cr, (Icon){ play + 4, cy, 84 });
    gray(cr, 0);
    ic_skip(cr, (Icon){ c4, cy, 76 }, 1);
    if (nk == NK_TRACK || nk == NK_SPOT) hit(c1 - 56, cy - 56, 112, 112, A_SHUFFLE, 0, 1);
    else if (nk == NK_POD) hit(c1 - 56, cy - 56, 112, 112, A_SKIP_BACK, 0, 1);
    hit(c2 - 56, cy - 56, 112, 112, A_PREV, 0, 1);
    hit(play - 98, cy - 98, 196, 196, A_TOGGLE, 0, 1);
    hit(c4 - 56, cy - 56, 112, 112, A_NEXT, 0, 1);
    if (nk == NK_TRACK || nk == NK_SPOT) hit(c5 - 56, cy - 56, 112, 112, A_REPEAT, 0, 1);
    else if (nk == NK_POD) hit(c5 - 56, cy - 56, 112, 112, A_SKIP_FWD, 0, 1);

    /* bottom row */
    double rule = H - 56 - 110;
    gray(cr, 0);
    cairo_rectangle(cr, PADX, rule, CW, 2);
    cairo_fill(cr);
    double py = rule + 22, ph = 88, mid = py + ph / 2;
    if (volpanel_) {
        gray(cr, 0);
        ic_minus(cr, (Icon){ PADX + 56, mid, 52 });
        ic_plus(cr, (Icon){ W - PADX - 56, mid, 52 });
        hit(PADX, py - 12, 112, 112, A_VOL_DOWN, 0, 1);
        hit(W - PADX - 112, py - 12, 112, 112, A_VOL_UP, 0, 1);
        double bx = PADX + 140, bw = CW - 280, segw = (bw - 9 * 12) / 10.0;
        for (int i = 0; i < 10; i++) {
            double sx = bx + i * (segw + 12);
            gray(cr, (i + 1) * 10 <= S.vol + 4 ? 0 : 0xdd);
            rrect(cr, sx, mid - 14, segw, 28, 6);
            cairo_fill(cr);
            hit(sx - 6, py - 12, segw + 12, 112, A_VOL_SET, (i + 1) * 10, 0);
        }
    } else {
        double uw = 28 + 44 + 14 + text_w(&T_PILL, "Up next") + 28;
        int words = CW - uw - 112 * (2 + (has_lyr != 0) + (has_speed(tk) != 0)) - (S.sleep ? 130 : 0) >= 300;
        if (!words) uw = ph;   /* bigger text: the list sign alone */
        double ux = W - PADX - uw;
        gray(cr, 0);
        pill(cr, ux, py, uw, ph, 1);
        gray(cr, 0xff);
        ic_list(cr, (Icon){ ux + (words ? 50 : ph / 2), mid, 44 });
        if (words) text(cr, &T_PILL, ux + 28 + 44 + 14, mid + 11, LEFT, 0, "Up next");
        hit(ux, py - 12, uw, 112, A_QUEUE, 0, 1);
        gray(cr, 0);
        ic_volume(cr, (Icon){ ux - 8 - 56, mid, 52 });
        hit(ux - 8 - 112, py - 12, 112, 112, A_VOLPANEL, 0, 1);
        double mx = ux - 8 - 112 - 56;
        gray(cr, S.sleep ? 0 : 0x88);
        ic_moon(cr, (Icon){ mx, mid, 48 });
        double lw = 0;
        if (S.sleep) {
            char t[32];
            if (S.sleep > 0) snprintf(t, sizeof t, "%d min", (S.sleep + 59) / 60);
            else snprintf(t, sizeof t, "%s", S.sleep == -1 ? "Track" : "Queue");
            gray(cr, 0);
            lw = text(cr, &T_SMALL, mx - 40, mid + 10, RIGHT, 0, t) + 8;
        }
        hit(mx - 56 - lw, py - 12, 112 + lw, 112, A_SLEEPMENU, 0, 1);
        double lx = mx - 56 - lw - 64;
        if (has_speed(tk)) {
            char sp[16];
            fmt_speed(sp, sizeof sp, S.speed);
            static const Style T_SPEED = { F_INTER_SEMI, 38, 0, 0 };
            gray(cr, 0);
            text(cr, &T_SPEED, lx, mid + 13, CENTER, 0, sp);
            hit(lx - 56, py - 12, 112, 112, A_SPEED, 0, 1);
            lx -= 112;
        }
        if (has_lyr) {   /* a quote mark: show the words instead of the cover */
            static const Style T_QUOTE = { F_DISPLAY, 104, 0, 0 };
            if (lyrics_on_) { gray(cr, 0); pill(cr, lx - 44, mid - 40, 88, 80, 1); gray(cr, 0xff); }
            else gray(cr, 0);
            text(cr, &T_QUOTE, lx, mid + 64, CENTER, 0, "\xe2\x80\x9c");
            hit(lx - 56, py - 12, 112, 112, A_LYRICS, 0, 1);
            lx -= 112;
        }
        double left = lx + 56;
        int connected = S.bt[0] != 0;
        const char *label = connected ? S.bt : "No headphones";
        /* what the buttons on the right leave: the whole name, a part, or just the picture */
        double tw = MIN(text_w(&T_PILL, label), left - 12 - PADX - 108);
        double pw = tw < 90 ? ph : 20 + 44 + 16 + tw + 28;
        gray(cr, connected ? 0 : 0x88);
        pill(cr, PADX, py, pw, ph, 0);
        ic_headphones(cr, (Icon){ PADX + (tw < 90 ? ph / 2 : 42), mid, 44 });
        gray(cr, connected ? 0 : 0x55);
        if (tw >= 90) text(cr, &T_PILL, PADX + 20 + 44 + 16, mid + 11, LEFT, tw, label);
        hit(PADX, py - 12, pw, 112, A_BT, 0, 1);
    }
}
