/* The Media servers screens, signing in, and Wi-Fi upload. One server's own
 * page is in ui_server.c. Included by ui.c. */
/* ===================================================================== */
/* Media servers                                                           */
/* ===================================================================== */

static Server srv_[MAX_SERVERS];
static int nsrv_, srv_songs_[MAX_SERVERS];
static time_t srv_synced_[MAX_SERVERS];
static int add_type_ = SRV_JELLYFIN, add_field_, add_sent_;
/* Sleeve Helper: 0 pick one found on the Wi-Fi, 1 type an address, 2 type the code,
 * 3 run it on this Kindle, 4 sign in from a phone, 5 say yes in a browser */
static char hlp_url_[256], hlp_name_[96], hlp_code_[8];
static int dl_seen_, sync_seen_;

static time_t srv_saved_;       /* servers.conf as last read */

static time_t servers_saved(void)
{
    struct stat st;
    return stat(DATA_DIR "/servers.conf", &st) ? 0 : st.st_mtime;
}

static void servers_reload(void)
{
    srv_saved_ = servers_saved();
    nsrv_ = servers_load(srv_, MAX_SERVERS);
    for (int i = 0; i < nsrv_; i++) {
        char key[12], file[400], *buf;
        size_t len;
        remote_server_key(&srv_[i], key);
        snprintf(file, sizeof file, "%s/%s.tsv", REMOTE_DIR, key);
        srv_songs_[i] = 0;
        srv_synced_[i] = 0;
        struct stat st;
        if (!stat(file, &st)) srv_synced_[i] = st.st_mtime;
        if (!read_file(file, &buf, &len)) {
            for (size_t k = 0; k < len; k++) srv_songs_[i] += buf[k] == '\n';
            free(buf);
        }
    }
}

/* Catalogues older than half a day refresh in the background. */
static void servers_autosync(void)
{
    servers_reload();
    if (!nsrv_ || !net_up() || remote_init()) return;
    for (int i = 0; i < nsrv_; i++) {
        /* a helper's catalogue is cheap to fetch and changes when you like a song: every hour */
        int helper = srv_[i].type == SRV_HELPER, hours = srv_[i].every ? srv_[i].every : helper ? 1 : 12;
        if (srv_[i].off || hours < 0 || time(NULL) - srv_synced_[i] <= hours * 3600) continue;
        if (helper) sync_quiet(&srv_[i]); else sync_start(&srv_[i]);
    }
}

static void open_servers(void)
{
    servers_reload();
    push(V_SERVERS, 0);
    if (remote_init()) toast("Can't use servers: libcurl is missing");
}

static void open_add_server(void)
{
    kb_show_pw_ = 0;
    memset(add_text_, 0, sizeof add_text_);
    add_field_ = 0;
    add_sent_ = 0;
    add_last_ = 2;
    edit_key_[0] = 0;
    hlp_step_ = 0;
    kb_shift = 0;
    kb_sym = 0;
    if (add_type_ == SRV_HELPER) add_type_ = SRV_JELLYFIN;   /* the helper has its own row; this one picks a server */
    browse_cancel();
    push(V_SRV_ADD, 0);
}

static int edit_moving_;        /* only a helper's address is being changed */

static int srv_index(const char *key)
{
    char k[12];
    for (int i = 0; key[0] && i < nsrv_; i++) {
        remote_server_key(&srv_[i], k);
        if (!strcmp(k, key)) return i;
    }
    return -1;
}

/* Every album in a server's catalogue goes into the download queue. */
static int keep_all_offline(const Server *sv)
{
    char key[12], file[400], *buf;
    remote_server_key(sv, key);
    snprintf(file, sizeof file, "%s/%s.tsv", REMOTE_DIR, key);
    if (read_file(file, &buf, NULL)) return 0;
    int n = 0;
    char last[100] = "";
    char *save, *line = strtok_r(buf, "\n", &save);
    for (; line; line = strtok_r(NULL, "\n", &save)) {
        char *f[8];
        int k = 0;
        for (char *p = line; k < 8; ) { f[k++] = p; char *t = strchr(p, '\t'); if (!t) break; *t = 0; p = t + 1; }
        if (k < 8 || !f[1][0] || !strcmp(f[1], last)) continue;
        snprintf(last, sizeof last, "%s", f[1]);
        RAlbum al = { 0 };
        snprintf(al.id, sizeof al.id, "%s", f[1]);
        snprintf(al.cover, sizeof al.cover, "%s", f[2]);
        snprintf(al.title, sizeof al.title, "%s", f[5]);
        snprintf(al.artist, sizeof al.artist, "%s", f[6][0] ? f[6] : f[4]);
        al.year = atoi(f[7]);
        if (remote_album_state(sv, &al) == 2 || download_queued(sv, &al)) continue;
        download_album(sv, &al);
        n++;
    }
    free(buf);
    return n;
}

static void ago(char *out, size_t cap, time_t t)
{
    long d = (long)(time(NULL) - t);
    if (d < 90) snprintf(out, cap, "just now");
    else if (d < 3600) snprintf(out, cap, "%ld min ago", d / 60);
    else if (d < 86400) snprintf(out, cap, "%ld h ago", d / 3600);
    else snprintf(out, cap, "%ld days ago", d / 86400);
}

static double draw_small_pill(cairo_t *cr, double xr, double y, const char *label, int filled, int act, int arg)
{
    double w = text_w(&T_BTN, label) + 56;
    gray(cr, 0);
    pill(cr, xr - w, y, w, 76, filled);
    gray(cr, filled ? 0xff : 0);
    text(cr, &T_BTN, xr - w / 2, y + 49, CENTER, 0, label);
    hit(xr - w, y, w, 76, act, arg, 1);
    return xr - w - 16;
}

#define SRV_ROW 150
/* What kind of server a row is, at a glance: simplified line-art marks for
 * the media services, a laptop for a Sleeve Helper on a computer, an
 * e-reader for the helper on this Kindle. */
static void srv_badge(cairo_t *cr, double x, double y, double sz, const Server *sv)
{
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    if (sv->type == SRV_HELPER && local_helper_is(sv)) {          /* an e-reader */
        rrect(cr, x + sz * 0.24, y + sz * 0.06, sz * 0.52, sz * 0.88, sz * 0.07);
        cairo_stroke(cr);
        cairo_rectangle(cr, x + sz * 0.32, y + sz * 0.16, sz * 0.36, sz * 0.56);
        cairo_fill(cr);
        return;
    }
    if (sv->type == SRV_HELPER) {                                  /* a laptop */
        rrect(cr, x + sz * 0.14, y + sz * 0.2, sz * 0.72, sz * 0.46, sz * 0.05);
        cairo_stroke(cr);
        cairo_move_to(cr, x + sz * 0.04, y + sz * 0.78);
        cairo_line_to(cr, x + sz * 0.96, y + sz * 0.78);
        cairo_set_line_width(cr, 5);
        cairo_stroke(cr);
        return;
    }
    /* the services' own marks, simplified to line art */
    double cx = x + sz / 2, cy = y + sz / 2;
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (sv->type == SRV_JELLYFIN) {             /* a triangle inside a triangle */
        cairo_move_to(cr, cx, y + sz * 0.1);
        cairo_line_to(cr, x + sz * 0.92, y + sz * 0.84);
        cairo_line_to(cr, x + sz * 0.08, y + sz * 0.84);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, y + sz * 0.4);
        cairo_line_to(cr, x + sz * 0.66, y + sz * 0.68);
        cairo_line_to(cr, x + sz * 0.34, y + sz * 0.68);
        cairo_close_path(cr);
        cairo_stroke(cr);
    } else if (sv->type == SRV_EMBY) {          /* a hexagon around a play mark */
        for (int k = 0; k < 6; k++) {
            double a = M_PI / 6 + k * M_PI / 3;
            double px = cx + cos(a) * sz * 0.44, py = cy + sin(a) * sz * 0.44;
            if (k) cairo_line_to(cr, px, py); else cairo_move_to(cr, px, py);
        }
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - sz * 0.1, cy - sz * 0.16);
        cairo_line_to(cr, cx + sz * 0.17, cy);
        cairo_line_to(cr, cx - sz * 0.1, cy + sz * 0.16);
        cairo_close_path(cr);
        cairo_fill(cr);
    } else if (sv->type == SRV_PLEX) {          /* the chevron */
        cairo_move_to(cr, x + sz * 0.3, y + sz * 0.12);
        cairo_line_to(cr, x + sz * 0.52, y + sz * 0.12);
        cairo_line_to(cr, x + sz * 0.78, cy);
        cairo_line_to(cr, x + sz * 0.52, y + sz * 0.88);
        cairo_line_to(cr, x + sz * 0.3, y + sz * 0.88);
        cairo_line_to(cr, x + sz * 0.56, cy);
        cairo_close_path(cr);
        cairo_stroke(cr);
    } else {                                    /* Navidrome / Subsonic: a record */
        cairo_arc(cr, cx, cy, sz * 0.43, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_arc(cr, cx, cy, sz * 0.31, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, sz * 0.12, 0, 2 * M_PI);
        cairo_fill(cr);
    }
}

/* What a server is doing, in a line. */
static void srv_status(int i, char *sub, size_t cap, HelperStatus *hs)
{
    Server *sv = &srv_[i];
    char when[40];
    SyncStatus ss;
    sync_status(&ss);
    memset(hs, 0, sizeof *hs);
    if (sv->type == SRV_HELPER) helper_status(sv, hs);
    if (ss.running && !strcmp(ss.name, sv->name) && ss.phase == 2) {
        snprintf(sub, cap, "%s", ss.note[0] ? ss.note : "Syncing\xe2\x80\xa6");
    } else if (ss.running && !strcmp(ss.name, sv->name)) {
        if (ss.phase == 0) snprintf(sub, cap, "Reading the catalogue\xe2\x80\xa6 %d songs", ss.done);
        else snprintf(sub, cap, "Getting covers\xe2\x80\xa6 %d of %d", ss.done, ss.total);
    } else if (ss.err[0] && wifi_ok_ && !strcmp(ss.name, sv->name)) {
        snprintf(sub, cap, "Couldn't sync: %s", ss.err);
    } else if (sv->type == SRV_HELPER && hs->ok && hs->syncing) {
        snprintf(sub, cap, "%s\xe2\x80\xa6", hs->sync_text[0] ? hs->sync_text : "Syncing");
    } else if (sv->type == SRV_HELPER && hs->ok && hs->active) {
        snprintf(sub, cap, "Downloading %.60s%s", hs->current,
                 hs->waiting ? (snprintf(when, sizeof when, " \xc2\xb7 %d waiting", hs->waiting), when) : "");
    } else if (sv->type == SRV_HELPER && !hs->ok && hs->err[0] && !hs->offline && !local_helper_is(sv)) {
        snprintf(sub, cap, "%s", hs->err);
    } else if (srv_synced_[i]) {
        ago(when, sizeof when, srv_synced_[i]);
        if (sv->type == SRV_HELPER && hs->ok && hs->songs > hs->ready)
            snprintf(sub, cap, "%d songs, %d ready \xc2\xb7 synced %s", srv_songs_[i], hs->ready, when);
        else snprintf(sub, cap, "%d songs \xc2\xb7 synced %s", srv_songs_[i], when);
    } else snprintf(sub, cap, "Not synced yet");
    if (sv->off) snprintf(sub, cap, "Off");
}

static void draw_servers(cairo_t *cr)
{
    draw_back(cr, "Settings");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Media servers");
    double y = 290;
    if (!wifi_ok_) {
        int on = net_wanted();
        text(cr, &T_ROW, PADX, y + 50, LEFT, CW - 300, on ? "Connecting to Wi-Fi\xe2\x80\xa6" : "Wi-Fi is off");
        if (!on) draw_small_pill(cr, W - PADX, y, "Turn on", 1, A_SRV_WIFI, 0);
        y += 110;
        row_divider(cr, y);
    }
    for (int i = 0; i < nsrv_; i++) {
        Server *sv = &srv_[i];
        char sub[300];
        HelperStatus hs;
        srv_status(i, sub, sizeof sub, &hs);
        srv_badge(cr, PADX, y + 34, 64, sv);
        double nx = PADX + 88, nw = CW - 88 - 400;   /* room for the switch, Sync and more */
        gray(cr, sv->off ? 0x88 : 0);
        text(cr, &T_ROW_B, nx, y + 58, LEFT, nw, sv->name);
        gray(cr, sv->off ? 0x88 : 0x55);
        text(cr, &T_ROW_SUB, nx, y + 100, LEFT, nw, sub);
        hit(PADX, y, 88 + nw, SRV_ROW, A_SRV_MORE, i, 1);
        if (sv->type == SRV_HELPER && hs.ok && hs.err[0] && !sv->off) {
            gray(cr, 0);
            text(cr, &T_ROW_SUB, nx, y + 140, LEFT, nw, hs.err);
            y += 40;
        }
        cairo_set_line_width(cr, 2.5);
        double rh = SRV_ROW;
        double sx = W - PADX - 90 - 300;   /* the on/off switch, left of Sync */
        draw_switch(cr, sx, y + 79, !sv->off);
        hit(sx - 20, y, 140, rh, A_SRV_ONOFF, i, 1);
        if (!sv->off) draw_small_pill(cr, W - PADX - 90, y + (SRV_ROW - 76) / 2.0, "Sync", 0, A_SRV_SYNC, i);
        gray(cr, 0);
        ic_chevron_right(cr, (Icon){ W - PADX - 22, y + SRV_ROW / 2.0, 44 });
        hit(W - PADX - 90, y, 100, SRV_ROW, A_SRV_MORE, i, 1);
        row_divider(cr, y + SRV_ROW);
        y += SRV_ROW;
    }
    if (nsrv_ < MAX_SERVERS) {
        gray(cr, 0);
        ic_plus(cr, (Icon){ PADX + 24, y + 56, 48 });
        text(cr, &T_ROW, PADX + 72, y + 68, LEFT, CW - 72, "Add a server");
        hit(PADX, y, CW, 112, A_SRV_ADD, 0, 1);
        row_divider(cr, y + 112);
        y += 112;
        /* the helper is its own thing, not one more kind of server */
        gray(cr, 0);
        ic_computer(cr, (Icon){ PADX + 24, y + 66, 48 });
        text(cr, &T_ROW, PADX + 72, y + 60, LEFT, CW - 72, "Sleeve Helper");
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + 72, y + 102, LEFT, CW - 72, "YouTube Music, Spotify and others");
        hit(PADX, y, CW, 132, A_HLP_OPEN, 0, 1);
        row_divider(cr, y + 132);
        y += 132;
    }

    /* downloads */
    DownloadStatus d;
    download_status(&d);
    y = MAX(y + 60, PAGER_Y - 200);
    if (d.queued) {
        char line[300];
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "DOWNLOADING");
        gray(cr, 0);
        text(cr, &T_ROW_B, PADX, y + 56, LEFT, CW, d.album);
        double frac = d.ntracks ? (MAX(0, d.track - 1) + (d.total > 0 ? (double)d.bytes / d.total : 0)) / d.ntracks : 0;
        gray(cr, 0xdd); cairo_rectangle(cr, PADX, y + 80, CW, 8); cairo_fill(cr);
        gray(cr, 0); cairo_rectangle(cr, PADX, y + 80, CW * CLAMP(frac, 0, 1), 8); cairo_fill(cr);
        if (d.note[0]) snprintf(line, sizeof line, "%s", d.note);
        else snprintf(line, sizeof line, "Song %d of %d%s", MAX(1, d.track), d.ntracks,
                 d.queued > 1 ? (snprintf(line + 200, 90, " \xc2\xb7 %d more album%s waiting", d.queued - 1, d.queued == 2 ? "" : "s"), line + 200) : "");
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX, y + 130, LEFT, CW, line);
    } else if (d.failed) {
        char line[300];
        snprintf(line, sizeof line, "%d failed: %s", d.failed, d.err);
        gray(cr, 0);
        text_wrap(cr, &T_ROW_SUB, PADX, y + 40, CW, 40, 2, LEFT, line);
    }
    draw_mini(cr);
}

static const char *const type_short[SRV_NTYPES] = { "Jellyfin", "Emby", "Plex", "Navidrome", "Sleeve Helper" };

#define HLP_ROW 132
/* A QR code in the middle of the page. Returns where the page goes on. */
static double draw_qr(cairo_t *cr, double y, const char *text)
{
    unsigned char m[QR_MAX * QR_MAX];
    int n = qr_make(text, m);
    if (!n) return y;
    int q = MIN(560 / n, (int)(H - y - 310) / (n + 8)), x0 = (W - q * n) / 2;   /* whole pixels, or a phone struggles */
    cairo_set_source_rgb(cr, 1, 1, 1);   /* not gray(): phones want dark on light in the dark theme too */
    cairo_rectangle(cr, x0 - 4 * q, (int)y, q * (n + 8), q * (n + 8));
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (m[j * n + i]) cairo_rectangle(cr, x0 + i * q, (int)y + (4 + j) * q, q, q);
    cairo_fill(cr);
    return (int)y + q * (n + 8) + 16;
}

static void draw_helper_add(cairo_t *cr, int busy, int kind, int ok, const char *err)
{
    draw_back(cr, "Servers");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Sleeve Helper");
    double y = 300;
    if (hlp_step_ == 0) {
        y += 20;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "ON YOUR WI-FI");
        y += 20;
        Browse *b;
        browse_lock(&b);
        int nf = b->nfound;
        HelperFound f[MAX_FOUND];
        memcpy(f, b->found, sizeof f);
        browse_unlock();
        int looking = busy && kind == RQ_DISCOVER;
        for (int i = 0; i < nf && !looking; i++) {
            gray(cr, 0);
            row_glyph(cr, ic_computer, y, HLP_ROW);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 58, LEFT, CW - ROW_IN - 80, f[i].name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 100, LEFT, CW - ROW_IN - 80, strstr(f[i].url, "://") + 3);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + HLP_ROW / 2.0, 44 });
            hit(PADX, y, CW, HLP_ROW, A_HLP_PICK, i, 1);
            row_divider(cr, y + HLP_ROW);
            y += HLP_ROW;
        }
        if (looking || !nf) {
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW, PADX, y + 70, CW, 46, 2, LEFT,
                      looking ? "Looking\xe2\x80\xa6" : wifi_ok_ ? "None found. Start Sleeve Helper on your computer." : "Wi-Fi is off");
            y += 140;
            row_divider(cr, y);
        }
        if (!looking) {
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Look again");
            hit(PADX, y, CW, 112, A_HLP_SCAN, 0, 1);
            row_divider(cr, y + 112);
            y += 112;
        }
        gray(cr, 0);
        row_glyph(cr, ic_globe, y, 112);
        text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Enter address");
        hit(PADX, y, CW, 112, A_HLP_TYPE, 0, 1);
        row_divider(cr, y + 112);
        y += 112 + 70;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "NO COMPUTER");
        y += 20;
        gray(cr, 0);
        if (local_helper_installed()) {
            row_glyph(cr, ic_play_circle, y, 112);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 58, LEFT, CW - ROW_IN - 80, "Run it on this Kindle");
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW_SUB, PADX + ROW_IN, y + 100, CW - ROW_IN - 80, 38, 3, LEFT,
                      "65 MB. Slower, and uses more battery.");
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 66, 44 });
            hit(PADX, y, CW, 132, A_HLP_LOCAL, 0, 1);
            row_divider(cr, y + 132);
        } else {
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW_SUB, PADX, y + 50, CW, 38, 3, LEFT,
                      "It can run on the Kindle too. Install Sleeve-Helper-for-Kindle.zip (65 MB).");
        }
        return;
    }
    if (hlp_step_ == 4) {   /* signing in from a phone or computer on the same Wi-Fi */
        PhoneShare ps;
        local_helper_share_status(&ps);
        gray(cr, 0x33);
        const char *msg = ps.busy ? "Starting\xe2\x80\xa6"
                        : ps.ok ? "Open this on your phone:"
                        : "That didn't work.";
        int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 3, LEFT, msg);
        y += l * 50 + 40;
        if (ps.ok) {
            y = draw_qr(cr, y, ps.url);
            gray(cr, 0);
            l = text_wrap(cr, &T_SUB, PADX, y + 40, CW, 60, 3, LEFT, ps.url);
            y += l * 60 + 60;
            gray(cr, 0x55);
            text_wrap(cr, &T_META, PADX, y, CW, 40, 2, LEFT, "Same Wi-Fi only. Keep this screen open.");
        } else if (!ps.busy) {
            if (ps.err[0]) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 3, LEFT, ps.err); y += 140; }
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_PHONE, 0, 1);
            row_divider(cr, y + 112);
        }
        return;
    }
    if (hlp_step_ == 3) {   /* on this Kindle: starting it, then pairing on its own */
        int starting = busy && kind == RQ_PAIR;
        gray(cr, 0x33);
        int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 4, LEFT,
                          starting ? "Starting\xe2\x80\xa6 The first time takes a minute." : "It didn't start.");
        y += l * 50 + 40;
        if (!starting && err[0]) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 3, LEFT, err); y += 140; }
        if (!starting) {
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_LOCAL, 0, 1);
            row_divider(cr, y + 112);
        }
        (void)ok;
        return;
    }
    if (hlp_step_ == 1) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 50, LEFT, CW, "ADDRESS");
        gray(cr, 0);
        kb_field(cr, &T_SUB, PADX, y + 110, CW, 1, 0, "music.example.com");
        hit(PADX, y + 50, CW, 90, A_KB_CARET, 0, 0);
        cairo_rectangle(cr, PADX, y + 130, CW, 4); cairo_fill(cr);
        int finding = busy && kind == RQ_FIND;
        const char *next = finding ? "Connecting\xe2\x80\xa6" : "Next";
        double bw = text_w(&T_BTN, next) + 80, by = y + 170;
        int can = add_text_[0][0] && !finding;
        if (!busy && !ok && err[0] && kind == RQ_FIND) text_wrap(cr, &T_META, PADX, by + 40, CW - bw - 40, 40, 2, LEFT, err);
        gray(cr, can || finding ? 0 : 0xaa);
        pill(cr, W - PADX - bw, by, bw, 96, 1);
        gray(cr, 0xff);
        text(cr, &T_BTN, W - PADX - bw / 2, by + 59, CENTER, 0, next);
        if (can) hit(W - PADX - bw, by, bw, 96, A_HLP_NEXT, 0, 1);
        gray(cr, 0);
        draw_keys(cr);
        return;
    }
    if (hlp_step_ == 5) {   /* a helper on the internet: its owner says yes in a browser */
        Browse *b;
        browse_lock(&b);
        LinkCode c = b->link;
        browse_unlock();
        if (!busy) {
            gray(cr, 0);
            text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 2, LEFT, err[0] ? err : "That didn't work.");
            y += 140;
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_NEXT, 0, 1);
            row_divider(cr, y + 112);
            return;
        }
        static const Style T_LINK = { F_DISPLAY, 120, 0.06, 1 };
        gray(cr, 0x33);
        text(cr, &T_BODY, PADX, y + 20, LEFT, CW, "Scan this with your phone.");
        y = draw_qr(cr, y + 60, c.open);
        char line[260];
        snprintf(line, sizeof line, "Or open %s and type:", !strncmp(c.page, "https://", 8) ? c.page + 8 : c.page);
        gray(cr, 0x33);
        int n = text_wrap(cr, &T_BODY, PADX, y + 40, CW, 50, 2, LEFT, line);
        gray(cr, 0);
        text(cr, &T_LINK, PADX - 4, y + 40 + n * 50 + 100, LEFT, CW, c.code);
        return;
    }
    /* the code */
    gray(cr, 0x33);
    char line[300];
    snprintf(line, sizeof line, "Type the code shown on %s.", hlp_name_[0] ? hlp_name_ : "your computer");
    int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 4, LEFT, line);
    y += l * 50 + 40;
    static const Style T_CODE = { F_DISPLAY, 150, 0.1, 1 };
    char shown[32];
    for (int i = 0; i < 6; i++) { shown[i * 2] = hlp_code_[i] ? hlp_code_[i] : '_'; shown[i * 2 + 1] = ' '; }
    shown[11] = 0;
    gray(cr, 0);
    double ky = H - 40 - 4 * 132;
    y = MIN(y, ky - 215);
    text(cr, &T_CODE, W / 2.0, y + 150, CENTER, 0, shown);
    y += 200;
    int pairing = busy && kind == RQ_PAIR;
    gray(cr, 0x55);
    if (pairing) text(cr, &T_ROW, W / 2.0, y + 20, CENTER, 0, "Connecting\xe2\x80\xa6");
    else if (!ok && err[0] && kind == RQ_PAIR) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 2, LEFT, err); }
    /* a number pad: big keys suit fingers and e-ink */
    double kw = CW / 3.0, kh = 120;
    static const char *keys[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "", "0", "delete" };
    for (int k = 0; k < 12; k++) {
        if (!keys[k][0]) continue;
        double x = PADX + (k % 3) * kw, yy = ky + (k / 3) * (kh + 12);
        gray(cr, 0);
        cairo_set_line_width(cr, 2);
        rrect(cr, x + 6, yy, kw - 12, kh, 16);
        cairo_stroke(cr);
        text(cr, k == 11 ? &T_BTN : &T_SUB, x + kw / 2, yy + kh / 2 + 16, CENTER, 0, keys[k]);
        if (!pairing) hit(x, yy - 6, kw, kh + 12, A_HLP_DIGIT, k == 11 ? -1 : keys[k][0] - '0', 1);
    }
}

static void draw_srv_add(cairo_t *cr)
{
    Browse *b;
    browse_lock(&b);
    int busy = b->busy, kind = b->kind, ok = b->ok;
    char err[200], pin[16];
    snprintf(err, sizeof err, "%s", b->err);
    snprintf(pin, sizeof pin, "%s", b->pin);
    browse_unlock();

    if (add_type_ == SRV_HELPER) { draw_helper_add(cr, busy, kind, ok, err); return; }
    int editing_srv = edit_key_[0] != 0;
    draw_back(cr, editing_srv ? "Server" : "Servers");
    gray(cr, 0);
    /* bigger text and the keyboard leave no room for the heading or the button; the keyboard has one */
    int tight = SR_KB_TOP < 960 && !(add_type_ == SRV_PLEX && add_last_), ty = tight ? SR_KB_TOP > 700 ? 144 : 116 : 290;
    if (!tight) text(cr, &T_H1, PADX, 232, LEFT, CW, !editing_srv ? "Add a server" : add_last_ ? "Address and account" : "Address");
    double x = PADX, tp = 64, tg = 16;
    if (W < 1000) { tp = 50; tg = 10; }
    for (int t = 0; t < SRV_HELPER && !editing_srv; t++) {
        double w = text_w(&T_BTN, type_short[t]) + tp;
        gray(cr, 0);
        pill(cr, x, ty, w, 84, t == add_type_);
        gray(cr, t == add_type_ ? 0xff : 0);
        text(cr, &T_BTN, x + w / 2, ty + 53, CENTER, 0, type_short[t]);
        hit(x, ty, w, 84, A_SRV_TYPE, t, 1);
        x += w + tg;
    }
    if (add_type_ == SRV_SUBSONIC && !editing_srv && !tight) {
        gray(cr, 0x55);
        text(cr, &T_META, PADX, 420, LEFT, CW, "And other Subsonic servers");
    }

    if (add_type_ == SRV_PLEX && add_last_) {
        static const Style T_CODE = { F_DISPLAY, 200, 0.12, 1 }, T_ADDR = { F_INTER_BOLD, 84, -0.02, 1 };
        double y = 470;
        if (busy && kind == RQ_PLEX_WAIT && pin[0]) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "ON A PHONE OR COMPUTER, GO TO");
            gray(cr, 0);
            text(cr, &T_ADDR, PADX, y + 112, LEFT, CW, "plex.tv/link");
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y + 210, LEFT, CW, "AND TYPE THIS CODE");
            char sp[16];
            snprintf(sp, sizeof sp, "%c %c %c %c", pin[0], pin[1] ? pin[1] : ' ', pin[2] ? pin[2] : ' ', pin[3] ? pin[3] : ' ');
            gray(cr, 0);
            text(cr, &T_CODE, PADX - 6, y + 420, LEFT, CW, sp);
            gray(cr, 0x55);
            text(cr, &T_ROW, PADX, y + 540, LEFT, CW, "Waiting for Plex\xe2\x80\xa6");
            return;
        }
        gray(cr, 0);
        int l = text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT,
                          "Get a code, then type it at plex.tv/link.");
        y += l * 52 + 30;
        const char *label = busy ? "Asking Plex\xe2\x80\xa6" : "Get a code";
        double bw = text_w(&T_BTN, label) + 80;
        gray(cr, busy ? 0xaa : 0);
        pill(cr, PADX, y, bw, 96, 1);
        gray(cr, 0xff);
        text(cr, &T_BTN, PADX + bw / 2, y + 59, CENTER, 0, label);
        if (!busy) hit(PADX, y, bw, 96, A_SRV_PLEX, 0, 1);
        if (!busy && !ok && err[0] && (kind == RQ_PLEX_PIN || kind == RQ_PLEX_WAIT)) {
            gray(cr, 0);
            text_wrap(cr, &T_META, PADX, y + 160, CW, 44, 2, LEFT, err);
        }
        return;
    }

    static const char *labels[3] = { "ADDRESS", "USERNAME", "PASSWORD" };
    const char *hint = add_type_ == SRV_SUBSONIC ? "192.168.1.20:4533" : "192.168.1.20:8096";
    double top = tight ? ty + 92 + (SR_KB_TOP > 700 ? 20 : 0) : editing_srv ? 300 : 450, step = tight ? MIN(124, (SR_KB_TOP - 10 - top) / (add_last_ + 1)) : 124;
    for (int f = 0; f <= add_last_; f++) {
        double fy = top + f * step;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, fy + 26, LEFT, CW, labels[f]);
        char shown[600];
        int editing = f == add_field_, dots = f == 2 && !kb_show_pw_;
        double fw = f == 2 ? CW - 140 : CW;
        if (dots) {   /* dots, not the password */
            size_t n = 0;
            for (const char *p = add_text_[2]; *p && n + 4 < sizeof shown; p++)
                if (((unsigned char)*p & 0xc0) != 0x80) { memcpy(shown + n, "\xe2\x80\xa2", 3); n += 3; }
            shown[n] = 0;
        } else snprintf(shown, sizeof shown, "%s", add_text_[f]);
        gray(cr, 0);
        if (editing) kb_field(cr, &T_SUB, PADX, fy + 84, fw, 1, dots, f == 0 ? hint : f == 2 && editing_srv ? "Unchanged" : "");
        else if (shown[0]) text(cr, &T_SUB, PADX, fy + 84, LEFT, fw, shown);
        else if (f == 0 || (f == 2 && editing_srv)) { gray(cr, 0xaa); text(cr, &T_SUB, PADX, fy + 84, LEFT, fw, f ? "Unchanged" : hint); }
        gray(cr, f == add_field_ ? 0 : 0xaa);
        cairo_rectangle(cr, PADX, fy + 104, CW, f == add_field_ ? 4 : 2);
        cairo_fill(cr);
        hit(PADX, fy, CW, 116, A_SRV_FIELD, f, 0);
        if (f == 2) {
            gray(cr, 0);
            text(cr, &T_BTN, W - PADX, fy + 80, RIGHT, 0, kb_show_pw_ ? "Hide" : "Show");
            hit(W - PADX - 130, fy + 20, 150, 90, A_SRV_SHOW, 0, 0);
        }
    }
    int signing = busy && (kind == RQ_LOGIN || kind == RQ_CHECK);
    const char *label = signing ? (editing_srv ? "Checking\xe2\x80\xa6" : "Signing in\xe2\x80\xa6") : editing_srv ? "Save" : "Sign in";
    double bw = text_w(&T_BTN, label) + 80, by = top + (add_last_ + 1) * step + 16;
    int can = add_text_[0][0] && (!add_last_ || add_text_[1][0]) && !busy;
    int failed = !busy && !ok && err[0] && (kind == RQ_LOGIN || kind == RQ_CHECK);
    if (tight) {
        gray(cr, 0);
        if (signing || failed) text(cr, &T_META, W - PADX, 108, RIGHT, CW - 240, signing ? label : err);
        draw_keys(cr);
        return;
    }
    gray(cr, can || signing ? 0 : 0xaa);
    pill(cr, W - PADX - bw, by, bw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - bw / 2, by + 59, CENTER, 0, label);
    if (can) hit(W - PADX - bw, by, bw, 96, A_SRV_SIGNIN, 0, 1);
    if (failed) {
        gray(cr, 0);
        text_wrap(cr, &T_META, PADX, by + 40, CW - bw - 40, 40, 2, LEFT, err);
    }
    gray(cr, 0);
    draw_keys(cr);
}

#include "ui_server.c"

/* Sign-ins finishing, catalogues landing, downloads completing. */
static int srv_poll(void)
{
    int redraw = 0;
    DownloadStatus d;
    download_status(&d);
    if (d.finished != dl_seen_) { dl_seen_ = d.finished; lib_dirty_ = 1; }
    SyncStatus ss;
    sync_status(&ss);
    if (ss.finished != sync_seen_) {
        sync_seen_ = ss.finished;
        if (!ss.err[0]) lib_dirty_ = 1;
        servers_reload();
        redraw = 1;
    }
    if (srv_saved_ != servers_saved()) { servers_reload(); redraw |= TOP.v == V_SERVERS || on_server_page(); }   /* the player found one's new address */
    redraw |= srv_page_poll();
    if (TOP.v != V_SRV_ADD || !add_sent_) return redraw;
    Browse *b;
    browse_lock(&b);
    if (edit_moving_ && hlp_step_ == 1 && (b->kind == RQ_LINK || (b->kind == RQ_FIND && b->ok && !b->busy))) {
        int i = srv_index(edit_key_);
        HelperFound at = b->at;
        if (i >= 0 && at.id[0] && !strcmp(at.id, srv_[i].uid)) {   /* the same helper elsewhere: its sign-in still holds */
            browse_unlock();
            browse_cancel();
            add_sent_ = 0;
            snprintf(srv_[i].key, sizeof srv_[i].key, "%s", edit_key_);
            snprintf(srv_[i].url, sizeof srv_[i].url, "%s", at.url);
            if (at.away[0]) snprintf(srv_[i].away, sizeof srv_[i].away, "%s", at.away);
            toast(servers_save(srv_, nsrv_) ? "Couldn't save that" : "Saved");
            sync_quiet(&srv_[i]);
            pop();
            servers_reload();
            return 1;
        }
    }
    if (b->kind == RQ_LINK && hlp_step_ == 1) { hlp_step_ = 5; redraw = 1; }
    if (!b->busy && !b->ok && (b->kind == RQ_FIND || b->kind == RQ_LINK)) { add_sent_ = 0; redraw = 1; }
    if (!b->busy && b->ok && b->kind == RQ_FIND) {   /* one at home: it shows a code on the computer */
        snprintf(hlp_url_, sizeof hlp_url_, "%s", b->at.url);
        snprintf(hlp_name_, sizeof hlp_name_, "%s", b->at.name);
        hlp_step_ = 2;
        hlp_code_[0] = 0;
        add_sent_ = 0;
        redraw = 1;
        remote_helper_hello(hlp_url_);
    }
    int done = !b->busy && b->ok && (b->kind == RQ_LOGIN || b->kind == RQ_CHECK || b->kind == RQ_PLEX_WAIT || b->kind == RQ_PLEX_PIN || b->kind == RQ_PAIR || b->kind == RQ_LINK);
    if (!b->busy && !b->ok && b->kind == RQ_PAIR) { hlp_code_[0] = 0; add_sent_ = 0; redraw = 1; }   /* wrong code: type again */
    Server sv = b->srv;
    browse_unlock();
    if (!done) return redraw;
    add_sent_ = 0;
    servers_reload();
    int at = -1, was = srv_index(edit_key_);
    if (was >= 0 && ((sv.type == SRV_HELPER && sv.uid[0] && srv_[was].uid[0] && strcmp(sv.uid, srv_[was].uid)) ||
                     (sv.type == SRV_PLEX && sv.salt[0] && srv_[was].salt[0] && strcmp(sv.salt, srv_[was].salt))))
        was = -1;   /* signed in to another one: that is a new server, the old one stays as it is */
    for (int i = 0; i < nsrv_; i++)
        if ((!strcmp(srv_[i].url, sv.url) && !strcmp(srv_[i].user, sv.user)) ||
            (sv.type == SRV_HELPER && srv_[i].type == SRV_HELPER && sv.uid[0] && !strcmp(srv_[i].uid, sv.uid))) at = i;
    if (was >= 0 && at >= 0 && at != was) { toast("%s already has that address", srv_[at].name); return 1; }
    if (was >= 0) at = was;
    char key[12];
    if (at >= 0) {   /* a known one: its songs on the Kindle and its choices stay */
        const Server *o = &srv_[at];
        remote_server_key(o, key);
        snprintf(sv.key, sizeof sv.key, "%s", key);
        snprintf(sv.name, sizeof sv.name, "%s", o->name);
        snprintf(sv.dir, sizeof sv.dir, "%s", o->dir);
        sv.off = o->off; sv.rate = o->rate; sv.every = o->every;
        if (sv.type == SRV_PLEX) snprintf(sv.uid, sizeof sv.uid, "%s", o->uid);   /* the chosen library */
        if (sv.type == SRV_PLEX || !strcmp(sv.user, o->user)) {
            snprintf(sv.lib, sizeof sv.lib, "%s", o->lib);
            snprintf(sv.libname, sizeof sv.libname, "%s", o->libname);
        }
        if (!sv.away[0]) snprintf(sv.away, sizeof sv.away, "%s", o->away);
    } else if (remote_server_key(&sv, key), srv_index(key) >= 0)   /* taken by one that has moved since */
        snprintf(sv.key, sizeof sv.key, "%08x", (unsigned)(strtoul(key, NULL, 16) ^ (unsigned long)time(NULL)));
    if (at < 0 && nsrv_ >= MAX_SERVERS) { toast("Remove a server first"); return 1; }
    if (at < 0) at = nsrv_++;
    srv_[at] = sv;
    if (servers_save(srv_, nsrv_)) toast("Couldn't save the server");
    else if (edit_key_[0]) toast("Saved");
    else toast(sv.type == SRV_HELPER ? "Connected to %s" : "Signed in to %s", sv.name);
    if (!sv.off) sync_start(&sv);
    pop();
    servers_reload();
    return 1;
}

static enum Present srv_act(Hit *h, int x)
{
    switch (h->act) {
    case A_SRV_SYNC: sync_start(&srv_[h->arg]); return P_UPDATE;
    case A_SRV_ONOFF: return srv_onoff(h->arg);
    case A_SRV_MORE: open_server(h->arg); return P_NAV;
    case A_SRV_ADD: open_add_server(); return P_NAV;
    case A_SRV_TYPE: add_type_ = h->arg; browse_cancel(); return P_UPDATE;
    case A_SRV_FIELD:
        kb_alt_[0] = 0;
        if (add_field_ == h->arg) { kb_caret_to(x); return P_FAST; }
        add_field_ = h->arg; kb_shift = 0; kb_sym = 0;
        return P_UPDATE;
    case A_SRV_SHOW: kb_show_pw_ = !kb_show_pw_; return P_UPDATE;
    case A_SRV_SIGNIN: {
        Server sv = { .type = add_type_ };
        int i = srv_index(edit_key_), same = 0;
        if (i >= 0) {
            sv = srv_[i];
            same = !add_last_ || (!add_text_[2][0] && !strcmp(sv.user, add_text_[1]));   /* the sign-in it has will do */
        }
        snprintf(sv.url, sizeof sv.url, "%s", add_text_[0]);
        if (add_last_) snprintf(sv.user, sizeof sv.user, "%s", add_text_[1]);
        if (same) browse_check(&sv); else browse_login(&sv, add_text_[2]);
        add_sent_ = 1;
        return P_UPDATE;
    }
    case A_SRV_PLEX: browse_plex(); add_sent_ = 1; return P_UPDATE;
    case A_HLP_OPEN:
        open_add_server();
        add_type_ = SRV_HELPER;
        hlp_step_ = 0;
        hlp_code_[0] = 0;
        browse_discover();
        return P_NAV;
    case A_SRV_WIFI: net_turn_on(); return P_UPDATE;
    case A_HLP_SCAN: browse_discover(); return P_UPDATE;
    case A_HLP_PHONE:
        if (!(TOP.v == V_SRV_ADD && add_type_ == SRV_HELPER && hlp_step_ == 4)) {
            open_add_server();
            add_type_ = SRV_HELPER;
            hlp_step_ = 4;
        }
        local_helper_share(1);
        return P_NAV;
    case A_HLP_LOCAL: browse_cancel(); hlp_step_ = 3; browse_pair("local", ""); add_sent_ = 1; return P_NAV;
    case A_HLP_TYPE: hlp_step_ = 1; add_field_ = 0; kb_shift = 0; kb_sym = 0; return P_NAV;
    case A_HLP_NEXT:
        hlp_step_ = 1;
        browse_find(add_text_[0]);
        add_sent_ = 1;
        return P_UPDATE;
    case A_HLP_PICK: {
        Browse *b;
        browse_lock(&b);
        if (h->arg < b->nfound) {
            snprintf(hlp_url_, sizeof hlp_url_, "%s", b->found[h->arg].url);
            snprintf(hlp_name_, sizeof hlp_name_, "%s", b->found[h->arg].name);
        }
        browse_unlock();
        browse_cancel();
        hlp_step_ = 2;
        hlp_code_[0] = 0;
        remote_helper_hello(hlp_url_);
        return P_NAV;
    }
    case A_HLP_DIGIT: {
        size_t n = strlen(hlp_code_);
        if (h->arg < 0) { if (n) hlp_code_[n - 1] = 0; return P_FAST; }
        if (n < 6) { hlp_code_[n] = (char)('0' + h->arg); hlp_code_[n + 1] = 0; }
        if (strlen(hlp_code_) == 6) { browse_pair(hlp_url_, hlp_code_); add_sent_ = 1; return P_UPDATE; }
        return P_FAST;
    }
    }
    return -1;
}

/* Keep offline: an album that is only on a server goes into the music folder. */
static enum Present keep_offline(int album)
{
    Album *al = &lib->albums[album];
    const Track *t = NULL;
    for (int k = 0; k < al->ntracks && !t; k++) if (lib->tracks[al->tracks[k]].ralbum) t = &lib->tracks[al->tracks[k]];
    char key[12], id[100];
    Server sv;
    if (!t || remote_parse_path(t->path, key, id, sizeof id) || remote_server_for(key, &sv)) {
        toast("That server isn't set up any more");
        return P_UPDATE;
    }
    RAlbum ra = { 0 };
    snprintf(ra.id, sizeof ra.id, "%s", t->ralbum);
    snprintf(ra.title, sizeof ra.title, "%s", al->title);
    snprintf(ra.artist, sizeof ra.artist, "%s", al->artist);
    ra.year = al->year;
    if (download_queued(&sv, &ra)) toast("Already downloading");
    else { download_album(&sv, &ra); toast("Downloading %s", al->title); }
    return P_UPDATE;
}

/* ===================================================================== */
/* Upload over Wi-Fi                                                       */
/* ===================================================================== */

static int upload_failed_;
static void open_upload(void)
{
    upload_failed_ = upload_start(cfg.upload_port, cfg.upload_code) != 0;
    upload_dirty_ = 0;
    push(V_UPLOAD, 0);
}

/* A backup or an update came from the phone: show it, with its button. */
static int backup_arrived(void)
{
    if (upload_take_update()) {
        UploadStatus u;
        upload_status(&u);
        if (u.files_done > 1 || u.current[0]) {   /* leaving would cut off the songs still coming */
            toast("The update is here. Install it in Settings, About");
            return 1;
        }
        pop();
        open_settings_page(PG_ABOUT);
        toast("The update is here. Tap Install");
        return 1;
    }
    if (!upload_take_backup()) return 0;
    pop();
    if (TOP.v != V_SETTINGS || TOP.id != PG_BACKUP) open_settings_page(PG_BACKUP);
    else backups_reload();
    toast("Backup added. Tap Restore to use it");
    return 1;
}

static void draw_upload(cairo_t *cr)
{
    UploadStatus u;
    upload_status(&u);
    if (u.changed) upload_dirty_ = 1;
    draw_back(cr, depth_ > 1 && stack_[depth_ - 2].v == V_SETTINGS ? "Settings" : "Library");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Upload over Wi-Fi");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 290, LEFT, CW, "Keep this screen open.");

    double y = 400;
    if (upload_failed_ || !u.running) {
        gray(cr, 0);
        text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT, "Couldn't start. Try again in a moment.");
    } else if (!u.ip[0]) {
        gray(cr, 0);
        text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT, "Wi-Fi is off. Turn it on, then open this again.");
    } else {
        static const Style T_ADDR = { F_INTER_BOLD, 84, -0.02, 1 }, T_CODE = { F_DISPLAY, 200, 0.12, 1 };
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, W < 1000 ? "1  ON THE SAME WI-FI, TYPE" : "1  ON A PHONE OR COMPUTER ON THIS WI-FI, TYPE ALL OF");
        char addr[96];
        snprintf(addr, sizeof addr, "%s:%d", u.ip, u.port);
        /* "http://" in full: phone browsers try https first for a bare
         * address, and this little server only speaks http */
        static const Style T_ADDR_SM = { F_INTER_BOLD, 66, -0.02, 1 }, T_ADDR_XS = { F_INTER_BOLD, 50, -0.02, 1 };
        const Style *as = text_w(&T_ADDR, "http://") + text_w(&T_ADDR, addr) > CW ? &T_ADDR_SM : &T_ADDR;
        if (text_w(as, "http://") + text_w(as, addr) > CW) as = &T_ADDR_XS;
        gray(cr, 0x88);
        double sw = text(cr, as, PADX, y + 112, LEFT, 0, "http://");
        gray(cr, 0);
        text(cr, as, PADX + sw, y + 112, LEFT, CW - sw, addr);
        y += 210;
        if (u.code[0]) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "2  THEN TYPE THIS CODE");
            char sp[16];
            snprintf(sp, sizeof sp, "%c %c %c %c", u.code[0], u.code[1], u.code[2], u.code[3]);
            gray(cr, 0);
            text(cr, &T_CODE, PADX - 6, y + 210, LEFT, CW, sp);
            y += 280;
        } else {
            gray(cr, 0x55);
            text_wrap(cr, &T_META, PADX, y, CW, 44, 2, LEFT, "Anyone on this Wi-Fi can upload while this is open.");
            y += 120;
        }
        /* what is happening */
        y += 20;
        cairo_rectangle(cr, PADX, y, CW, 2); gray(cr, 0xdd); cairo_fill(cr);
        y += 80;
        char line[400];
        if (u.bad_codes >= 10) {
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW, "Too many wrong codes");
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX, y + 44, LEFT, CW, "Blocked. Close this screen and open it again.");
        } else if (u.current[0] && u.cur_total > 0) {
            int pct = (int)(u.cur_done * 100 / u.cur_total);
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW - 120, u.current);
            text(cr, &T_TIME, W - PADX, y, RIGHT, 0, (snprintf(line, sizeof line, "%d%%", pct / 5 * 5), line));
            gray(cr, 0xdd); cairo_rectangle(cr, PADX, y + 30, CW, 8); cairo_fill(cr);
            gray(cr, 0); cairo_rectangle(cr, PADX, y + 30, CW * (pct / 5 * 5) / 100.0, 8); cairo_fill(cr);
            if (u.files_done) {
                snprintf(line, sizeof line, "%d file%s added so far", u.files_done, u.files_done == 1 ? "" : "s");
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX, y + 88, LEFT, CW, line);
            }
        } else if (u.files_done) {
            snprintf(line, sizeof line, "%d file%s added", u.files_done, u.files_done == 1 ? "" : "s");
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW, line);
            gray(cr, 0x55);
            snprintf(line, sizeof line, "Last: %s", u.last);
            text(cr, &T_ROW_SUB, PADX, y + 44, LEFT, CW, line);
        } else {
            gray(cr, 0x55);
            text(cr, &T_ROW, PADX, y, LEFT, CW, u.clients ? "Waiting for files\xe2\x80\xa6" : "Waiting for a browser\xe2\x80\xa6");
        }
    }
    double dw = 80 + text_w(&T_BTN, "Done");
    gray(cr, 0);
    pill(cr, W - PADX - dw, H - 180, dw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - dw / 2, H - 180 + 59, CENTER, 0, "Done");
    hit(W - PADX - dw, H - 180, dw, 96, A_BACK, 0, 1);
}
