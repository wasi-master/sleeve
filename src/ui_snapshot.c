/* Pictures of every screen, for looking at changes on a computer.
 * Included by ui.c. */
/* ===================================================================== */
/* Host build: render every screen to PNG for review without a device.     */
/* ===================================================================== */
#ifdef SLEEVE_HOST
static void snap(const char *dir, const char *name)
{
    char p[600];
    if (getenv("SLEEVE_SNAP_SB")) cfg.status_bar = 1;   /* every screen again, under the status bar */
    render();
    gfx_present(P_FLASH);
    snprintf(p, sizeof p, "%s/%s.png", dir, name);
    gfx_snapshot(p);
    printf("wrote %s\n", p);
}

/* The Library tile: a record half out of its sleeve, the name underneath. */
static int make_icon(const char *png)
{
    int w = 400, h = 600;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t *cr = cairo_create(s);
    gray(cr, 0xff); cairo_paint(cr);
    double cs = 280, x = 22, y = 70;
    cairo_save(cr);
    cairo_translate(cr, x + cs * 0.36, y + 12);
    cairo_scale(cr, (cs - 24) / 760.0, (cs - 24) / 760.0);
    cairo_set_source_surface(cr, vinyl(), 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_set_source_surface(cr, art_drawn(5, "Sleeve", "Music", (int)cs, 0), x, y);
    cairo_paint(cr);
    gray(cr, 0); cairo_set_line_width(cr, 4);
    cairo_rectangle(cr, x + 2, y + 2, cs - 4, cs - 4); cairo_stroke(cr);
    Style big = { F_DISPLAY_IT, 112, -0.01, 0 }, sub = { F_INTER_MED, 26, 0.3, 0 };
    text(cr, &big, w / 2.0, 480, CENTER, w - 40, "Sleeve");
    gray(cr, 0x44);
    text(cr, &sub, w / 2.0, 540, CENTER, w - 40, "MUSIC PLAYER");
    cairo_destroy(cr);
    cairo_surface_write_to_png(s, png);
    cairo_surface_destroy(s);
    printf("wrote %s\n", png);
    return 0;
}

int ui_snapshot(const char *out)
{
    char fonts[600];
    snprintf(fonts, sizeof fonts, "%s/../assets/fonts", out);
    if (screen_open() || fonts_load(getenv("SLEEVE_FONTS") ? getenv("SLEEVE_FONTS") : fonts)) return 1;
    if (getenv("SLEEVE_ICON")) return make_icon(getenv("SLEEVE_ICON"));
    settings_load();
    if (getenv("SLEEVE_TEXT")) cfg.text_size = CLAMP(atoi(getenv("SLEEVE_TEXT")), 0, TEXT_SIZES - 1);   /* the same screens, bigger */
    apply_display();
    lib_gen_++;
    lib = library_load(NULL, NULL);
    folders_build();
    if (!lib->ntracks) { depth_ = 0; push(V_EMPTY, 0); snap(out, "empty"); return 0; }
    Album *al = &lib->albums[0];
    Track *t = &lib->tracks[al->tracks[0]];
    S = (Status){ .ok = 1, .st = ST_PLAYING, .cur = 0, .n = al->ntracks, .pos = 102, .dur = t->dur > 0 ? t->dur : 185,
                  .vol = 70, .speed = 100, .shuf = 0, .rep = 0, .qv = 1, .fetch = -1 };
    if (S.pos > S.dur) S.pos = S.dur * 0.55;
    snprintf(S.bt, sizeof S.bt, "Studio Headphones");
    snprintf(S.path, sizeof S.path, "%s", t->path);
    snprintf(ctx_kind, sizeof ctx_kind, "ALBUM");
    snprintf(ctx_name, sizeof ctx_name, "%s", al->title);
    order_ = al->tracks; norder_ = al->ntracks; order_qv = S.qv;

    static const char *tabs[] = { "library-albums", "library-artists", "library-songs", "library-playlists" };
    for (int i = 0; i < 4; i++) { depth_ = 0; push(V_LIBRARY, 0); tab_ = i; snap(out, tabs[i]); }
    depth_ = 0; push(V_LIBRARY, 0); push(V_ALBUM, 0); snap(out, "album");
    depth_ = 0; push(V_LIBRARY, 0); push(V_ARTIST, 0); snap(out, "artist");
    int own_pl = 0;   /* the first one made here, after Favourites and the automatic ones */
    for (int i = lib->nplaylists - 1; i > 0; i--) if (PLAYLIST_OWN(&lib->playlists[i])) own_pl = i;
    if (own_pl) { depth_ = 0; push(V_LIBRARY, 0); push(V_PLAYLIST, own_pl); snap(out, "playlist"); }
    for (int i = 1; i < 4; i++) { char nm[32]; snprintf(nm, sizeof nm, "playlist-auto%d", i); depth_ = 0; push(V_LIBRARY, 0); push(V_PLAYLIST, i); snap(out, nm); }
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); snap(out, "now");
    S.shuf = 1; S.rep = 2; S.st = ST_PAUSED; S.bt[0] = 0; volpanel_ = 1; snap(out, "now-volume");
    volpanel_ = 0; S.shuf = 0; S.rep = 0; S.st = ST_PLAYING;
    { Hit hm = { { 0 }, A_NOW_MENU, 0, 1 }; if (long_press(&hm)) snap(out, "now-menu"); sheet_close(); }
    push(V_QUEUE, 0); snap(out, "queue");
    sleeping_ = 1; snap(out, "sleep"); sleeping_ = 0;

    /* new in 0.2 */
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 4; snap(out, "library-folders");
    { int f = folder_of(MUSIC_DIR "/Erik Satie"); push(V_FOLDER, f < 0 ? 0 : f); } snap(out, "folder");
    Hit h = { { 0 }, A_PLAY_SONG, 3, 1 };
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 2;
    long_press(&h); snap(out, "sheet-song");
    sheet_act(2); snap(out, "sheet-playlists");
    sheet_close();
    {   /* the tag editor; nothing is written */
        Hit ha = { { 0 }, A_OPEN_ALBUM, lib->tracks[library_find(lib, lib->tracks[lib->songs[3]].path)].alb, 1 };
        long_press(&h);
        for (int i = 0; i < sheet_.n; i++) if (sheet_.items[i].act == SA_EDIT_TAGS) { sheet_act(i); break; }
        snap(out, "tags-one"); tag_act(TA_FIELD + TF_ARTIST); snprintf(kb_text, sizeof kb_text, "D"); snap(out, "tags-artist"); pop();
        tag_set(0, TF_TITLE, "A better title"); snap(out, "tags-changed"); open_tag_cover(); snap(out, "tags-cover"); sheet_close();
        pop(); snap(out, "tags-leave"); sheet_close(); tags_free(); depth_ = 1;
        long_press(&ha);
        for (int i = 0; i < sheet_.n; i++) if (sheet_.items[i].act == SA_EDIT_TAGS) { sheet_act(i); break; }
        snap(out, "tags-many"); tag_act(TA_FILL); snap(out, "tags-fill"); sheet_close(); tag_fill(TFILL_NAMES); tag_fill(TFILL_NUMBER); toast_[0] = 0;
        tag_act(TA_SONGS); snap(out, "tags-list"); tag_act(TA_SONG); snap(out, "tags-of-many");
        ed_.busy = 's'; ed_.part = 0.4; snap(out, "tags-saving"); ed_.busy = 0; tags_free(); depth_ = 1;
    }
    Hit hp = { { 0 }, A_OPEN_PLAYLIST, own_pl, 1 };
    long_press(&hp); snap(out, "sheet-playlist"); sheet_close();
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0);
    S.fetch = 300; snprintf(S.fnote, sizeof S.fnote, "Studio Mac: Cutting out the non-music parts");
    snap(out, "now-helper"); S.fetch = -1; S.fnote[0] = 0;
    S.sleep = 1380; snap(out, "now-sleep");
    open_sleep_sheet(); snap(out, "sheet-sleep"); sheet_close();
    kb_ntracks = 1; snprintf(kb_text, sizeof kb_text, "Rainy evening"); kb_shift = 0;
    push(V_KEYBOARD, 0); snap(out, "keyboard"); pop();
    srch_kb = 1; srch_text[0] = 0; search_run(); push(V_SEARCH, 0); snap(out, "search-empty");
    snprintf(srch_text, sizeof srch_text, "gn"); search_run(); snap(out, "search-typing");
    snprintf(srch_text, sizeof srch_text, "debussy"); search_run(); srch_kb = 0; snap(out, "search-results");
    snprintf(srch_text, sizeof srch_text, "zzq"); search_run(); srch_kb = 1; snap(out, "search-none"); pop();
    push(V_SEARCH, 0); srch_kb = 1; srch_text[0] = 0; kb_press('r', 0); kb_press('e', 0);
    for (int i = 0; i < nhits; i++) if (hits[i].act == A_KEY && hits[i].arg == 'e') { Hit e = hits[i]; kb_hold(&e); break; }
    snap(out, "kb-accents"); kb_alt_[0] = 0;
    kb_press(KC_SHIFT, 0); kb_press(KC_SHIFT, 0); snap(out, "kb-caps");
    kb_shift = 0; kb_sym = 1; snap(out, "kb-symbols"); kb_sym = 0;
    for (const char *p = "quiem in d minor the berlin philharmonic 1961"; *p; p++) kb_press(*p, 0);
    snap(out, "kb-long"); kb_caret_to(300); snap(out, "kb-caret"); pop();
    net_have_ = 1;   /* the offer to search the internet, drawn without a helper */
    snprintf(srch_text, sizeof srch_text, "clair"); search_run(); srch_kb = 0; push(V_SEARCH, 0); snap(out, "search-net-row"); pop();
    net_have_ = -1;
    if (!online_helper(NULL)) {   /* phase 2: internet search and radio, against a running helper */
        OnlineStatus os;
        depth_ = 0; push(V_LIBRARY, 0);
        snprintf(srch_text, sizeof srch_text, "daft punk"); net_have_ = -1; srch_kb = 0; search_run(); push(V_SEARCH, 0);
        snap(out, "search-net-offer");
        snprintf(net_q_, sizeof net_q_, "%s", srch_text);
        online_start(ON_SEARCH, NULL, srch_text, srch_text);
        snap(out, "search-net-busy");
        do { usleep(200000); online_status(&os); } while (os.busy);
        online_poll(); snap(out, "search-net-results");
        net_radio_wanted_ = 1;
        online_start(ON_RADIO, "", "Daft Punk Get Lucky", "Get Lucky");
        do { usleep(200000); online_status(&os); } while (os.busy);
        online_poll(); push(V_QUEUE, 0); load_order(); snap(out, "radio-queue");
        al = &lib->albums[0];   /* the library was loaded again */
        t = &lib->tracks[al->tracks[0]];
        (void)t;
    }
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RECENT; snap(out, "library-recent");
    push(V_NOW, 0); lyrics_on_ = 1; snap(out, "now-lyrics"); lyrics_on_ = 0; snap(out, "now-lyrics-off"); pop();
    push(V_SETTINGS, 0); open_servers(); snap(out, "servers"); snap_servers(out);
    open_add_server(); snprintf(add_text_[0], sizeof add_text_[0], "192.168.0.20:8096"); snprintf(add_text_[1], sizeof add_text_[1], "sam");
    snprintf(add_text_[2], sizeof add_text_[2], "hunter2"); add_field_ = 2; kb_sym = 1; snap(out, "srv-add");
    kb_sym = 0; add_type_ = SRV_PLEX; snap(out, "srv-add-plex");
    /* Sleeve Helper: find, type an address, type the code */
    {
        Browse *b;
        browse_lock(&b);
        b->nfound = remote_helper_discover(b->found, MAX_FOUND, 1500);
        browse_unlock();
    }
    add_type_ = SRV_HELPER; hlp_step_ = 0; snap(out, "helper-find");
    hlp_step_ = 1; snprintf(add_text_[0], sizeof add_text_[0], "192.168.0.20:4540"); add_field_ = 0; kb_sym = 0; snap(out, "helper-address");
    hlp_step_ = 2; snprintf(hlp_name_, sizeof hlp_name_, "Studio Mac"); snprintf(hlp_code_, sizeof hlp_code_, "482"); snap(out, "helper-code");
    {
        Browse *b;
        browse_lock(&b);
        snprintf(b->link.code, sizeof b->link.code, "BSDD-RBGM");
        snprintf(b->link.page, sizeof b->link.page, "https://music.example.com/link");
        snprintf(b->link.open, sizeof b->link.open, "https://music.example.com/link?code=BSDD-RBGM");
        b->kind = RQ_LINK; b->busy = 1;
        browse_unlock();
        hlp_step_ = 5; snap(out, "helper-link");
        cfg.theme = THEME_DARK; apply_display(); snap(out, "helper-link-dark"); cfg.theme = THEME_LIGHT; apply_display();
        browse_lock(&b); b->busy = 0; snprintf(b->err, sizeof b->err, "The code expired"); browse_unlock();
        snap(out, "helper-link-expired");
        browse_lock(&b); b->kind = RQ_FIND; snprintf(b->err, sizeof b->err, "That address needs https"); browse_unlock();
        hlp_step_ = 1; snap(out, "helper-address-error");
        browse_lock(&b); b->kind = RQ_NONE; b->err[0] = 0; browse_unlock();
        wifi_ok_ = 0; depth_--; snap(out, "servers-offline"); depth_++; wifi_ok_ = 1;
    }
    hlp_step_ = 0; hlp_code_[0] = 0; kb_sym = 0; add_type_ = SRV_JELLYFIN; pop(); pop();
    for (int a = 0; a < lib->nalbums; a++) if (lib->albums[a].remote && lib->albums[a].art_path) { push(V_ALBUM, a); snap(out, "album-remote"); pop(); break; }
    open_upload(); snap(out, "upload"); pop(); pop();
    /* new in 0.4 */
    static const char *pgs[] = { 0, "set-library", "set-sound", "set-playback", "set-display", "set-add", "set-storage", "set-spotify", "set-scrobble",
                                 "set-backup", "set-buttons", "set-about" };
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT); snap(out, "settings");
    cfg.bass = 4; cfg.band[3].gain = -20; cfg.balance = -3;
    for (int pg = 1; pg < NPAGES; pg++) { open_settings_page(pg); snap(out, pgs[pg]); pop(); }
    cfg.bass = cfg.band[3].gain = cfg.balance = 0;
    open_settings_page(PG_BUTTONS); button_edit_ = HB_N + HB_NEXT; open_choice(SET_BUTTON); snap(out, "choice-button"); sheet_close(); pop();
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_SOUND); push(V_EQ, 0); snap(out, "eq-flat");
    eq_import("Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\nFilter 2: ON PK Fc 160 Hz Gain -3.1 dB Q 0.6\n"
              "Filter 3: ON PK Fc 910 Hz Gain 1.4 dB Q 1.80\nFilter 4: ON PK Fc 2100 Hz Gain -4.2 dB Q 2.1\n"
              "Filter 5: ON PK Fc 3800 Hz Gain 6.0 dB Q 2.5\nFilter 6: ON PK Fc 5200 Hz Gain -2.0 dB Q 5.0\n"
              "Filter 7: ON PK Fc 60 Hz Gain -1.0 dB Q 1\nFilter 8: ON PK Fc 7000 Hz Gain 2.2 dB Q 3\n"
              "Filter 9: ON PK Fc 9000 Hz Gain -3.3 dB Q 3\nFilter 10: ON HSC Fc 10000 Hz Gain -4 dB Q 0.7\n", cfg.band, &cfg.nband);
    cfg.band[6].off = 1;
    TOP.id = 4; snap(out, "eq-bands"); open_choice(SET_EQ_LOAD); snap(out, "eq-load"); sheet_close();
    eq_act(EQ_TYPE + EQF_HZ); snap(out, "eq-type"); pop();
    pop(); snap(out, "set-sound-ten");
    eq_default(cfg.band, &cfg.nband);
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT); open_settings_page(PG_DISPLAY); open_choice(SET_TIMEOUT); snap(out, "choice"); sheet_close();
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_GENRES; snap(out, "library-genres");
    if (lib->ngenres) { push(V_GENRE, 0); snap(out, "genre"); }
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; open_choice(CH_SORT + TAB_ALBUMS); snap(out, "sort-sheet");
    sheet_act(2); snap(out, "albums-newest"); sort_[TAB_ALBUMS] = 0; ord_gen_ = -1;
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); open_bt_sheet(); snap(out, "bt-sheet"); sheet_close();
    sleep_soft_ = 1; sleeping_ = 1; snap(out, "sleep-soft"); sleeping_ = 0; sleep_soft_ = 0;
    cfg.status_bar = 1; depth_ = 0; push(V_LIBRARY, 0); snap(out, "statusbar-library");
    push(V_ALBUM, 0); open_home_sheet(); snap(out, "home-sheet"); sheet_close();
    push(V_NOW, 0); S.st = ST_PLAYING; snap(out, "statusbar-now"); cfg.status_bar = 0;
    depth_ = 0; push(V_LIBRARY, 0); open_panel(); snap(out, "panel"); push(V_PANEL, 1); snap(out, "panel-bt");
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); open_panel(); snap(out, "panel-now");
    depth_ = 0; push(V_LIBRARY, 0); push(V_INFO, al->tracks[0]); snap(out, "info");
    for (int i = 0; i < lib->ntracks; i++) if (lib->tracks[i].ralbum) { push(V_INFO, i); snap(out, "info-remote"); pop(); break; }
    cfg.theme = THEME_DARK; apply_display();
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 0; snap(out, "dark-library"); push(V_NOW, 0); snap(out, "dark-now");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 2; snap(out, "dark-songs");
    cfg.theme = THEME_LIGHT; apply_display();
    toast("Added to Evening"); depth_ = 0; push(V_LIBRARY, 0); tab_ = 3; snap(out, "toast");
    depth_ = 0; push(V_EMPTY, 0); snap(out, "empty");

    /* new in 0.5: podcasts and radio (sample data in the test folder) */
    toast_[0] = 0;
    cfg.tabs = (1u << NTAB_KINDS) - 1 & ~(1u << TAB_GENRES);
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_PODCASTS; snap(out, "library-podcasts");
    tab_ = TAB_RADIO; snap(out, "library-radio");
    feeds_reload();
    eps_reload(nfeeds_ ? feeds_[0].key : "");
    if (nfeeds_) { open_show(feeds_[0].key); snap(out, "podcast-show"); }
    {
        PodStatus *ps;
        pod_status_lock(&ps);
        static PodHit ph[] = { { "The Daily", "The New York Times", "https://feeds.simplecast.com/54nAGcIl", "News", 2500 },
                               { "Radiolab", "WNYC Studios", "https://feeds.simplecast.com/EmVW7VGp", "Science", 600 },
                               { "99% Invisible", "Roman Mars", "https://feeds.simplecast.com/BqbsxVfO", "Design", 600 },
                               { "In Our Time", "BBC Radio 4", "https://podcasts.files.bbci.co.uk/b006qykl.rss", "History", 1000 } };
        ps->hits = ph;
        ps->nhits = (int)ARRAY_LEN(ph);
        pod_status_unlock();
        RadioStatus *rs;
        radio_status_lock(&rs);
        static Station rh[] = { { "Radio Swiss Jazz", "http://stream.srg-ssr.ch/m/rsj/mp3_128", "", "jazz,smooth jazz", "CH", "MP3", "", 128 },
                                { "FIP", "https://icecast.radiofrance.fr/fip-hifi.aac", "", "eclectic,jazz", "FR", "AAC", "", 192 },
                                { "SomaFM Groove Salad", "https://ice1.somafm.com/groovesalad-128-mp3", "", "ambient,chillout", "US", "MP3", "", 128 },
                                { "BBC World Service", "http://stream.live.vc.bbcmedia.co.uk/bbc_world_service", "", "news,talk", "GB", "MP3", "", 56 } };
        rs->hits = rh;
        rs->nhits = (int)ARRAY_LEN(rh);
        radio_status_unlock();
        depth_ = 0; push(V_LIBRARY, 0); find_text_[0] = 0; find_kb_ = 0; push(V_POD_FIND, 0); snap(out, "podcast-find");
        snprintf(find_text_, sizeof find_text_, "history"); find_kb_ = 1; snap(out, "podcast-find-kb");
        depth_ = 0; push(V_LIBRARY, 0); find_text_[0] = 0; find_kb_ = 0; rchip_ = 1; push(V_RAD_FIND, 0); snap(out, "radio-find");
        pod_status_lock(&ps); ps->hits = NULL; ps->nhits = 0; pod_status_unlock();
        radio_status_lock(&rs); rs->hits = NULL; rs->nhits = 0; radio_status_unlock();
    }
    stations_reload();
    memset(&S, 0, sizeof S);
    S.ok = 1; S.st = ST_PLAYING; S.n = 3; S.fetch = -1; S.live = 1;
    snprintf(S.path, sizeof S.path, "%s", nstations_ ? stations_[0].url : "http://stream.example.com/live");
    snprintf(S.ltitle, sizeof S.ltitle, "Miles Davis - So What");
    snprintf(ctx_kind, sizeof ctx_kind, "RADIO"); snprintf(ctx_name, sizeof ctx_name, "Your stations");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RADIO; snap(out, "library-radio-playing");
    push(V_NOW, 0); snap(out, "now-radio");
    S.live = 2; S.ltitle[0] = 0; snap(out, "now-radio-connecting");
    if (nfeeds_ && neps_) {
        S.live = 0;
        pod_path(feeds_[0].key, eps_[0].id, S.path, sizeof S.path);
        S.pos = 754; S.dur = 2890;
        snprintf(ctx_kind, sizeof ctx_kind, "PODCAST"); snprintf(ctx_name, sizeof ctx_name, "%s", feeds_[0].title);
        snap(out, "now-podcast");
        S.speed = cfg.pod_speed = 125; open_choice(SET_POD_SPEED); snap(out, "speed-sheet"); sheet_close(); snap(out, "now-podcast-fast");
        S.sleep = 1800; snap(out, "now-podcast-sleep"); S.sleep = 0;
        int m = MIN(neps_, 6);
        order_ = xcalloc(m, sizeof(int)); order_path_ = xcalloc(m, sizeof(char *)); norder_ = m; order_qv = S.qv;
        for (int i = 0; i < m; i++) {
            char p[64];
            pod_path(feeds_[0].key, eps_[i].id, p, sizeof p);
            order_[i] = -1; order_path_[i] = xstrdup(p);
        }
        push(V_QUEUE, 0); snap(out, "queue-podcast"); pop();
        S.speed = cfg.pod_speed = 100;
        S.fetch = 42; S.pos = 0; S.dur = 0; snap(out, "now-podcast-downloading"); S.fetch = -1;
        sleeping_ = 1; snap(out, "sleep-podcast"); sleeping_ = 0;
    }
    /* bookmarks, headphone sounds, lookup: 0.6 */
    for (int i = 0; i < lib->ntracks; i++) {
        if (!is_book(&lib->tracks[i])) continue;
        const Track *bk = &lib->tracks[i];
        memset(&S, 0, sizeof S);
        S.ok = 1; S.st = ST_PLAYING; S.fetch = -1; S.speed = 100; S.vol = 60; S.pos = 754; S.dur = bk->dur;
        snprintf(S.path, sizeof S.path, "%s", bk->path);
        snprintf(S.bt, sizeof S.bt, "Studio Headphones");
        snprintf(ctx_kind, sizeof ctx_kind, "ALBUM"); snprintf(ctx_name, sizeof ctx_name, "%s", lib->albums[bk->alb].title);
        depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); snap(out, "now-book");
        open_marks(0); snap(out, "marks");
        mark_new_pos_ = 754; kb_text[0] = 0; push(V_KEYBOARD, KB_MARK); snap(out, "mark-new"); pop();
        Hit hm = { { 0 }, A_MARK, 0, 1 };
        if (nmarks_ && long_press(&hm)) { snap(out, "mark-sheet"); sheet_close(); }
        TOP.id = 1; snap(out, "marks-all");
        depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RECENT; snap(out, "recent-marks");
        snprintf(S.sdev, sizeof S.sdev, "%s", S.bt);
        open_settings_page(PG_SOUND); TOP.page = 1; snap(out, "set-sound-2");
        TOP.page = 0; open_choice(SET_PRESET); snap(out, "preset-sheet"); sheet_close();
        depth_ = 0; push(V_LIBRARY, 0); open_settings_page(PG_LIBRARY); TOP.page = 1; snap(out, "set-library-2");
        break;
    }
    for (int i = 0; i < lib->nalbums; i++)
        if (cover_wanted(&lib->albums[i])) {
            Hit ha = { { 0 }, A_OPEN_ALBUM, i, 1 };
            depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; long_press(&ha); snap(out, "sheet-album-nocover"); sheet_close();
            break;
        }
    /* Spotify Connect */
    memset(&S, 0, sizeof S);
    S.ok = 1; S.st = ST_PLAYING; S.fetch = -1; S.speed = 100; S.spot = CONNECT_ONLINE; S.pos = 83; S.dur = 241; S.vol = 60;
    snprintf(S.path, sizeof S.path, "spotify:track:0000000000000000000000");
    snprintf(S.title, sizeof S.title, "Harbour Lights"); snprintf(S.artist, sizeof S.artist, "The Test Band");
    snprintf(S.salbum, sizeof S.salbum, "Sample Album"); snprintf(S.lname, sizeof S.lname, "Phone");
    snprintf(S.suser, sizeof S.suser, "listener");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; snap(out, "library-spotify"); push(V_NOW, 0); snap(out, "now-spotify");
    open_settings_page(PG_BACKUP); nbackups_ = 0;
    backups_[nbackups_++] = (Backup){ .name = "Sleeve", .size = 48200, .made = 1796500000, .signins = 1 };
    backups_[nbackups_++] = (Backup){ .name = "Before restoring", .size = 41800, .made = 1795600000 };
    snap(out, "set-backup"); nbackups_ = 0; pop();
    open_settings_page(PG_ROOT); snap(out, "set-root-2"); pop();
    cfg.spotify = 1; open_settings_page(PG_SPOTIFY); snap(out, "set-spotify-on"); cfg.spotify = 0;
    return 0;
}
#endif
