/* Settings pages, and the quick panel with light, Wi-Fi and Bluetooth.
 * Included by ui.c. */
/* ===================================================================== */
/* Settings                                                                */
/* ===================================================================== */

enum { PG_ROOT, PG_LIBRARY, PG_SOUND, PG_PLAYBACK, PG_DISPLAY, PG_ADD, PG_STORAGE, PG_SPOTIFY, PG_SCROBBLE, PG_BACKUP, PG_BUTTONS, PG_ABOUT, NPAGES,
       PG_SERVER = NPAGES, PG_SRV_OPTS };   /* one media server, and a helper's own settings */
static const char *const page_names[NPAGES] = { "Settings", "Library", "Sound", "Playback", "Display", "Add music",
                                                "Storage", "Spotify Connect", "Scrobbling", "Backup", "Headphone buttons",
                                                "About & reset" };
static const char *const text_names_[TEXT_SIZES] = { "Normal", "Large", "Larger", "Largest" };

static const char *const button_names_[HB_N] = { "Play button", "Play button twice", "Next button", "Previous button" };
static const char *const action_names_[HA_N] = { "Same as music", "Nothing", "Play or pause", "Next song", "Previous song", "Skip forward",
                                                 "Skip back", "Louder", "Quieter", "Shuffle on or off", "Add a bookmark", "Sleep timer" };
static void ic_skip_next_(cairo_t *cr, Icon ic) { ic_skip(cr, ic, 1); }
static int button_edit_;   /* the row whose list is open: HB_N a context */

typedef struct {
    int header; const char *label; char sub[160]; char value[64];
    int toggle, on, id, arg, stepper, eqblock, balblock;
    const char *button;   /* a small pill instead of the chevron: the row acts, it doesn't open */
    void (*icon)(cairo_t *, Icon);   /* settings home: a picture for each page; others get row_icon() */
} SRow;
static int srv_rows(int page, SRow *r);
static int ahead_rows(SRow *r)
{
    SRow a = { .label = "Songs to get ahead", .id = SET_AHEAD }, c = { .label = "While charging", .id = SET_AHEAD_CHARGING };
    if (cfg.ahead) snprintf(a.value, sizeof a.value, "%d", cfg.ahead); else snprintf(a.value, sizeof a.value, "None");
    snprintf(a.sub, sizeof a.sub, "%s", cfg.ahead ? "So the next ones start at once" : "Songs may take a while to start");
    if (cfg.ahead_charging > cfg.ahead) snprintf(c.value, sizeof c.value, "%d", cfg.ahead_charging); else snprintf(c.value, sizeof c.value, "The same");
    snprintf(c.sub, sizeof c.sub, "Getting more now saves battery later");
    r[0] = a; r[1] = c;
    return 2;
}
static const char *srv_page_name(void);
static IconFn srv_row_icon(int id);
static enum Present srv_set(int id, int arg);
static void srv_choice(int id);
static enum Present srv_choice_set(int id, int v);
static int srv_named(void);

static long long st_music_, st_free_, st_cache_, st_art_, st_pods_;   /* Storage page sizes, measured on opening it */
static int confirm_id_;
static double confirm_at_;

/* Backups (backup.c), read when their page opens. */
#define BACKUPS_SHOWN 20
static int tags_busy(void);
static Backup backups_[BACKUPS_SHOWN];
static int nbackups_, backup_signins_;
static void backups_reload(void) { nbackups_ = backup_list(backups_, BACKUPS_SHOWN); }
static const char *backup_label(int i)
{
    static char l[BACKUPS_SHOWN][80];
    char when[48] = "";
    time_t t = backups_[i].made;
    struct tm tm;
    if (t && localtime_r(&t, &tm)) strftime(when, sizeof when, "%d %B %Y, %H:%M", &tm);
    int was = !strncmp(backups_[i].name, "Before restoring", 16);
    snprintf(l[i], sizeof l[i], "%s%s", was ? "Before restoring, " : "", when[0] == '0' ? when + 1 : when);
    return l[i];
}

static long long du(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    long long sum = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        sum += S_ISDIR(st.st_mode) ? du(p) : (long long)st.st_size;
    }
    closedir(d);
    return sum;
}
static void measure_storage(void)
{
    st_music_ = du(MUSIC_DIR);
    st_cache_ = du(REMOTE_DIR "/cache");
    st_art_ = du(ART_DIR) + du(REMOTE_DIR "/covers");
    st_pods_ = pod_storage();
    struct statvfs v;
    st_free_ = statvfs(MUSIC_DIR, &v) ? 0 : (long long)v.f_bavail * v.f_frsize;
}
static void fmt_size(char *out, size_t cap, long long b)
{
    if (b >= 1LL << 30) snprintf(out, cap, "%.1f GB", b / 1073741824.0);
    else if (b >= 1 << 20) snprintf(out, cap, "%.0f MB", b / 1048576.0);
    else snprintf(out, cap, "%lld KB", b >> 10);
}

static int settings_rows(int page, SRow *r)
{
    if (page >= NPAGES) return srv_rows(page, r);
    int n = 0;
    char a[64], b[64];
    if (page == PG_ROOT) {
        static const char *subs[NPAGES] = { 0, "Tabs, covers, scanning", "Equalizer, presets, balance, mono, headphones",
                                            "Crossfade, levelling, resuming, podcasts", "Theme, text size, status bar, sleep",
                                            "Wi-Fi upload, media servers", "Space used, caches, history, backup",
                                            "Play here from the Spotify app",
                                            "ListenBrainz and Last.fm", 0, 0, "Version, licences, start over" };
        for (int pg = 1; pg < NPAGES; pg++) {
            if (pg == PG_BUTTONS) continue;   /* a row of Playback */
            if (pg == PG_BACKUP) continue;   /* a row of Storage: the list fills one page */
            static void (*const icons[NPAGES])(cairo_t *, Icon) = { 0, ic_library, ic_sliders, ic_play_circle, ic_contrast,
                                                                     ic_download, ic_storage, ic_spotify, ic_bars, 0, 0, ic_info };
            SRow x = { .label = page_names[pg], .id = SET_PAGE, .arg = pg, .icon = icons[pg] };
            snprintf(x.sub, sizeof x.sub, "%s", subs[pg]);
            r[n++] = x;
        }
        return n;
    }
    if (page == PG_LIBRARY) {
        r[n++] = (SRow){ .header = 1, .label = "TABS" };
        for (int k = 0; k < NTABS; k++) {
            int t = tab_order[k];
            SRow x = { .label = tab_names[t], .toggle = 1, .on = !!(cfg.tabs & (1u << t)), .id = SET_TAB, .arg = t };
            if (t == TAB_RECENT) snprintf(x.sub, sizeof x.sub, "Continue listening, recently played, suggestions");
            if (t == TAB_PODCASTS) snprintf(x.sub, sizeof x.sub, "Shows you subscribe to");
            if (t == TAB_RADIO) snprintf(x.sub, sizeof x.sub, "Internet radio stations");
            r[n++] = x;
        }
        r[n++] = (SRow){ .header = 1, .label = "OPENING" };
        SRow st = { .label = "Library opens on", .id = SET_START_TAB };
        snprintf(st.value, sizeof st.value, "%s", tab_names[cfg.start_tab]);
        r[n++] = st;
        SRow sv = { .label = "Now Playing first", .toggle = 1, .on = cfg.start_view == START_NOW, .id = SET_START_VIEW };
        snprintf(sv.sub, sizeof sv.sub, "If music is playing when Sleeve opens");
        r[n++] = sv;
        r[n++] = (SRow){ .header = 1, .label = "COVERS AND LYRICS" };
        SRow ll = { .label = "Get missing lyrics", .toggle = 1, .on = cfg.lookup_lyrics, .id = SET_LOOKUP_LYRICS };
        snprintf(ll.sub, sizeof ll.sub, "As songs play. Sends their names to LRCLIB");
        r[n++] = ll;
        SRow lk = { .label = "Get missing covers", .toggle = 1, .on = cfg.lookup, .id = SET_LOOKUP };
        snprintf(lk.sub, sizeof lk.sub, "As songs play. Sends album names to Apple");
        r[n++] = lk;
        SRow fc = { .label = "Covers for every album", .id = SET_FIND_COVERS, .button = "Find" };
        snprintf(fc.sub, sizeof fc.sub, "About 20 a minute");
        r[n++] = fc;
        r[n++] = (SRow){ .header = 1, .label = "SCANNING" };
        SRow ml = { .label = "Skip short files", .id = SET_MINLEN };
        if (cfg.min_len) snprintf(ml.value, sizeof ml.value, "Under %d s", cfg.min_len); else snprintf(ml.value, sizeof ml.value, "Off");
        snprintf(ml.sub, sizeof ml.sub, "Hides jingles and sound effects");
        r[n++] = ml;
        SRow rt = { .label = "Read every file again", .id = SET_RETAG, .button = "Read" };
        snprintf(rt.sub, sizeof rt.sub, "After editing tags on a computer");
        r[n++] = rt;
        return n;
    }
    if (page == PG_SOUND) {
        r[n++] = (SRow){ .header = 1, .label = "EQUALIZER", .id = SET_SOUND_RESET, .button = "Reset sound" };
        r[n++] = (SRow){ .eqblock = 1 };
        SRow pr = { .label = "Preset", .id = SET_PRESET };
        preset_now(pr.value, sizeof pr.value);
        r[n++] = pr;
        SRow ed = { .label = "Edit the bands", .id = SET_EQ_EDIT };
        snprintf(ed.sub, sizeof ed.sub, "Move, shape, add or load them");
        r[n++] = ed;
        SRow am = { .label = "Preamp", .id = SET_EQ_PRE };
        snprintf(am.sub, sizeof am.sub, "Makes room for what the equalizer boosts");
        if (cfg.eq_pre == EQ_PRE_AUTO) snprintf(am.value, sizeof am.value, "Automatic");
        else snprintf(am.value, sizeof am.value, "%g dB", cfg.eq_pre / 10.0);
        r[n++] = am;
        r[n++] = (SRow){ .header = 1, .label = "BALANCE", .id = SET_BAL_RESET, .button = "Centre" };
        r[n++] = (SRow){ .balblock = 1 };
        SRow mo = { .label = "Mono", .toggle = 1, .on = cfg.mono, .id = SET_MONO };
        snprintf(mo.sub, sizeof mo.sub, "Both ears hear everything");
        r[n++] = mo;
        SRow ow = { .label = "Own sound for these headphones", .toggle = 1, .on = S.sdev[0] != 0, .id = SET_OWN_SOUND };
        if (S.sdev[0]) snprintf(ow.sub, sizeof ow.sub, "Comes on with %s", S.sdev);
        else if (S.bt[0]) snprintf(ow.sub, sizeof ow.sub, "%s uses the same sound as the rest", S.bt);
        else snprintf(ow.sub, sizeof ow.sub, "Connect headphones first");
        r[n++] = ow;
        return n;
    }
    if (page == PG_PLAYBACK) {
        SRow cf = { .label = "Crossfade", .id = SET_CROSSFADE };
        if (cfg.crossfade) snprintf(cf.value, sizeof cf.value, "%d s", cfg.crossfade); else snprintf(cf.value, sizeof cf.value, "Off");
        snprintf(cf.sub, sizeof cf.sub, "%s", cfg.crossfade ? "Songs fade into each other" : "Albums play without gaps");
        r[n++] = cf;
        SRow lv = { .label = "Volume levelling", .id = SET_LEVEL };
        static const char *lvl[] = { "Off", "By track", "By album" };
        snprintf(lv.value, sizeof lv.value, "%s", lvl[cfg.levelling]);
        snprintf(lv.sub, sizeof lv.sub, "%s", cfg.levelling == RG_OFF ? "Uses ReplayGain tags when on"
                                            : cfg.levelling == RG_TRACK ? "Every song at the same loudness"
                                                                        : "Albums keep their quiet parts");
        r[n++] = lv;
        SRow rs = { .label = "Remember my place", .toggle = 1, .on = cfg.resume, .id = SET_RESUME };
        snprintf(rs.sub, sizeof rs.sub, "In long files and podcasts");
        r[n++] = rs;
        SRow hb = { .label = "Headphone buttons", .id = SET_PAGE, .arg = PG_BUTTONS, .icon = ic_headphones };
        snprintf(hb.sub, sizeof hb.sub, "Choose what each one does");
        r[n++] = hb;
        r[n++] = (SRow){ .header = 1, .label = "PODCASTS" };
        SRow pa = { .label = "Download new episodes", .toggle = 1, .on = cfg.pod_autodl, .id = SET_POD_AUTODL };
        snprintf(pa.sub, sizeof pa.sub, "The latest of each show");
        r[n++] = pa;
        SRow pd = { .label = "Delete after playing", .toggle = 1, .on = cfg.pod_delete_played, .id = SET_POD_DELETE };
        snprintf(pd.sub, sizeof pd.sub, "Once heard to the end");
        r[n++] = pd;
        SRow sp = { .label = "Playback speed", .id = SET_POD_SPEED };
        snprintf(sp.sub, sizeof sp.sub, "Audiobooks keep their own");
        fmt_speed(sp.value, sizeof sp.value, cfg.pod_speed);
        r[n++] = sp;
        SRow pb = { .label = "Skip back", .id = SET_POD_BACK };
        snprintf(pb.value, sizeof pb.value, "%d s", cfg.pod_skip_back);
        r[n++] = pb;
        SRow pf = { .label = "Skip forward", .id = SET_POD_FWD };
        snprintf(pf.value, sizeof pf.value, "%d s", cfg.pod_skip_fwd);
        r[n++] = pf;
        return n;
    }
    if (page == PG_BUTTONS) {
        for (int c = 0; c < 2; c++) {
            r[n++] = (SRow){ .header = 1, .label = c ? "PODCASTS AND AUDIOBOOKS" : "MUSIC" };
            for (int b = 0; b < HB_N; b++) {
                SRow bt = { .label = button_names_[b], .id = SET_BUTTON, .arg = c * HB_N + b };
                snprintf(bt.value, sizeof bt.value, "%s", action_names_[cfg.button[c][b]]);
                if (!c && b == HB_PLAY2) snprintf(bt.sub, sizeof bt.sub, "%s", cfg.button[0][b] == HA_NONE ? "Off: one press acts at once"
                                                                                                          : "One press now waits for a second");
                r[n++] = bt;
            }
        }
        return n;
    }
    if (page == PG_SPOTIFY) {
        SRow on = { .label = "Show this Kindle in Spotify", .toggle = 1, .on = cfg.spotify, .id = SET_SPOTIFY };
        snprintf(on.sub, sizeof on.sub, "Shows up as Kindle on the same Wi-Fi");
        r[n++] = on;
        if (cfg.spotify) {
            SRow st = { .label = "Status" };
            switch (S.spot) {
            case CONNECT_MISSING: snprintf(st.sub, sizeof st.sub, "Files missing. Install Sleeve again."); break;
            case CONNECT_NO_WIFI: snprintf(st.sub, sizeof st.sub, "Waiting for Wi-Fi"); break;
            case CONNECT_WAITING: snprintf(st.sub, sizeof st.sub, "Ready. Pick Kindle in the Spotify app"); break;
            case CONNECT_ONLINE: snprintf(st.sub, sizeof st.sub, "%s", now_kind() == NK_SPOT ? "Playing from Spotify" : "Ready. Pick Kindle in the Spotify app"); break;
            case CONNECT_OFFLINE: snprintf(st.sub, sizeof st.sub, "Can't reach Spotify. Trying again"); break;
            default: snprintf(st.sub, sizeof st.sub, "Starting\xe2\x80\xa6");
            }
            r[n++] = st;
        }
        SRow ra = { .label = "Sound quality", .id = SET_SPOT_RATE };
        snprintf(ra.value, sizeof ra.value, "%d kbps", cfg.spotify_rate);
        r[n++] = ra;
        if (!access(SPOTIFY_DIR "/credentials.json", F_OK)) {
            SRow ac = { .label = "Spotify account", .id = SET_SPOT_FORGET, .button = "Forget" };
            if (S.suser[0]) snprintf(ac.sub, sizeof ac.sub, "Signed in as %s", S.suser);
            else snprintf(ac.sub, sizeof ac.sub, "Signed in");
            r[n++] = ac;
        }
        r[n++] = (SRow){ .header = 1, .label = "GOOD TO KNOW" };
        SRow pr = { .label = "Needs Spotify Premium" };
        snprintf(pr.sub, sizeof pr.sub, "Free accounts won't work");
        r[n++] = pr;
        SRow wh = { .label = "Who can play here" };
        snprintf(wh.sub, sizeof wh.sub, "Anyone on this Wi-Fi with Premium");
        r[n++] = wh;
        SRow wn = { .label = "When it shows up" };
        snprintf(wn.sub, sizeof wn.sub, "While Sleeve is open, and 15 minutes after");
        r[n++] = wn;
        return n;
    }
    if (page == PG_SCROBBLE) {
        ScrobbleCfg sc;
        scrobble_cfg_load(&sc);
        ScrobbleStatus ss;
        scrobble_status(&ss);
        SRow lb = { .label = "ListenBrainz" };
        if (sc.lb_token[0]) { snprintf(lb.sub, sizeof lb.sub, "Connected as %s", sc.lb_user); lb.id = SET_SCROB_LB_OFF; lb.button = "Disconnect"; }
        else snprintf(lb.sub, sizeof lb.sub, "%s", ss.err_lb[0] ? ss.err_lb : "Not connected");
        r[n++] = lb;
        SRow lf = { .label = "Last.fm" };
        if (sc.lfm_sk[0]) { snprintf(lf.sub, sizeof lf.sub, "Connected as %s", sc.lfm_user); lf.id = SET_SCROB_LFM_OFF; lf.button = "Disconnect"; }
        else snprintf(lf.sub, sizeof lf.sub, "%s", ss.err_lfm[0] ? ss.err_lfm : "Not connected");
        r[n++] = lf;
        SRow co = { .label = "Connect an account", .id = SET_UPLOAD };
        snprintf(co.sub, sizeof co.sub, "Sign in from a phone");
        r[n++] = co;
        r[n++] = (SRow){ .header = 1, .label = "SENDING" };
        SRow pz = { .label = "Pause scrobbling", .toggle = 1, .on = sc.off, .id = SET_SCROB_PAUSE };
        snprintf(pz.sub, sizeof pz.sub, "Plays aren't sent");
        r[n++] = pz;
        SRow st = { .label = "Plays sent" };
        int waiting = MAX(ss.queued_lb, ss.queued_lfm);
        if (waiting) snprintf(st.sub, sizeof st.sub, "%d sent \xc2\xb7 %d waiting for Wi-Fi", ss.sent, waiting);
        else snprintf(st.sub, sizeof st.sub, "%d sent", ss.sent);
        r[n++] = st;
        SRow nv = { .label = "Subsonic servers" };
        snprintf(nv.sub, sizeof nv.sub, "Plays count there too");
        r[n++] = nv;
        return n;
    }
    if (page == PG_DISPLAY) {
        SRow th = { .label = "Theme", .id = SET_THEME };
        snprintf(th.value, sizeof th.value, "%s", cfg.theme == THEME_DARK ? "Dark" : "Light");
        r[n++] = th;
        SRow tx = { .label = "Text size", .id = SET_TEXT };
        snprintf(tx.value, sizeof tx.value, "%s", text_names_[cfg.text_size]);
        r[n++] = tx;
        SRow sb = { .label = "Status bar", .toggle = 1, .on = cfg.status_bar, .id = SET_STATUS_BAR };
        snprintf(sb.sub, sizeof sb.sub, "Time, Wi-Fi, Bluetooth, battery");
        r[n++] = sb;
        SRow to = { .label = "Screen sleeps after", .id = SET_TIMEOUT };
        if (cfg.screen_timeout) snprintf(to.value, sizeof to.value, "%d min", cfg.screen_timeout); else snprintf(to.value, sizeof to.value, "Never");
        snprintf(to.sub, sizeof to.sub, "Music keeps playing. Tap to wake.");
        r[n++] = to;
        r[n++] = (SRow){ .header = 1, .label = "BATTERY" };
        SRow is = { .label = "Sleep when nothing plays", .id = SET_IDLE_SLEEP };
        if (cfg.idle_sleep) snprintf(is.value, sizeof is.value, "%d min", cfg.idle_sleep); else snprintf(is.value, sizeof is.value, "Never");
        snprintf(is.sub, sizeof is.sub, "The power button wakes it");
        r[n++] = is;
        SRow pr = { .label = "Now Playing clock", .id = SET_PROGRESS };
        static const char *rates[] = { "Every second", "Every 10 s", "Per song" };
        snprintf(pr.value, sizeof pr.value, "%s", rates[cfg.progress_rate]);
        snprintf(pr.sub, sizeof pr.sub, "Fewer screen updates save battery");
        r[n++] = pr;
        return n;
    }
    if (page == PG_ADD) {
        SRow up = { .label = "Upload over Wi-Fi", .id = SET_UPLOAD };
        snprintf(up.sub, sizeof up.sub, "From a phone or computer");
        r[n++] = up;
        SRow uc = { .label = "Ask for a code", .toggle = 1, .on = cfg.upload_code, .id = SET_UPLOAD_CODE };
        snprintf(uc.sub, sizeof uc.sub, "%s", cfg.upload_code ? "Typed in the browser"
                                                             : "Anyone on your Wi-Fi can upload");
        r[n++] = uc;
        SRow ms = { .label = "Media servers", .id = SET_SERVERS };
        snprintf(ms.sub, sizeof ms.sub, "Jellyfin, Emby, Plex, Subsonic, Sleeve Helper");
        r[n++] = ms;
        return n;
    }
    if (page == PG_STORAGE) {
        SRow mu = { .label = "Music folder" };
        fmt_size(a, sizeof a, st_music_);
        fmt_size(b, sizeof b, st_free_);
        snprintf(mu.sub, sizeof mu.sub, "%s of music \xc2\xb7 %s free on the Kindle", a, b);
        r[n++] = mu;
        r[n++] = (SRow){ .header = 1, .label = "CACHES" };
        SRow sc = { .label = "Server songs kept", .id = SET_CLEAR_CACHE, .button = "Clear" };
        fmt_size(a, sizeof a, st_cache_);
        snprintf(sc.sub, sizeof sc.sub, "%s, plays without Wi-Fi", a);
        r[n++] = sc;
        SRow cl = { .label = "Keep at most", .id = SET_CACHE_GB };
        snprintf(cl.value, sizeof cl.value, "%d GB", cfg.cache_gb);
        snprintf(cl.sub, sizeof cl.sub, "Oldest songs go first");
        r[n++] = cl;
        n += ahead_rows(r + n);
        SRow ar = { .label = "Album art", .id = SET_CLEAR_ART, .button = "Clear" };
        fmt_size(a, sizeof a, st_art_);
        snprintf(ar.sub, sizeof ar.sub, "%s", a);
        r[n++] = ar;
        SRow pe = { .label = "Podcast episodes", .id = SET_CLEAR_PODS, .button = "Clear" };
        fmt_size(a, sizeof a, st_pods_);
        snprintf(pe.sub, sizeof pe.sub, "%s downloaded", a);
        r[n++] = pe;
        r[n++] = (SRow){ .header = 1, .label = "HISTORY AND BACKUP" };
        SRow hi = { .label = "Playback history", .id = SET_CLEAR_HISTORY, .button = "Clear" };
        snprintf(hi.sub, sizeof hi.sub, "Play counts and places in books");
        r[n++] = hi;
        SRow bk = { .label = "Backup", .id = SET_PAGE, .arg = PG_BACKUP, .icon = ic_doc };
        snprintf(bk.sub, sizeof bk.sub, "Keep your settings, or bring them back");
        r[n++] = bk;
        return n;
    }
    if (page == PG_BACKUP) {
        SRow mk = { .label = "Back up now", .id = SET_BACKUP, .button = "Back up" };
        snprintf(mk.sub, sizeof mk.sub, "Settings, favourites, playlists, history, podcasts");
        r[n++] = mk;
        SRow si = { .label = "Include sign-ins", .toggle = 1, .on = backup_signins_, .id = SET_BACKUP_SIGNINS };
        snprintf(si.sub, sizeof si.sub, "Server passwords, readable by anyone with the file");
        r[n++] = si;
        r[n++] = (SRow){ .header = 1, .label = "RESTORE" };
        for (int i = 0; i < nbackups_; i++) {
            SRow b1 = { .id = SET_RESTORE, .arg = i, .button = "Restore" };
            b1.label = backup_label(i);
            fmt_size(a, sizeof a, backups_[i].size);
            snprintf(b1.sub, sizeof b1.sub, "%s%s", a, backups_[i].signins ? ", with sign-ins" : "");
            r[n++] = b1;
        }
        SRow wh = { .label = nbackups_ ? "Where they are" : "No backups yet" };
        snprintf(wh.sub, sizeof wh.sub, "Sleeve backups folder, or the Wi-Fi upload page");
        r[n++] = wh;
        return n;
    }
    SRow ab = { .label = "Sleeve " SLEEVE_VERSION };
    snprintf(ab.sub, sizeof ab.sub, "A music player for Kindle");
    r[n++] = ab;
    update_look();
    if (upd_zip_[0]) {
        static char ul[40];
        snprintf(ul, sizeof ul, "Update to %s", upd_ver_);
        SRow up = { .label = ul, .id = SET_UPDATE, .button = "Install" };
        snprintf(up.sub, sizeof up.sub, "Sleeve closes and opens again");
        r[n++] = up;
    }
    SRow li = { .label = "Licences" };
    snprintf(li.sub, sizeof li.sub, "In extensions/sleeve/licenses");
    r[n++] = li;
    SRow rs = { .label = "All settings", .id = SET_RESET, .button = "Reset" };
    snprintf(rs.sub, sizeof rs.sub, "Music and servers stay");
    r[n++] = rs;
    return n;
}

#define SET_TOP 300
static double eq_top_;


/* Balance: one horizontal fader, left to right, centre marked. */
#define BAL_BLOCK_H 190
static double bal_top_;
static void draw_bal_block(cairo_t *cr, double y)
{
    double x0 = PADX + 70, x1 = W - PADX - 70, ty = y + 110, mid = (x0 + x1) / 2;
    double kx = mid + cfg.balance / 10.0 * (x1 - mid);
    char val[32];
    if (!cfg.balance) snprintf(val, sizeof val, "Centre");
    else snprintf(val, sizeof val, "%s %d%%", cfg.balance < 0 ? "Left" : "Right", abs(cfg.balance) * 10);
    gray(cr, 0);
    text(cr, &T_ROW_ON, kx, ty - 52, CENTER, 0, val);
    text(cr, &T_ROW, PADX, ty + 12, LEFT, 0, "L");
    text(cr, &T_ROW, W - PADX, ty + 12, RIGHT, 0, "R");
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, 3);
    cairo_move_to(cr, x0, ty); cairo_line_to(cr, x1, ty); cairo_stroke(cr);
    cairo_move_to(cr, mid, ty - 20); cairo_line_to(cr, mid, ty + 20); cairo_stroke(cr);
    cairo_set_line_width(cr, 12);
    cairo_move_to(cr, mid, ty); cairo_line_to(cr, kx, ty); cairo_stroke(cr);
    gray(cr, 0xff);
    cairo_arc(cr, kx, ty, 30, 0, 2 * M_PI); cairo_fill_preserve(cr);
    gray(cr, 0);
    cairo_set_line_width(cr, 3); cairo_stroke(cr);
    hit(x0 - 40, ty - 60, x1 - x0 + 80, 120, A_SET_BALV, 0, 0);
}
static enum Present bal_drag(int x, int commit)
{
    double x0 = PADX + 70, x1 = W - PADX - 70, mid = (x0 + x1) / 2;
    int v = (int)lround((x - mid) / (x1 - mid) * 10);
    v = CLAMP(v, -10, 10);
    if (abs(v) == 1) v = 0;   /* a little snap at the centre */
    int changed = cfg.balance != v;
    cfg.balance = v;
    static double last;
    if (commit || (changed && now_ms() - last > 350)) {
        last = now_ms();
        sound_changed();
    }
    return changed || commit ? P_FAST : (enum Present)-1;
}

/* A fader for the bass shelf, one for each band, and one for the treble
 * shelf. Drag or tap. The bands' places and shapes are set in ui_eq.c. */
#define EQ_BLOCK_H (EQ_LEN + 170)
#define EQ_TOP 70
#define EQ_LEN (W < 1200 ? 260 : 400)   /* leaves room for the heading above it */
#define EQ_FADERS (cfg.nband + 2)
static int eq_gain(int k) { return k == 0 ? cfg.bass * 10 : k > cfg.nband ? cfg.treble * 10 : cfg.band[k - 1].gain; }
static void draw_eq_block(cairo_t *cr, double y)
{
    int n = EQ_FADERS;
    double cw = (double)CW / n, yt = y + EQ_TOP, yb = yt + EQ_LEN, mid = (yt + yb) / 2;
    double knob = MIN(30, cw / 2 - 8);
    gray(cr, 0xcc);
    cairo_set_line_width(cr, 2);
    double dash[] = { 6, 8 };
    cairo_set_dash(cr, dash, 2, 0);
    cairo_move_to(cr, PADX, mid); cairo_line_to(cr, W - PADX, mid); cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);
    for (int k = 0; k < n; k++) {
        int v = eq_gain(k), shelf = k == 0 || k == n - 1, off = !shelf && cfg.band[k - 1].off;
        double cx = PADX + cw * (k + 0.5), ky = mid - CLAMP(v / 120.0, -1, 1) * (EQ_LEN / 2);
        gray(cr, off ? 0x99 : 0);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_width(cr, 3);
        cairo_move_to(cr, cx, yt); cairo_line_to(cr, cx, yb); cairo_stroke(cr);
        cairo_set_line_width(cr, 12);
        cairo_move_to(cr, cx, mid); cairo_line_to(cr, cx, ky); cairo_stroke(cr);
        gray(cr, 0xff);
        cairo_arc(cr, cx, ky, knob, 0, 2 * M_PI); cairo_fill_preserve(cr);
        gray(cr, off ? 0x99 : 0);
        cairo_set_line_width(cr, 3); cairo_stroke(cr);
        char num[16], name[16];
        fmt_gain(num, sizeof num, v);
        text(cr, n > 9 ? &T_SMALL : &T_ROW_ON, cx, yt - 26, CENTER, cw, num);
        gray(cr, 0x55);
        if (shelf) snprintf(name, sizeof name, "%s", k ? "Treble" : "Bass");
        else fmt_hz(name, sizeof name, cfg.band[k - 1].hz, n <= 7);
        text(cr, &T_SMALL, cx, yb + 66, CENTER, cw - 2, name);
        hit(cx - cw / 2, yt - 40, cw, EQ_LEN + 80, A_SET_EQV, k, 0);
    }
}

/* Sets the fader under the finger; saves and tells the player when commit. */
static enum Present eq_drag(int k, int y, int commit)
{
    double yt = eq_top_ + EQ_TOP, mid = yt + EQ_LEN / 2.0;
    int v = CLAMP((int)lround((mid - y) / (EQ_LEN / 2.0) * 12), -12, 12);
    int changed = eq_gain(k) != v * 10;
    if (k == 0) cfg.bass = v;
    else if (k > cfg.nband) cfg.treble = v;
    else { cfg.band[k - 1].gain = v * 10; cfg.band[k - 1].off = 0; }
    if (commit || changed) {
        static double last;
        if (commit || now_ms() - last > 350) {   /* live, but not on every finger move */
            last = now_ms();
            sound_changed();
        }
    }
    return changed || commit ? P_FAST : (enum Present)-1;
}
static void draw_switch(cairo_t *cr, double x, double cy, int on)
{
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    pill(cr, x, cy - 28, 100, 56, on);
    if (!on) { rrect(cr, x, cy - 28, 100, 56, 28); cairo_stroke(cr); }
    gray(cr, on ? 0xff : 0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, on ? x + 72 : x + 28, cy, 18, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void draw_stepper(cairo_t *cr, double y, const SRow *r)
{
    double xr = W - PADX, bw = 84;
    gray(cr, 0);
    cairo_set_line_width(cr, 2.5);
    for (int k = 0; k < 2; k++) {
        double x = k ? xr - bw : xr - bw - 200 - bw;
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + bw / 2, y + 56, bw / 2 - 4, 0, 2 * M_PI);
        cairo_stroke(cr);
        if (k) ic_plus(cr, (Icon){ x + bw / 2, y + 56, 40 }); else ic_minus(cr, (Icon){ x + bw / 2, y + 56, 40 });
        hit(x - 8, y, bw + 16, 112, k ? A_SET_INC : A_SET_DEC, r->id << 8 | r->arg, 1);
    }
    text(cr, &T_ROW_ON, xr - bw - 100, y + 68, CENTER, 190, r->value);
}


static void ic_skip_fwd(cairo_t *cr, Icon ic) { ic_skip(cr, ic, 0); }

static IconFn tab_icon(int t)
{
    switch (t) {
    case TAB_ALBUMS: return ic_disc;
    case TAB_ARTISTS: return ic_person;
    case TAB_SONGS: return ic_note;
    case TAB_PLAYLISTS: return ic_list;
    case TAB_FOLDERS: return ic_folder;
    case TAB_RECENT: return ic_clock;
    case TAB_GENRES: return ic_tag;
    case TAB_PODCASTS: return ic_podcast;
    case TAB_RADIO: return ic_radio;
    }
    return NULL;
}

static IconFn row_icon(const SRow *r);
static IconFn row_icon_id(int id) { return row_icon(&(SRow){ .id = id, .label = "" }); }

/* A picture for each settings row, by what it sets. */
static IconFn row_icon(const SRow *r)
{
    if (r->icon) return r->icon;
    if (r->header || r->eqblock || r->balblock) return NULL;
    if (r->id >= SET_SRV_ON) return srv_row_icon(r->id);
    switch (r->id) {
    case SET_TAB: return tab_icon(r->arg);
    case SET_START_TAB: return ic_library;
    case SET_START_VIEW: return ic_play_circle;
    case SET_MINLEN: return ic_skip_fwd;
    case SET_RETAG: return ic_refresh;
    case SET_MONO: return ic_volume;
    case SET_PRESET: case SET_EQ_EDIT: case SET_EQ_LOAD: return ic_sliders;
    case SET_EQ_PRE: return ic_volume;
    case SET_OWN_SOUND: return ic_headphones;
    case SET_LOOKUP: return ic_search;
    case SET_LOOKUP_LYRICS: return ic_doc;
    case SET_FIND_COVERS: return ic_image;
    case SET_CROSSFADE: return ic_crossfade;
    case SET_LEVEL: return ic_volume;
    case SET_RESUME: return ic_bookmark;
    case SET_AHEAD: return ic_download;
    case SET_AHEAD_CHARGING: return ic_power;
    case SET_BUTTON: {
        static const IconFn pics[HB_N] = { ic_play_circle, ic_pause, ic_skip_next_, ic_skip_fwd };
        return pics[r->arg % HB_N];
    }
    case SET_THEME: return ic_contrast;
    case SET_TEXT: return ic_text_size;
    case SET_STATUS_BAR: return ic_battery_row;
    case SET_TIMEOUT: case SET_IDLE_SLEEP: return ic_moon;
    case SET_PROGRESS: return ic_clock;
    case SET_UPLOAD: return ic_wifi;
    case SET_UPLOAD_CODE: return ic_lock;
    case SET_SERVERS: return ic_cloud;
    case SET_CLEAR_CACHE: return ic_cloud;
    case SET_CACHE_GB: return ic_storage;
    case SET_CLEAR_ART: return ic_image;
    case SET_CLEAR_HISTORY: return ic_clock;
    case SET_RESET: return ic_refresh;
    case SET_BACKUP: return ic_download;
    case SET_BACKUP_SIGNINS: return ic_lock;
    case SET_RESTORE: return ic_doc;
    case SET_UPDATE: return ic_download;
    case SET_POD_AUTODL: return ic_download;
    case SET_POD_DELETE: return ic_trash;
    case SET_POD_SPEED: return ic_speed;
    case SET_POD_BACK: return ic_back_secs;
    case SET_POD_FWD: return ic_fwd_secs;
    case SET_CLEAR_PODS: return ic_podcast;
    case SET_SPOTIFY: return ic_spotify;
    case SET_SPOT_RATE: return ic_bars;
    case SET_SPOT_FORGET: return ic_person;
    case SET_SCROB_PAUSE: return ic_pause;
    case SET_SCROB_LB_OFF: return ic_listenbrainz;
    case SET_SCROB_LFM_OFF: return ic_lastfm;
    case 0:
        if (!strcmp(r->label, "ListenBrainz")) return ic_listenbrainz;
        if (!strcmp(r->label, "Last.fm")) return ic_lastfm;
        if (!strcmp(r->label, "Plays sent")) return ic_send;
        if (!strcmp(r->label, "Subsonic servers")) return ic_cloud;
        if (!strcmp(r->label, "Status")) return ic_info;
        if (!strcmp(r->label, "Needs Spotify Premium")) return ic_star;
        if (!strcmp(r->label, "Who can play here")) return ic_person;
        if (!strcmp(r->label, "When it shows up")) return ic_clock;
        if (!strcmp(r->label, "Music folder")) return ic_folder;
        if (!strcmp(r->label, "Licences")) return ic_doc;
        if (!strcmp(r->label, "Where they are") || !strcmp(r->label, "No backups yet")) return ic_folder;
        if (!strncmp(r->label, "Sleeve", 6)) return ic_info;
        return NULL;
    }
    return NULL;
}


static void draw_settings(cairo_t *cr)
{
    int pg = TOP.id;
    draw_back(cr, pg == PG_ROOT ? "Library" : pg == PG_SERVER ? "Servers" : pg == PG_SRV_OPTS ? "Server" : pg == PG_BACKUP && depth_ > 1 && stack_[depth_ - 2].v == V_SETTINGS && stack_[depth_ - 2].id == PG_STORAGE ? "Storage" : pg == PG_BUTTONS ? "Playback" : "Settings");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, pg >= NPAGES ? srv_page_name() : page_names[pg]);
    SRow rows[40];
    int n = settings_rows(pg, rows);
    double avail = PAGER_Y - SET_TOP;
    int starts[10], np = 0;
    double h = avail + 1;
    for (int i = 0; i < n; i++) {
        double rh = rows[i].header ? 84 : rows[i].eqblock ? EQ_BLOCK_H : rows[i].balblock ? BAL_BLOCK_H : 112;
        if (h + rh > avail || (rows[i].header && h + rh + 112 > avail)) { starts[np++] = i; h = 0; }
        h += rh;
    }
    starts[np] = n;
    int page = TOP.page = CLAMP(TOP.page, 0, np - 1);
    double y = SET_TOP;
    for (int i = starts[page]; i < starts[page + 1]; i++) {
        SRow *r = &rows[i];
        if (r->header) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y + 60, LEFT, CW, r->label);
            if (r->button) { cairo_set_line_width(cr, 2.5); draw_small_pill(cr, W - PADX, y + 8, r->button, 0, A_SET, r->id << 8); }
            y += 84;
            continue;
        }
        if (r->balblock) {
            bal_top_ = y;
            draw_bal_block(cr, y);
            y += BAL_BLOCK_H;
            continue;
        }
        if (r->eqblock) {
            eq_top_ = y;
            draw_eq_block(cr, y);
            y += EQ_BLOCK_H;
            continue;
        }
        double rw = r->stepper ? 400 : r->toggle ? 130 : r->button ? text_w(&T_BTN, r->button) + 90
                  : r->value[0] ? text_w(&T_ROW, r->value) + 80 : r->id ? 70 : 0;
        gray(cr, 0);
        double lx = PADX;
        IconFn icf = row_icon(r);
        if (icf) {
            icf(cr, (Icon){ PADX + 26, y + 60, r->icon ? 56 : 48 });
            lx += 84;
        }
        text(cr, &T_ROW, lx, y + (r->sub[0] ? 48 : 68), LEFT, CW - rw - (lx - PADX), r->label);
        if (r->sub[0]) { gray(cr, 0x55); text(cr, &T_ROW_SUB, lx, y + 88, LEFT, CW - rw - (lx - PADX), r->sub); }
        if (r->button) { cairo_set_line_width(cr, 2.5); draw_small_pill(cr, W - PADX, y + 18, r->button, 0, A_SET, r->id << 8 | r->arg); }
        else if (r->stepper) draw_stepper(cr, y, r);
        else if (r->toggle) draw_switch(cr, W - PADX - 100, y + 56, r->on);
        else if (r->value[0]) {
            gray(cr, 0);
            text(cr, &T_ROW_ON, W - PADX - 50, y + 68, RIGHT, 0, r->value);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
        } else if (r->id) {
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
        }
        if (r->id && !r->stepper && !r->button) hit(PADX, y, CW, 112, A_SET, r->id << 8 | r->arg, 1);
        row_divider(cr, y + 112);
        y += 112;
    }
    draw_pager(cr, page, np);
}

static void open_settings_page(int pg)
{
    if (pg == PG_STORAGE) measure_storage();
    if (pg == PG_BACKUP) backups_reload();
    push(V_SETTINGS, pg);
}

/* Destructive rows ask for a second tap. */
static int confirmed(int id, const char *what)
{
    if (confirm_id_ == id && now_ms() - confirm_at_ < 5000) { confirm_id_ = 0; return 1; }
    confirm_id_ = id;
    confirm_at_ = now_ms();
    toast("Tap again to %s", what);
    return 0;
}

static void rmtree_files(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { rmtree_files(p); rmdir(p); } else unlink(p);
    }
    closedir(d);
}

static void apply_display(void)
{
    gfx_set_theme(cfg.theme == THEME_DARK);
    if (gfx_px(1000) != (int)lround(text_zoom[cfg.text_size] * 1000)) { gfx_set_zoom(text_zoom[cfg.text_size]); art_flush(); }
}


/* Settings with several values pick from a list, like a dialog. */
static void choice_add(const char *label, int value, int cur) { sheet_item(label, SA_CHOICE, value, value == cur); }

static void open_choice(int id)
{
    sheet_close();
    sheet_.choice = id;
    if (id >= SET_SRV_ON && id < CH_SORT) { srv_choice(id); return; }
    switch (id) {
    case SET_START_TAB:
        sheet_open(SH_CHOICE, "Library opens on", NULL);
        for (int k = 0; k < NTABS; k++)
            if (cfg.tabs & (1u << tab_order[k])) choice_add(tab_names[tab_order[k]], tab_order[k], cfg.start_tab);
        break;
    case SET_LEVEL:
        sheet_open(SH_CHOICE, "Volume levelling", "Uses ReplayGain tags");
        choice_add("Off", RG_OFF, cfg.levelling);
        choice_add("By track: every song as loud as the next", RG_TRACK, cfg.levelling);
        choice_add("By album: albums keep their quiet parts", RG_ALBUM, cfg.levelling);
        break;
    case SET_CROSSFADE: {
        sheet_open(SH_CHOICE, "Crossfade", "Off plays albums without gaps");
        static const int v[] = { 0, 2, 4, 6, 8, 10, 12 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            if (v[i]) snprintf(l, sizeof l, "%d seconds", v[i]); else snprintf(l, sizeof l, "Off");
            choice_add(l, v[i], cfg.crossfade);
        }
        break;
    }
    case SET_THEME:
        sheet_open(SH_CHOICE, "Theme", NULL);
        choice_add("Light", THEME_LIGHT, cfg.theme);
        choice_add("Dark", THEME_DARK, cfg.theme);
        break;
    case SET_TIMEOUT: case SET_IDLE_SLEEP: {
        int idle = id == SET_IDLE_SLEEP;
        sheet_open(SH_CHOICE, idle ? "Sleep when nothing plays" : "Screen sleeps after",
                   idle ? "The power button wakes it" : "Music keeps playing. Tap to wake.");
        static const int v[] = { 0, 1, 2, 5, 10, 30 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            if (v[i]) snprintf(l, sizeof l, "%d minute%s", v[i], v[i] == 1 ? "" : "s"); else snprintf(l, sizeof l, "Never");
            choice_add(l, v[i], idle ? cfg.idle_sleep : cfg.screen_timeout);
        }
        break;
    }
    case SET_PROGRESS:
        sheet_open(SH_CHOICE, "Now Playing clock", "Fewer screen updates save battery");
        choice_add("Every second", PROGRESS_SECOND, cfg.progress_rate);
        choice_add("Every 10 seconds", PROGRESS_10S, cfg.progress_rate);
        choice_add("Once per song", PROGRESS_TRACK, cfg.progress_rate);
        break;
    case SET_MINLEN:
        sheet_open(SH_CHOICE, "Skip short files", "Hides jingles and sound effects");
        choice_add("Off", 0, cfg.min_len);
        choice_add("Under 30 seconds", 30, cfg.min_len);
        choice_add("Under 1 minute", 60, cfg.min_len);
        choice_add("Under 2 minutes", 120, cfg.min_len);
        break;
    case SET_AHEAD: case SET_AHEAD_CHARGING: {
        static const int less[] = { 0, 1, 2, 3, 5, 10 }, more[] = { 0, 10, 25, 50 };
        int plug = id == SET_AHEAD_CHARGING;
        sheet_open(SH_CHOICE, plug ? "While charging" : "Songs to get ahead", plug ? "How many songs to get ahead" : "From servers and podcasts in the queue");
        for (int i = 0; i < (int)(plug ? ARRAY_LEN(more) : ARRAY_LEN(less)); i++) {
            char l[40];
            int v = plug ? more[i] : less[i];
            if (v) snprintf(l, sizeof l, "%d", v); else snprintf(l, sizeof l, plug ? "The same" : "None: each one when it plays");
            choice_add(l, v, !plug ? cfg.ahead : cfg.ahead_charging > cfg.ahead ? cfg.ahead_charging : 0);
        }
        break;
    }
    case SET_BUTTON: {
        int c = button_edit_ / HB_N, b = button_edit_ % HB_N;
        sheet_open(SH_CHOICE, button_names_[b], c ? "In podcasts, audiobooks and long files" : b == HB_PLAY2 ? "One press then takes half a second longer" : "In music");
        for (int a = c ? HA_SAME : HA_NONE; a < HA_N; a++) {
            char l[60];
            if (a == HA_FWD || a == HA_BACK) snprintf(l, sizeof l, "%s %d seconds", action_names_[a], a == HA_FWD ? cfg.pod_skip_fwd : cfg.pod_skip_back);
            else if (a == HA_SLEEP) snprintf(l, sizeof l, "Sleep timer, 30 minutes or off");
            else snprintf(l, sizeof l, "%s", action_names_[a]);
            choice_add(l, a, cfg.button[c][b]);
        }
        break;
    }
    case SET_POD_BACK: case SET_POD_FWD: {
        sheet_open(SH_CHOICE, id == SET_POD_BACK ? "Skip back" : "Skip forward", "In podcast episodes");
        static const int v[] = { 5, 10, 15, 30, 45, 60 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[24];
            snprintf(l, sizeof l, "%d seconds", v[i]);
            choice_add(l, v[i], id == SET_POD_BACK ? cfg.pod_skip_back : cfg.pod_skip_fwd);
        }
        break;
    }
    case SET_POD_SPEED: case CH_BOOK_SPEED: {
        int pod = id == SET_POD_SPEED, t = cur_track();
        if (!pod && t < 0) return;
        sheet_open(SH_CHOICE, "Playback speed", pod ? "For every podcast" :
                   marked_book(&lib->tracks[t]) || long_chapters(&lib->tracks[t]) ? "Kept for this book" : "Kept for this file");
        static const int v[] = { 75, 100, 110, 125, 150, 175, 200, 250 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            fmt_speed(l, sizeof l, v[i]);
            if (v[i] == 100) snprintf(l + strlen(l), sizeof l - strlen(l), "  Normal");
            choice_add(l, v[i], pod ? cfg.pod_speed : S.speed);
        }
        break;
    }
    case SET_TEXT:
        sheet_open(SH_CHOICE, "Text size", "Bigger text leaves room for less on a page");
        for (int i = 0; i < TEXT_SIZES; i++) choice_add(text_names_[i], i, cfg.text_size);
        break;
    case SET_PRESET: open_preset_choice(); break;
    case SET_EQ_LOAD: open_eq_load(); break;
    case SET_EQ_PRE: {
        sheet_open(SH_CHOICE, "Preamp", "Too little and loud parts distort");
        choice_add("Automatic: as much as the curve needs", EQ_PRE_AUTO, cfg.eq_pre);
        choice_add("None", 0, cfg.eq_pre);
        for (int db = 3; db <= 15; db += 3) {
            char l[24];
            snprintf(l, sizeof l, "\xe2\x88\x92%d dB", db);
            choice_add(l, -db * 10, cfg.eq_pre);
        }
        break;
    }
    case SET_SPOT_RATE:
        sheet_open(SH_CHOICE, "Sound quality", "For Spotify");
        choice_add("96 kbps, least data", 96, cfg.spotify_rate);
        choice_add("160 kbps", 160, cfg.spotify_rate);
        choice_add("320 kbps, best", 320, cfg.spotify_rate);
        break;
    case SET_CACHE_GB: {
        sheet_open(SH_CHOICE, "Keep server songs up to", "The oldest go first");
        static const int v[] = { 1, 2, 5, 10, 20 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) { char l[16]; snprintf(l, sizeof l, "%d GB", v[i]); choice_add(l, v[i], cfg.cache_gb); }
        break;
    }
    default:
        if (id >= CH_SORT && id < CH_SORT + NTABS) { open_sort_choice(id - CH_SORT); break; }
        return;
    }
}

static enum Present choice_set(int id, int v)
{
    if (id >= CH_SORT && id < CH_SORT + NTABS) return sort_set(id - CH_SORT, v);
    if (id >= CH_TAG_FILL && id <= CH_TAG_LEAVE) return tag_choice(id, v);
    if (id >= SET_SRV_ON && id < CH_SORT) return srv_choice_set(id, v);
    switch (id) {
    case SET_START_TAB: cfg.start_tab = v; break;
    case SET_LEVEL: cfg.levelling = v; break;
    case SET_CROSSFADE: cfg.crossfade = v; break;
    case SET_THEME: cfg.theme = v; break;
    case SET_TEXT: cfg.text_size = v; break;
    case SET_TIMEOUT: cfg.screen_timeout = v; break;
    case SET_IDLE_SLEEP: cfg.idle_sleep = v; break;
    case SET_PROGRESS: cfg.progress_rate = v; break;
    case SET_MINLEN: if (cfg.min_len != v) lib_dirty_ = 1; cfg.min_len = v; break;
    case SET_CACHE_GB: cfg.cache_gb = v; break;
    case SET_POD_BACK: cfg.pod_skip_back = v; break;
    case SET_BUTTON: cfg.button[button_edit_ / HB_N][button_edit_ % HB_N] = v; break;
    case SET_POD_FWD: cfg.pod_skip_fwd = v; break;
    case SET_AHEAD: cfg.ahead = v; break;
    case SET_AHEAD_CHARGING: cfg.ahead_charging = v; break;
    case SET_SPOT_RATE: cfg.spotify_rate = v; break;
    case SET_POD_SPEED: cfg.pod_speed = v; break;
    case SET_PRESET: return preset_pick(v);
    case SET_EQ_LOAD: return eq_load_pick(v);
    case SET_EQ_PRE:
        cfg.eq_pre = v;
        if (sound_changed()) toast("Couldn't save settings");
        return P_UPDATE;
    case CH_BOOK_SPEED: { int t = cur_track(); if (t >= 0) set_book_speed(t, v); status_refresh(); return P_UPDATE; }
    }
    if (settings_save()) toast("Couldn't save settings");
    ipcf("SETTINGS");
    if (id == SET_THEME || id == SET_TEXT) { apply_display(); return P_FLASH; }
    if (id == SET_POD_SPEED) status_refresh();
    return P_UPDATE;
}

static enum Present settings_act(int v, int dir)
{
    int id = v >> 8, arg = v & 0xff;
    if (id >= SET_SRV_ON) return srv_set(id, arg);
    switch (id) {
    case SET_PAGE: open_settings_page(arg); return P_NAV;
    case SET_TAB: {
        unsigned m = cfg.tabs ^ (1u << arg);
        if (!m) { toast("Keep at least one tab"); return P_UPDATE; }
        cfg.tabs = m;
        if (!(m & (1u << cfg.start_tab)))
            for (int k = 0; k < NTABS; k++) if (m & (1u << tab_order[k])) { cfg.start_tab = tab_order[k]; break; }
        if (!(m & (1u << tab_))) tab_ = cfg.start_tab;
        break;
    }
    case SET_START_TAB: case SET_LEVEL: case SET_CROSSFADE: case SET_THEME: case SET_TIMEOUT: case SET_IDLE_SLEEP: case SET_PROGRESS:
    case SET_MINLEN: case SET_CACHE_GB: case SET_POD_BACK: case SET_POD_FWD: case SET_POD_SPEED: case SET_SPOT_RATE:
    case SET_TEXT: case SET_PRESET: case SET_EQ_PRE: case SET_EQ_LOAD: case SET_BUTTON:
    case SET_AHEAD: case SET_AHEAD_CHARGING:
        if (id == SET_BUTTON) button_edit_ = arg;
        if (!dir) { open_choice(id); return P_UPDATE; }
        break;
    case SET_SPOTIFY: cfg.spotify = !cfg.spotify; break;
    case SET_OWN_SOUND: sound_own_toggle(); return P_UPDATE;
    case SET_EQ_EDIT: push(V_EQ, 0); return P_NAV;
    case SET_LOOKUP: cfg.lookup = !cfg.lookup; looked_up_[0] = 0; break;
    case SET_LOOKUP_LYRICS: cfg.lookup_lyrics = !cfg.lookup_lyrics; looked_up_[0] = 0; break;
    case SET_FIND_COVERS: find_all_covers(); return P_UPDATE;
    case SET_SPOT_FORGET:
        if (!confirmed(id, "sign Spotify out on this Kindle")) return P_UPDATE;
        ipcf("SPOTFORGET");
        toast("Signed out");
        return P_UPDATE;
    case SET_POD_AUTODL: cfg.pod_autodl = !cfg.pod_autodl; break;
    case SET_POD_DELETE: cfg.pod_delete_played = !cfg.pod_delete_played; break;
    case SET_CLEAR_PODS:
        if (!confirmed(id, "delete every downloaded episode")) return P_UPDATE;
        pod_clear_downloads();
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_SCROB_PAUSE: case SET_SCROB_LB_OFF: case SET_SCROB_LFM_OFF: {
        if (id == SET_SCROB_PAUSE) {
            ScrobbleCfg sc;
            scrobble_cfg_load(&sc);
            sc.off = !sc.off;
            scrobble_cfg_save(&sc);
        } else {
            if (!confirmed(id, id == SET_SCROB_LB_OFF ? "disconnect ListenBrainz" : "disconnect Last.fm")) return P_UPDATE;
            scrobble_disconnect(id == SET_SCROB_LFM_OFF);
            toast("Disconnected");
        }
        return P_UPDATE;
    }
    case SET_BAL_RESET: cfg.balance = 0; break;
    case SET_START_VIEW: cfg.start_view = cfg.start_view == START_NOW ? START_LIBRARY : START_NOW; break;
    case SET_RESUME: cfg.resume = !cfg.resume; break;
    case SET_UPLOAD_CODE: cfg.upload_code = !cfg.upload_code; break;
    case SET_UPLOAD: open_upload(); return P_NAV;
    case SET_SERVERS: open_servers(); return P_NAV;
    case SET_BALANCE: cfg.balance = CLAMP(cfg.balance + dir, -10, 10); break;
    case SET_MONO: cfg.mono = !cfg.mono; break;
    case SET_SOUND_RESET:
        cfg.bass = cfg.treble = cfg.balance = cfg.mono = 0;
        cfg.eq_pre = EQ_PRE_AUTO;
        eq_default(cfg.band, &cfg.nband);
        toast("Sound is flat again");
        break;
    case SET_STATUS_BAR: cfg.status_bar = !cfg.status_bar; break;
    case SET_RETAG:
        unlink(LIB_CACHE);
        lib_dirty_ = 1;
        toast("Reading tags again");
        return P_UPDATE;
    case SET_CLEAR_CACHE:
        if (!confirmed(id, "clear the server song cache")) return P_UPDATE;
        rmtree_files(REMOTE_DIR "/cache");
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_CLEAR_ART:
        if (!confirmed(id, "clear album art")) return P_UPDATE;
        rmtree_files(ART_DIR);
        rmtree_files(REMOTE_DIR "/covers"); /* the size above counts both */
        art_flush();
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_CLEAR_HISTORY:
        if (!confirmed(id, "clear playback history")) return P_UPDATE;
        unlink(DATA_DIR "/history.tsv");
        unlink(DATA_DIR "/resume.tsv");
        unlink(PLAYS_FILE);
        library_refresh_auto(lib);
        ipcf("SETTINGS");   /* the player rereads its saved places */
        toast("History cleared");
        return P_UPDATE;
    case SET_BACKUP: {
        char name[160];
        if (backup_make("Sleeve", backup_signins_, name, sizeof name)) toast("Couldn't back up. Is the Kindle full?");
        else toast("Backed up");
        backups_reload();
        return P_UPDATE;
    }
    case SET_BACKUP_SIGNINS: backup_signins_ = !backup_signins_; return P_UPDATE;
    case SET_RESTORE: {
        static int picked = -1;   /* a second tap on another one asks again */
        if (arg != picked) confirm_id_ = 0;
        picked = arg;
        if (arg >= nbackups_ || !confirmed(id, "put this backup back")) return P_UPDATE;
        if (tags_busy()) { toast("Wait for the tags to be saved"); return P_UPDATE; }
        player_quit();   /* it would write its own files over these */
        const char *err = backup_restore(backups_[arg].name);
        if (err) { toast("%s", err); backups_reload(); return P_UPDATE; }
        restart_ = quit_ = 1;   /* everything is read again from the start */
        return P_UPDATE;
    }
    case SET_UPDATE:
        if (tags_busy()) { toast("Wait for the tags to be saved"); return P_UPDATE; }
        update_start();
        return P_UPDATE;
    case SET_RESET:
        if (!confirmed(id, "reset every setting")) return P_UPDATE;
        settings_reset();
        apply_display();
        sound_changed();
        toast("Settings reset");
        return P_FLASH;
    default: return -1;
    }
    int sound = id == SET_BAL_RESET || id == SET_BALANCE ||
                id == SET_MONO || id == SET_SOUND_RESET;
    if (sound ? sound_changed() : settings_save()) toast("Couldn't save settings");
    if (!sound) ipcf("SETTINGS");
    return P_FAST;
}

/* ===================================================================== */
/* Quick panel: Wi-Fi, Bluetooth, dark mode, sleep timer, settings, light
 * and volume (swipe down from the top)                                    */
/* ===================================================================== */

/* Sleeve holds the touchscreen, so the Kindle's own panel can't open over
 * it. This one copies its layout (round toggles, then brightness, warmth
 * and volume sliders) and
 * does the same jobs through lipc. TOP.id 0 is the panel, 1 the Bluetooth
 * device list, laid out like the Kindle's own dialog. */
typedef struct { char name[96], addr[24]; int connected, paired; } BtDev;
static BtDev bt_[12], btn_[12];
static int nbt_, nbtn_, pn_fl_, pn_amber_ = -1, pn_wifi_, pn_batt_, pn_charging_, pn_bt_;
static char pn_ssid_[96], pn_name_[96];
static double bt_scan_at_, pn_refreshed_;
#define PN_BOTTOM H

static int lipc_int(const char *svc, const char *prop)
{
    char cmd[200], out[64] = "";
    snprintf(cmd, sizeof cmd, "lipc-get-prop %s %s 2>/dev/null", svc, prop);
    if (run_cmd(cmd, out, sizeof out)) return -1;
    return out[0] ? atoi(out) : -1;
}

/* lipc-hash-prop prints "Hash Index: n" then tab-indented key = value lines. */
static int bt_list(const char *prop, BtDev *d, int max)
{
    char cmd[160], *out = xmalloc(16384);
    snprintf(cmd, sizeof cmd, "lipc-hash-prop com.lab126.btfd %s 2>/dev/null", prop);
    out[0] = 0;
    run_cmd_all(cmd, out, 16384);
    int n = -1;
    for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n")) {
        while (*l == ' ' || *l == '\t') l++;
        if (!strncmp(l, "Hash Index", 10)) { if (n + 1 < max) { n++; memset(&d[n], 0, sizeof d[n]); } continue; }
        if (n < 0) continue;
        char *q = strchr(l, '"');
        if (!strncmp(l, "bd_name", 7) && q) { snprintf(d[n].name, sizeof d[n].name, "%s", q + 1); d[n].name[strcspn(d[n].name, "\"")] = 0; }
        else if (!strncmp(l, "bd_address", 10) && q) { snprintf(d[n].addr, sizeof d[n].addr, "%s", q + 1); d[n].addr[strcspn(d[n].addr, "\"")] = 0; }
        else if (!strncmp(l, "is_connected", 12)) d[n].connected = strstr(l, "(1)") != NULL;
        else if (!strncmp(l, "is_paired", 9)) d[n].paired = strstr(l, "(1)") != NULL;
    }
    free(out);
    return n + 1;
}

static void wifi_ssid(char *out, size_t cap)
{
    char *buf = xmalloc(4096);
    buf[0] = 0;
    out[0] = 0;
    run_cmd_all("lipc-hash-prop com.lab126.wifid currentEssid 2>/dev/null", buf, 4096);
    char *e = strstr(buf, "essid = \"");
    if (e && strstr(buf, "connected = \"yes\"")) {
        snprintf(out, cap, "%s", e + 9);
        out[strcspn(out, "\"")] = 0;
    }
    free(buf);
}

static void panel_refresh(void)
{
    pn_refreshed_ = now_ms();
#ifndef SLEEVE_HOST
    if (!pn_name_[0]) {
        run_cmd("lipc-get-prop com.lab126.amazonRegistrationService GetDeviceName 2>/dev/null", pn_name_, sizeof pn_name_);
        if (!pn_name_[0]) snprintf(pn_name_, sizeof pn_name_, "Kindle");
    }
    pn_fl_ = lipc_int("com.lab126.powerd", "flIntensity");
    pn_amber_ = lipc_int("com.lab126.powerd", "currentAmberLevel");
    pn_wifi_ = lipc_int("com.lab126.cmd", "wirelessEnable") == 1;
    if (pn_wifi_) wifi_ssid(pn_ssid_, sizeof pn_ssid_); else pn_ssid_[0] = 0;
    pn_batt_ = lipc_int("com.lab126.powerd", "battLevel");
    pn_charging_ = lipc_int("com.lab126.powerd", "isCharging") == 1;
    pn_bt_ = lipc_int("com.lab126.btfd", "BTstate");
    nbt_ = pn_bt_ > 0 ? bt_list("ListPaired", bt_, ARRAY_LEN(bt_)) : 0;
    nbtn_ = 0;
    if (pn_bt_ > 0 && bt_scan_at_ && now_ms() - bt_scan_at_ < 60000) {   /* new devices, for a minute after a scan */
        BtDev all[12];
        int n = bt_list("ListDiscovered", all, ARRAY_LEN(all));
        for (int i = 0; i < n && nbtn_ < (int)ARRAY_LEN(btn_); i++) {
            int known = !all[i].name[0];
            for (int k = 0; k < nbt_; k++) if (!strcmp(bt_[k].addr, all[i].addr)) known = 1;
            if (!known) btn_[nbtn_++] = all[i];
        }
    }
#else
    snprintf(pn_name_, sizeof pn_name_, "My Kindle");
    pn_fl_ = 14; pn_amber_ = 19; pn_wifi_ = 1; pn_batt_ = 18; pn_charging_ = 0; pn_bt_ = 2;
    snprintf(pn_ssid_, sizeof pn_ssid_, "Home Wi-Fi");
    nbt_ = 2;
    bt_[0] = (BtDev){ "Studio Headphones", "AA:00:00:00:00:01", 1, 1 };
    bt_[1] = (BtDev){ "Car speaker", "00:11:22:33:44:55", 0, 1 };
#endif
}

static void open_panel(void)
{
    panel_refresh();
    push(V_PANEL, 0);
}

static const char *bt_connected_name(void)
{
    for (int i = 0; i < nbt_; i++) if (bt_[i].connected) return bt_[i].name[0] ? bt_[i].name : bt_[i].addr;
    return NULL;
}

static void panel_sig(char *out, size_t cap)
{
    time_t now = time(NULL);
    size_t n = (size_t)snprintf(out, cap, "%d|%d|%d|%d|%d|%d|%d|%d|%s|%d|%d|%d|%ld|", TOP.id, pn_fl_, pn_amber_, pn_wifi_,
                                pn_batt_, pn_bt_, nbt_, nbtn_, pn_ssid_, S.vol, S.sleep / 60, cfg.theme, (long)now / 60);
    for (int i = 0; i < nbt_ && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s%d", bt_[i].addr, bt_[i].connected);
    for (int i = 0; i < nbtn_ && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s", btn_[i].addr);
    if (n < cap) snprintf(out + n, cap - n, "%d", bt_scan_at_ && now_ms() - bt_scan_at_ < 20000);
}

static const Style T_PN_NAME = { F_INTER_BOLD, 40, 0, 0 };
static const Style T_PN_LBL  = { F_INTER, 34, 0, 0 };
static const Style T_PN_VAL  = { F_INTER, 26, 0, 1 };

/* A round toggle with its label underneath, like the Kindle's. */
static void pn_toggle(cairo_t *cr, double cx, double cy, int on, void (*icon)(cairo_t *, Icon), const char *label, int act)
{
    gray(cr, 0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, 50, 0, 2 * M_PI);
    if (on) cairo_fill(cr);
    else { cairo_set_line_width(cr, 4); cairo_stroke(cr); }
    gray(cr, on ? 0xff : 0);
    icon(cr, (Icon){ cx, cy, 56 });
    gray(cr, 0);
    text_wrap(cr, &T_PN_LBL, cx, cy + 104, 330, 46, 2, CENTER, label);
    hit(cx - 200, cy - 64, 400, 190, act, 0, 1);
}

/* Label, value over the knob, thick track up to the knob, - and + at the ends. */
static void pn_slider(cairo_t *cr, double y, IconFn ic, const char *label, int v, int max, int act)
{
    double x0 = 144, x1 = W - 142, ty = y + 118;
    gray(cr, 0);
    ic(cr, (Icon){ 84, y - 11, 46 });
    text(cr, &T_PN_LBL, 124, y, LEFT, 0, label);
    double kx = x0 + (x1 - x0) * CLAMP(v, 0, max) / max;
    char num[16];
    snprintf(num, sizeof num, "%d", v);
    text(cr, &T_PN_VAL, kx, ty - 52, CENTER, 0, num);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, 12);
    cairo_move_to(cr, x0, ty); cairo_line_to(cr, kx, ty); cairo_stroke(cr);
    cairo_set_line_width(cr, 3);
    cairo_move_to(cr, kx, ty); cairo_line_to(cr, x1, ty); cairo_stroke(cr);
    gray(cr, 0xff);
    cairo_arc(cr, kx, ty, 34, 0, 2 * M_PI); cairo_fill_preserve(cr);
    gray(cr, 0);
    cairo_set_line_width(cr, 3); cairo_stroke(cr);
    cairo_set_line_width(cr, 3.5);
    cairo_move_to(cr, 64, ty); cairo_line_to(cr, 100, ty);
    cairo_move_to(cr, W - 100, ty); cairo_line_to(cr, W - 64, ty);
    cairo_move_to(cr, W - 82, ty - 18); cairo_line_to(cr, W - 82, ty + 18);
    cairo_stroke(cr);
    hit(x0 - 20, ty - 60, x1 - x0 + 40, 120, act, -1, 0);   /* tap along the track */
    hit(20, ty - 60, 120, 120, act, -2, 1);                   /* minus */
    hit(W - 140, ty - 60, 120, 120, act, -3, 1);              /* plus */
}

static void draw_battery(cairo_t *cr, double xr, double y, int pct, int charging)
{
    char b[32];
    snprintf(b, sizeof b, "%d%%", pct);
    double w = 56, h = 28, x = xr - w - 6;
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    cairo_rectangle(cr, x, y - h, w, h); cairo_stroke(cr);
    cairo_rectangle(cr, x + w, y - h * 0.68, 6, h * 0.36); cairo_fill(cr);
    cairo_rectangle(cr, x + 5, y - h + 5, (w - 10) * CLAMP(pct, 0, 100) / 100.0, h - 10); cairo_fill(cr);
    text(cr, &T_PN_LBL, x - 16, y, RIGHT, 0, charging ? "\xe2\x9a\xa1" : "");
    text(cr, &T_PN_LBL, x - (charging ? 50 : 16), y, RIGHT, 0, b);
}

static void draw_bt_devices(cairo_t *cr)
{
    gray(cr, 0);
    ic_arrow_left(cr, (Icon){ 56, 156, 48 });
    hit(0, 96, 130, 120, A_PN_BACK, 0, 1);
    text(cr, &T_PN_NAME, 136, 170, LEFT, W - 300, "Bluetooth Devices");
    ic_close(cr, (Icon){ W - 58, 156, 48 });
    hit(W - 130, 96, 130, 120, A_PN_CLOSE, 0, 1);
    gray(cr, 0x88);
    cairo_rectangle(cr, 0, 212, W, 2); cairo_fill(cr);
    gray(cr, 0);
    double y = 284;
    if (pn_bt_ <= 0) {
        text(cr, &T_PN_LBL, 54, y, LEFT, W - 108, "Bluetooth is off.");
        y += 60;
    } else {
        text(cr, &T_PN_LBL, 54, y, LEFT, W - 108, "Paired and nearby devices");
        y += 30;
        for (int i = 0; i < nbt_ + nbtn_ && y < H - 360; i++) {
            BtDev *d = i < nbt_ ? &bt_[i] : &btn_[i - nbt_];
            int fresh = i >= nbt_;
            gray(cr, 0);
            cairo_set_line_width(cr, 2.5);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 84, y + 66, 21, 0, 2 * M_PI); cairo_stroke(cr);
            ic_bluetooth(cr, (Icon){ 84, y + 66, 30 });
            const char *nm = d->name[0] ? d->name : d->addr;
            const char *sub = fresh ? "New \xc2\xb7 tap to pair" : d->connected ? "Connected \xc2\xb7 tap to disconnect" : "Tap to connect";
            text(cr, &T_PN_LBL, 136, y + 62, LEFT, W - 300, nm);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, 136, y + 102, LEFT, W - 300, sub);
            gray(cr, 0);
            if (d->connected) ic_check(cr, (Icon){ W - 88, y + 66, 48 });
            hit(0, y, W, 132, fresh ? A_PN_PAIR : A_PN_BT, fresh ? i - nbt_ : i, 1);
            gray(cr, 0xcc);
            cairo_rectangle(cr, 36, y + 132, W - 72, 2); cairo_fill(cr);
            y += 134;
        }
        int scanning = bt_scan_at_ && now_ms() - bt_scan_at_ < 20000;
        gray(cr, scanning ? 0x88 : 0);
        ic_search(cr, (Icon){ 84, y + 60, 46 });
        text(cr, &T_PN_LBL, 136, y + 72, LEFT, W - 202, scanning ? "Searching\xe2\x80\xa6 put your device in pairing mode" : "Rescan");
        if (!scanning) hit(0, y, W, 120, A_PN_SCAN, 0, 1);
        y += 120;
    }
    gray(cr, 0xcc);
    cairo_rectangle(cr, 36, y, W - 72, 2); cairo_fill(cr);
    gray(cr, 0);
    ic_power(cr, (Icon){ 84, y + 60, 46 });
    text(cr, &T_PN_LBL, 136, y + 72, LEFT, W - 202, pn_bt_ > 0 ? "Turn off Bluetooth" : "Turn on Bluetooth");
    hit(0, y, W, 120, A_PN_BT_POWER, 0, 1);
}

static void draw_view(cairo_t *cr);

static void draw_panel(cairo_t *cr)
{
    if (TOP.id == 1) { draw_bt_devices(cr); return; }
    /* the screen underneath stays, the panel slides over its top */
    depth_--;
    draw_view(cr);
    depth_++;
    nhits = 0;
    hit(0, 0, W, H, A_PN_CLOSE, 0, 0);   /* a tap below the panel closes it */
    gray(cr, 0xff);
    cairo_rectangle(cr, 0, 0, W, PN_BOTTOM); cairo_fill(cr);
    hit(0, 0, W, PN_BOTTOM, 0, 0, 0);    /* taps on the panel's blank parts do nothing */
    gray(cr, 0);
    text(cr, &T_PN_NAME, 36, 72, LEFT, W - 300, pn_name_);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char t1[32], t2[32], line[80];
    strftime(t1, sizeof t1, "%I:%M %p", &tm);
    strftime(t2, sizeof t2, "%b %d, %Y", &tm);
    snprintf(line, sizeof line, "%s \xe2\x97\x8f %s", t1, t2);
    text(cr, &T_PN_LBL, 36, 128, LEFT, 0, line);
    if (pn_batt_ >= 0) draw_battery(cr, W - 36, 62, pn_batt_, pn_charging_);

    const char *btn = bt_connected_name();
    pn_toggle(cr, W / 6.0, 262, pn_wifi_, ic_wifi, pn_wifi_ ? (pn_ssid_[0] ? pn_ssid_ : "On") : "Off", A_PN_WIFI);
    pn_toggle(cr, W / 2.0, 262, pn_bt_ > 0, ic_bluetooth, btn ? btn : pn_bt_ > 0 ? "On" : "Off", A_PN_BT_OPEN);
    pn_toggle(cr, W * 5 / 6.0, 262, cfg.theme == THEME_DARK, ic_contrast, "Dark Mode", A_PN_DARK);
    char sl[32];
    if (S.sleep > 0) snprintf(sl, sizeof sl, "%d min left", (S.sleep + 59) / 60);
    else if (S.sleep == -1) snprintf(sl, sizeof sl, "End of track");
    else if (S.sleep == -2) snprintf(sl, sizeof sl, "End of queue");
    else snprintf(sl, sizeof sl, "Sleep timer");
    pn_toggle(cr, W / 3.0, 486, S.sleep != 0, ic_moon, sl, A_PN_SLEEP);
    pn_toggle(cr, W * 2 / 3.0, 486, 0, ic_gear, "Sleeve Settings", A_PN_SETTINGS);

    gray(cr, 0x88);
    cairo_rectangle(cr, 0, 692, W, 2); cairo_fill(cr);
    pn_slider(cr, 760, ic_sun, "Brightness", MAX(0, pn_fl_), 24, A_PN_FL);
    if (pn_amber_ >= 0) pn_slider(cr, 1000, ic_flame, "Warmth", pn_amber_, 24, A_PN_AMBER);
    pn_slider(cr, 1240, ic_volume, "Volume", (S.vol + 5) / 10, 10, A_PN_VOL);
    if (btn) { gray(cr, 0x55); text(cr, &T_PN_LBL, W - 66, 1240, RIGHT, 600, btn); }

    gray(cr, 0);
    ic_chevron_wide_up(cr, (Icon){ W / 2.0, H - 120, 110 });
    hit(W / 2.0 - 160, H - 200, 320, 200, A_PN_CLOSE, 0, 1);
}

static enum Present panel_act(Hit *h, int x)
{
    char cmd[200];
    switch (h->act) {
    case A_PN_FL: case A_PN_AMBER: case A_PN_VOL: {
        int max = h->act == A_PN_VOL ? 10 : 24;
        int cur = h->act == A_PN_FL ? pn_fl_ : h->act == A_PN_AMBER ? pn_amber_ : (S.vol + 5) / 10;
        int v = h->arg == -2 ? cur - 1 : h->arg == -3 ? cur + 1
                                       : (int)floor((x - 144) * (double)max / (W - 142 - 144) + 0.5);
        v = CLAMP(v, 0, max);
        if (h->act == A_PN_VOL) { ipcf("VOL %d", v * 10); S.vol = v * 10; return P_FAST; }
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.powerd %s %d 2>/dev/null",
                 h->act == A_PN_FL ? "flIntensity" : "currentAmberLevel", v);
        run_cmd(cmd, NULL, 0);
        if (h->act == A_PN_FL) pn_fl_ = v; else pn_amber_ = v;
        return P_FAST;
    }
    case A_PN_WIFI:
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.cmd wirelessEnable %d 2>/dev/null", !pn_wifi_);
        run_cmd(cmd, NULL, 0);
        pn_wifi_ = !pn_wifi_;
        if (!pn_wifi_) pn_ssid_[0] = 0;
        return P_UPDATE;
    case A_PN_BT_OPEN:   /* like the Kindle: turns Bluetooth on if needed, then lists devices */
        if (pn_bt_ <= 0) {
            run_cmd("lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
            pn_bt_ = 1;
        }
        push(V_PANEL, 1);
        return P_NAV;
    case A_PN_BT_POWER:
        run_cmd(pn_bt_ > 0 ? "lipc-set-prop -s com.lab126.btfd BTenable 0 2>/dev/null"
                           : "lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
        pn_bt_ = pn_bt_ > 0 ? 0 : 1;
        if (!pn_bt_) nbt_ = nbtn_ = 0;
        return P_UPDATE;
    case A_PN_BT: {
        BtDev *d = &bt_[h->arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd %s '%s' 2>/dev/null", d->connected ? "Disconnect" : "Connect", d->addr);
        run_cmd(cmd, NULL, 0);
        toast(d->connected ? "Disconnecting %s" : "Connecting to %s", d->name[0] ? d->name : d->addr);
        return P_UPDATE;
    }
    case A_PN_SCAN:
        run_cmd("lipc-set-prop com.lab126.btfd triggerBTscan 1 2>/dev/null", NULL, 0);
        bt_scan_at_ = now_ms();
        return P_UPDATE;
    case A_PN_PAIR: {
        BtDev *d = &btn_[h->arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd Bond '%s' 2>/dev/null", d->addr);
        run_cmd(cmd, NULL, 0);
        toast("Pairing with %s", d->name[0] ? d->name : d->addr);
        return P_UPDATE;
    }
    case A_PN_DARK:
        cfg.theme = cfg.theme == THEME_DARK ? THEME_LIGHT : THEME_DARK;
        settings_save();
        apply_display();
        return P_FLASH;
    case A_PN_SLEEP:
        while (TOP.v == V_PANEL) depth_--;
        open_sleep_sheet();
        return P_NAV;
    case A_PN_SETTINGS:
        while (TOP.v == V_PANEL) depth_--;
        push(V_SETTINGS, PG_ROOT);
        return P_NAV;
    case A_PN_BACK:
        depth_--;
        return P_NAV;
    case A_PN_CLOSE:
        while (TOP.v == V_PANEL) depth_--;
        return P_NAV;
    }
    return -1;
}


/* Bluetooth from Now Playing: a dialog over the player, not the whole panel. */
static void build_bt_sheet(void)
{
    const char *cn = bt_connected_name();
    char sub[200];
    if (pn_bt_ <= 0) snprintf(sub, sizeof sub, "Bluetooth is off");
    else if (cn) snprintf(sub, sizeof sub, "Playing through %s", cn);
    else if (nbt_ + nbtn_ == 0) snprintf(sub, sizeof sub, "Not connected \xc2\xb7 tap Look for new devices to pair");
    else snprintf(sub, sizeof sub, "Not connected \xc2\xb7 tap a device to connect");
    sheet_open(SH_BT, "Bluetooth", sub);
    if (pn_bt_ > 0) {
        for (int i = 0; i < nbt_ && sheet_.n < 8; i++) {
            char l[140];
            snprintf(l, sizeof l, "%s%s", bt_[i].name[0] ? bt_[i].name : bt_[i].addr, bt_[i].connected ? " \xc2\xb7 disconnect" : "");
            sheet_item(l, SA_BT_DEV, i, bt_[i].connected);
        }
        for (int i = 0; i < nbtn_ && sheet_.n < 9; i++) {
            char l[140];
            snprintf(l, sizeof l, "Pair with %s", btn_[i].name[0] ? btn_[i].name : btn_[i].addr);
            sheet_item(l, SA_BT_NEW, i, 0);
        }
        int scanning = bt_scan_at_ && now_ms() - bt_scan_at_ < 20000;
        sheet_item(scanning ? "Looking for devices\xe2\x80\xa6 put yours in pairing mode" : "Look for new devices", SA_BT_SCAN, 0, 0);
    }
    sheet_item(pn_bt_ > 0 ? "Turn off Bluetooth" : "Turn on Bluetooth", SA_BT_POWER, 0, 0);
}

static void open_bt_sheet(void)
{
    sheet_close();
    panel_refresh();
    build_bt_sheet();
}

/* Keeps the dialog current while it's open; 1 if it changed. */
static int bt_sheet_tick(void)
{
    if (sheet_.kind != SH_BT || now_ms() - pn_refreshed_ < 2500) return 0;
    char before[1200] = "", after[1200] = "";
    for (int i = 0; i < sheet_.n; i++) { strncat(before, sheet_.items[i].label, 90); strncat(before, sheet_.sub, 0); }
    strncat(before, sheet_.sub, 200);
    panel_refresh();
    build_bt_sheet();
    for (int i = 0; i < sheet_.n; i++) strncat(after, sheet_.items[i].label, 90);
    strncat(after, sheet_.sub, 200);
    return strcmp(before, after) != 0;
}

static enum Present bt_sheet_act(int act, int arg)
{
    char cmd[200];
    switch (act) {
    case SA_BT_DEV: {
        BtDev *d = &bt_[arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd %s '%s' 2>/dev/null", d->connected ? "Disconnect" : "Connect", d->addr);
        run_cmd(cmd, NULL, 0);
        toast(d->connected ? "Disconnecting %s" : "Connecting to %s", d->name[0] ? d->name : d->addr);
        break;
    }
    case SA_BT_NEW:
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd Bond '%s' 2>/dev/null", btn_[arg].addr);
        run_cmd(cmd, NULL, 0);
        toast("Pairing with %s", btn_[arg].name[0] ? btn_[arg].name : btn_[arg].addr);
        break;
    case SA_BT_SCAN:
        run_cmd("lipc-set-prop com.lab126.btfd triggerBTscan 1 2>/dev/null", NULL, 0);
        bt_scan_at_ = now_ms();
        break;
    case SA_BT_POWER:
        run_cmd(pn_bt_ > 0 ? "lipc-set-prop -s com.lab126.btfd BTenable 0 2>/dev/null"
                           : "lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
        pn_bt_ = pn_bt_ > 0 ? 0 : 1;
        if (!pn_bt_) nbt_ = nbtn_ = 0;
        break;
    }
    pn_refreshed_ = 0;   /* look again at the next tick */
    build_bt_sheet();
    return P_UPDATE;
}
