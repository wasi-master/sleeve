/* What taps, long presses and menu choices do. Included by ui.c. */
/* ===================================================================== */
/* Actions                                                                 */
/* ===================================================================== */

static void reload_library(void)
{
    art_flush();
    library_free(lib);
    scan_last = 0;
    settings_load();
    tab_ = cfg.start_tab;
    lib_gen_++;
    lib = library_load(scan_progress, NULL);
    folders_build();
    depth_ = 0;
    push(lib->ntracks || listen_saved() ? V_LIBRARY : V_EMPTY, 0);
}

/* Only at the top, so no open page loses the album or song it shows. */
static int lib_reload_if_dirty(void)
{
    if (!lib_dirty_ || depth_ != 1 || sheet_.kind != SH_NONE || (TOP.v != V_LIBRARY && TOP.v != V_EMPTY)) return 0;
    lib_dirty_ = 0;
    int t = tab_, pg = tab_page[tab_];
    reload_library();
    if (cfg.tabs & (1u << t)) { tab_ = t; tab_page[t] = pg; }
    return 1;
}

/* ---------- long-press menus ---------- */

static int artist_of_album(int a)
{
    for (int i = 0; i < lib->nartists; i++)
        for (int k = 0; k < lib->artists[i].nalbums; k++) if (lib->artists[i].albums[k] == a) return i;
    return -1;
}

static void sheet_set_tracks(const int *t, int n)
{
    free(sheet_.tracks);
    sheet_.tracks = xmalloc(sizeof(int) * (n ? n : 1));
    memcpy(sheet_.tracks, t, sizeof(int) * n);
    sheet_.ntracks = n;
}

static void sheet_open(int kind, const char *title, const char *sub)
{
    sheet_.kind = kind;
    sheet_.n = 0;
    snprintf(sheet_.title, sizeof sheet_.title, "%s", title);
    snprintf(sheet_.sub, sizeof sheet_.sub, "%s", sub ? sub : "");
}

static void build_playlist_sheet(void)
{
    char sub[64];
    snprintf(sub, sizeof sub, "%d song%s", sheet_.ntracks, sheet_.ntracks == 1 ? "" : "s");
    sheet_open(SH_PLAYLISTS, "Add to playlist", sub);
    sheet_item("New playlist\xe2\x80\xa6", SA_NEW_PLAYLIST, 0, 0);
    int per = 8, start = sheet_.page * per, own = 0;   /* servers' playlists change on the service, not here */
    for (int i = 0; i < lib->nplaylists; i++) own += PLAYLIST_OWN(&lib->playlists[i]);
    if (start >= own) start = sheet_.page = 0;
    for (int i = 0, k = 0; i < lib->nplaylists && k < start + per; i++)
        if (PLAYLIST_OWN(&lib->playlists[i]) && k++ >= start) sheet_item(lib->playlists[i].name, SA_TO_PLAYLIST, i, 0);
    if (own > per) sheet_item("More playlists\xe2\x80\xa6", SA_MORE, 0, 0);
}

static void open_sleep_sheet(void)
{
    sheet_close();
    sheet_open(SH_SLEEP, "Sleep timer", "Fades out, then pauses");
    static const struct { const char *label; int arg; } opts[] = {
        { "Off", 0 }, { "15 minutes", 15 }, { "30 minutes", 30 }, { "45 minutes", 45 },
        { "1 hour", 60 }, { "End of this track", -1 }, { "End of the queue", -2 },
    };
    for (int i = 0; i < (int)ARRAY_LEN(opts); i++) {
        int on = opts[i].arg == 0 ? S.sleep == 0 : opts[i].arg < 0 ? S.sleep == opts[i].arg : 0;
        sheet_item(opts[i].label, SA_SLEEP, opts[i].arg, on);
    }
}

/* What a long press on this hit is about; opens the menu. 0 if nothing. */
static int long_press(const Hit *h)
{
    int one = -1, *many = NULL, n = 0;
    char title[256] = "", sub[256] = "";
    sheet_close();
    sheet_.view = TOP.v; sheet_.view_id = TOP.id; sheet_.pos = -1;
    sheet_.album = sheet_.artist = sheet_.playlist = sheet_.folder = -1;
    switch (h->act) {
    case A_PLAY_SONG: one = lib->songs[h->arg]; break;
    case A_PLAY_FOLDER_TRACK: one = h->arg; break;
    case A_RESUME_BOOK: one = h->arg; break;
    case A_PLAY_SEARCH: if (h->arg < 0 || h->arg >= nsrch_songs_) return 0; one = srch_songs_[h->arg]; break;
    case A_PLAY_IN_VIEW: {
        const int *tr;
        int ntr;
        view_tracks(&TOP, &tr, &ntr);
        if (h->arg < 0 || h->arg >= ntr) return 0;
        one = tr[h->arg];
        if (TOP.v == V_PLAYLIST) { sheet_.playlist = TOP.id; sheet_.pos = h->arg; }
        break;
    }
    case A_JUMP:
        if (h->arg >= norder_) return 0;
        one = order_[h->arg];
        sheet_.pos = h->arg;
        if (one < 0) {   /* an episode or a station: only its place in the queue */
            if (h->arg == S.cur) return 0;
            double d = 0;
            if (order_path_) item_text(order_path_[h->arg], title, sizeof title, sub, sizeof sub, &d);
        }
        break;
    case A_OPEN_ALBUM: {
        Album *al = &lib->albums[h->arg];
        sheet_set_tracks(al->tracks, al->ntracks);
        snprintf(title, sizeof title, "%s", al->title);
        snprintf(sub, sizeof sub, "Album \xc2\xb7 %s", al->artist);
        sheet_.artist = artist_of_album(h->arg);
        break;
    }
    case A_OPEN_ARTIST: {
        Artist *ar = &lib->artists[h->arg];
        for (int k = 0; k < ar->nalbums; k++) {
            Album *al = &lib->albums[ar->albums[k]];
            many = xrealloc(many, sizeof(int) * (n + al->ntracks));
            memcpy(many + n, al->tracks, sizeof(int) * al->ntracks);
            n += al->ntracks;
        }
        sheet_set_tracks(many, n);
        free(many);
        snprintf(title, sizeof title, "%s", ar->name);
        snprintf(sub, sizeof sub, "Artist \xc2\xb7 %d songs", n);
        break;
    }
    case A_OPEN_PLAYLIST: {
        Playlist *pl = &lib->playlists[h->arg];
        sheet_set_tracks(pl->tracks, pl->n);
        snprintf(title, sizeof title, "%s", pl->name);
        snprintf(sub, sizeof sub, "Playlist \xc2\xb7 %d songs", pl->n);
        sheet_.playlist = h->arg;
        break;
    }
    case A_OPEN_FOLDER: {
        many = folder_all(h->arg, &n);
        sheet_set_tracks(many, n);
        free(many);
        snprintf(title, sizeof title, "%s", folders_[h->arg].name);
        snprintf(sub, sizeof sub, "Folder \xc2\xb7 %d songs", n);
        break;
    }
    case A_MARK: return mark_long_press(h->arg);
    default:
        return listen_long_press(h);
    }
    if (one >= 0) {
        Track *t = &lib->tracks[one];
        sheet_set_tracks(&one, 1);
        snprintf(title, sizeof title, "%s", track_title(t));
        snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
        sheet_.album = t->hidden ? -1 : t->alb;
        sheet_.artist = t->hidden ? -1 : artist_of_album(t->alb);
    }
    if (!sheet_.ntracks && h->act != A_OPEN_PLAYLIST && h->act != A_JUMP) return 0;
    sheet_open(SH_ITEM, title, sub);
    if (h->act == A_JUMP) {
        if (sheet_.pos != S.cur) {
            sheet_item("Play next", SA_Q_NEXT, 0, 0);
            sheet_item("Remove from queue", SA_Q_REMOVE, 0, 0);
        }
    } else if (sheet_.ntracks) {
        sheet_item("Play next", SA_PLAY_NEXT, 0, 0);
        sheet_item("Add to queue", SA_ADD_QUEUE, 0, 0);
    }
    if (sheet_.ntracks) sheet_item("Add to playlist\xe2\x80\xa6", SA_ADD_PLAYLIST, 0, 0);
    if (sheet_.pos >= 0 && sheet_.playlist >= 0 && PLAYLIST_OWN(&lib->playlists[sheet_.playlist])) {
        if (sheet_.pos > 0) sheet_item("Move up", SA_PL_UP, 0, 0);
        if (sheet_.pos < lib->playlists[sheet_.playlist].n - 1) sheet_item("Move down", SA_PL_DOWN, 0, 0);
        sheet_item("Remove from this playlist", SA_PL_REMOVE, 0, 0);
    }
    if (sheet_.album >= 0 && !(TOP.v == V_ALBUM && TOP.id == sheet_.album)) sheet_item("Go to album", SA_GOTO_ALBUM, 0, 0);
    if (sheet_.artist >= 0 && !(TOP.v == V_ARTIST && TOP.id == sheet_.artist)) sheet_item("Go to artist", SA_GOTO_ARTIST, 0, 0);
    if (h->act == A_OPEN_PLAYLIST && h->arg > 0 && PLAYLIST_OWN(&lib->playlists[h->arg])) sheet_item("Delete playlist", SA_DELETE_PL, 0, 0);
    if (h->act == A_OPEN_PLAYLIST && lib->playlists[h->arg].rid) {
        const Playlist *pl = &lib->playlists[h->arg];
        if (remote_keep(pl->srv, pl->rid, -1)) sheet_item("Stop keeping on this Kindle", SA_UNKEEP_PL, h->arg, 0);
        else sheet_item("Keep on this Kindle", SA_KEEP_PL, h->arg, 0);
    }
    if (h->act == A_OPEN_ALBUM && lib->albums[h->arg].remote) sheet_item("Keep offline", SA_KEEP_OFFLINE, h->arg, 0);
    if (one >= 0 && !online_helper(NULL)) sheet_item("Song radio", SA_RADIO, one, 0);
    if (h->act == A_OPEN_ALBUM) {
        const Album *al = &lib->albums[h->arg];
        if (is_found_cover(al)) sheet_item("Remove this cover", SA_ART_FORGET, h->arg, 0);
        else if (cover_wanted(al)) sheet_item("Find a cover", SA_ART_FIND, h->arg, 0);
    }
    if (one >= 0 && !lib->tracks[one].ralbum && !is_book(&lib->tracks[one])) {
        if (has_found_lyrics(lib->tracks[one].path)) sheet_item("Remove these lyrics", SA_LYR_FORGET, one, 0);
        else if (!own_lyrics(lib->tracks[one].path)) sheet_item("Find lyrics", SA_LYR_FIND, one, 0);
    }
    if (sheet_.ntracks && tags_editable(sheet_.tracks, sheet_.ntracks)) sheet_item("Edit tags", SA_EDIT_TAGS, 0, 0);
    if (one >= 0) sheet_item("File info", SA_FILE_INFO, one, 0);
    if (!sheet_.n) { sheet_close(); return 0; }
    return 1;
}

static void write_tracks(const char *file, const int *t, int n)
{
    FILE *f = fopen(file, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", lib->tracks[t[i]].path);
    fclose(f);
}

static enum Present sheet_act(int i)
{
    if (i < 0 || i >= sheet_.n) return P_UPDATE;
    SheetItem it = sheet_.items[i];
    if (it.act >= SA_POD_NEXT && it.act <= SA_RAD_REMOVE) return listen_sheet_act(it.act);
    const char *edit = DATA_DIR "/edit.m3u";
    int n = sheet_.ntracks;
    char what[64];
    if (n == 1) snprintf(what, sizeof what, "\xe2\x80\x9c%.40s\xe2\x80\x9d", track_title(&lib->tracks[sheet_.tracks[0]]));
    else if (!n && it.act == SA_Q_NEXT) snprintf(what, sizeof what, "\xe2\x80\x9c%.40s\xe2\x80\x9d", sheet_.title);
    else snprintf(what, sizeof what, "%d songs", n);
    switch (it.act) {
    case SA_CHOICE: { int id = sheet_.choice; sheet_close(); return choice_set(id, it.arg); }
    case SA_BT_DEV: case SA_BT_NEW: case SA_BT_SCAN: case SA_BT_POWER: return bt_sheet_act(it.act, it.arg);
    case SA_HOME_LIB:
        volpanel_ = 0;
        while (depth_ > 1) pop();
        tab_page[tab_] = 0;
        return P_NAV;
    case SA_HOME_KINDLE: quit_ = 1; return P_UPDATE;
    case SA_QUIT_ALL: ipcf("QUIT"); quit_ = 1; return P_UPDATE;   /* the music stops too */
    case SA_FILE_INFO: sheet_close(); push(V_INFO, it.arg); return P_NAV;
    case SA_EDIT_TAGS: {
        int *t = sheet_.tracks;
        sheet_.tracks = NULL;
        sheet_close();
        open_tags(t, n);
        free(t);
        return P_NAV;
    }
    case SA_KEEP_OFFLINE: sheet_close(); return keep_offline(it.arg);
    case SA_LYR_FIND: sheet_close(); find_lyrics_now(it.arg); return P_UPDATE;
    case SA_LYR_FORGET: sheet_close(); remove_found_lyrics(lib->tracks[it.arg].path); return P_UPDATE;
    case SA_ART_FIND: sheet_close(); find_cover_now(it.arg); return P_UPDATE;
    case SA_ART_FORGET: sheet_close(); remove_found_cover(it.arg); return P_UPDATE;
    case SA_MARK_RENAME: sheet_close(); mark_rename(); return P_NAV;
    case SA_MARK_DELETE: sheet_close(); mark_delete(); return P_UPDATE;
    case SA_RADIO: {
        const Track *t = &lib->tracks[it.arg];
        Server hs;
        char key[12], id[120] = "", q[300], what[300];
        online_helper(&hs);
        remote_server_key(&hs, key);
        size_t kl = strlen(key);
        if (!strncmp(t->path, "srv:", 4) && !strncmp(t->path + 4, key, kl) && t->path[4 + kl] == '/')
            snprintf(id, sizeof id, "%s", t->path + 5 + kl);
        snprintf(q, sizeof q, "%s %s", track_artist(t), track_title(t));
        snprintf(what, sizeof what, "%s", track_title(t));
        sheet_close();
        net_radio_wanted_ = 1;
        online_start(ON_RADIO, id, q, what);
        toast("Starting a radio from \xe2\x80\x9c%.60s\xe2\x80\x9d\xe2\x80\xa6", what);
        return P_UPDATE;
    }
    case SA_KEEP_PL: case SA_UNKEEP_PL: {
        const Playlist *pl = &lib->playlists[it.arg];
        Server sv;
        sheet_close();
        if (remote_server_for(pl->srv, &sv)) { toast("That server isn't set up any more"); return P_UPDATE; }
        if (it.act == SA_UNKEEP_PL) {
            remote_keep(pl->srv, pl->rid, 0);
            toast("%s won't download new songs", pl->name);
            return P_UPDATE;
        }
        remote_keep(pl->srv, pl->rid, 1);
        download_playlist(&sv, pl->rid, pl->name);
        toast("Downloading %s", pl->name);
        return P_UPDATE;
    }
    case SA_PLAY_NEXT:
        write_tracks(edit, sheet_.tracks, n);
        ipcf("PLAYNEXT %s", edit);
        toast("%s plays next", what);
        break;
    case SA_ADD_QUEUE:
        write_tracks(edit, sheet_.tracks, n);
        ipcf("ADD %s", edit);
        toast("Added %s to the queue", what);
        break;
    case SA_ADD_PLAYLIST:
        sheet_.page = 0;
        build_playlist_sheet();
        return P_UPDATE;
    case SA_MORE:
        sheet_.page++;
        build_playlist_sheet();
        return P_UPDATE;
    case SA_TO_PLAYLIST:
        playlist_add(lib, it.arg, sheet_.tracks, n);
        toast("Added to %s", lib->playlists[it.arg].name);
        break;
    case SA_NEW_PLAYLIST:
        free(kb_tracks);
        kb_tracks = sheet_.tracks;
        kb_ntracks = n;
        sheet_.tracks = NULL;
        kb_text[0] = 0;
        kb_shift = 1;
        sheet_close();
        push(V_KEYBOARD, 0);
        return P_NAV;
    case SA_PL_REMOVE:
        playlist_remove(lib, sheet_.playlist, sheet_.pos);
        toast("Removed from %s", lib->playlists[sheet_.playlist].name);
        break;
    case SA_PL_UP: case SA_PL_DOWN:
        playlist_move(lib, sheet_.playlist, sheet_.pos, sheet_.pos + (it.act == SA_PL_UP ? -1 : 1));
        break;
    case SA_Q_NEXT:
        ipcf("MOVE %d %d", sheet_.pos, sheet_.pos < S.cur ? S.cur : S.cur + 1);
        status_refresh();
        load_order();
        toast("%s plays next", what);
        break;
    case SA_Q_REMOVE:
        ipcf("REMOVE %d", sheet_.pos);
        status_refresh();
        load_order();
        break;
    case SA_GOTO_ALBUM: { int a = sheet_.album; sheet_close(); push(V_ALBUM, a); return P_NAV; }
    case SA_GOTO_ARTIST: { int a = sheet_.artist; sheet_close(); push(V_ARTIST, a); return P_NAV; }
    case SA_DELETE_PL: {
        int pl = sheet_.playlist;
        char t[300];
        snprintf(t, sizeof t, "Delete \xe2\x80\x9c%s\xe2\x80\x9d?", lib->playlists[pl].name);
        sheet_open(SH_CONFIRM_DELETE, t, "The songs stay in your library.");
        sheet_.playlist = pl;
        sheet_item("Delete playlist", SA_DELETE_YES, 0, 0);
        sheet_item("Keep it", 0, 0, 0);
        return P_UPDATE;
    }
    case SA_DELETE_YES: {
        char name[200];
        snprintf(name, sizeof name, "%s", lib->playlists[sheet_.playlist].name);
        if (playlist_delete(lib, sheet_.playlist) == 0) {
            while (depth_ > 1 && (TOP.v == V_PLAYLIST)) pop();
            toast("Deleted %s", name);
        } else toast("Couldn't delete %s", name);
        sheet_close();
        return P_NAV;
    }
    case SA_SLEEP:
        if (it.arg == -1) ipcf("SLEEP track");
        else if (it.arg == -2) ipcf("SLEEP queue");
        else ipcf("SLEEP %d", it.arg);
        status_refresh();
        if (it.arg == 0) toast("Sleep timer off");
        else if (it.arg > 0) toast("Music pauses in %d minutes", it.arg);
        else toast("Music pauses at the end of the %s", it.arg == -1 ? "track" : "queue");
        break;
    }
    sheet_close();
    return P_UPDATE;
}

static void page_turn(int d)
{
    if (TOP.v == V_LIBRARY) tab_page[tab_] += d;
    else TOP.page += d;
}


static enum Present act(Hit *h, int x);

/* Sliders follow the finger: these hits take drags instead of swipes. */
static int is_draggable(const Hit *h)
{
    return h->act == A_SEEK || h->act == A_SET_EQV || h->act == A_SET_BALV || h->act == A_EQ_DOT ||
           ((h->act == A_PN_FL || h->act == A_PN_AMBER || h->act == A_PN_VOL) && h->arg == -1);
}

/* What a drag shows before the finger lifts. The seek waits for the lift;
 * light, volume and the equalizer change as you go. */
static enum Present drag_preview(Hit *h, int x, int y)
{
    if (h->act == A_SEEK) {
        if (S.dur <= 0) return -1;
        S.pos = CLAMP((double)(x - PADX) / CW, 0, 1) * S.dur;
        seek_hold_pos_ = S.pos;
        seek_hold_until_ = now_ms() + 10000;
        snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", S.path);
        return P_FAST;
    }
    if (h->act == A_SET_EQV) return eq_drag(h->arg, y, 0);
    if (h->act == A_SET_BALV) return bal_drag(x, 0);
    if (h->act == A_EQ_DOT) return eq_dot(h->arg, x, y, 0);
    return act(h, x);
}

static enum Present act(Hit *h, int x)
{
    Frame *f = &TOP;
    if (f->v == V_FOLDER && (h->act == A_PLAY_VIEW || h->act == A_SHUFFLE_VIEW)) {
        int n, *all = folder_all(f->id, &n);
        play_list(all, n, h->act == A_PLAY_VIEW ? 0 : -1, h->act == A_SHUFFLE_VIEW, "FOLDER", folders_[f->id].name);
        free(all);
        return P_NAV;
    }
    if (h->act >= A_SRV_SYNC && h->act <= A_HLP_DIGIT) return srv_act(h, x);
    if (h->act >= A_PN_FL && h->act <= A_PN_PAIR) return panel_act(h, x);
    if (h->act >= A_POD_FIND && h->act <= A_LIVE_FAV) return listen_act(h, x);
    switch (h->act) {
    case A_NONE: return -1;
    case A_KEEP_OFFLINE: return keep_offline(h->arg);
    case A_OPEN_FOLDER: push(V_FOLDER, h->arg); return P_NAV;
    case A_PLAY_FOLDER_TRACK: {
        char *dir = path_dir(lib->tracks[h->arg].path);
        int fi = folder_of(dir);
        free(dir);
        if (fi < 0) return P_UPDATE;
        Folder *fd = &folders_[fi];
        int at = 0;
        for (int i = 0; i < fd->ntracks; i++) if (fd->tracks[i] == h->arg) at = i;
        play_list(fd->tracks, fd->ntracks, at, 0, "FOLDER", fd->name);
        return P_NAV;
    }
    case A_SLEEPMENU: open_sleep_sheet(); return P_UPDATE;
    case A_SHEET: return sheet_act(h->arg);
    case A_SHEET_CLOSE: sheet_close(); return P_UPDATE;
    case A_KEY: return kb_press(h->arg, x);
    case A_KB_CANCEL: pop(); return P_NAV;
    case A_SEARCH: srch_kb = 1; srch_text[0] = 0; net_have_ = -1; search_run(); push(V_SEARCH, 0); return P_NAV;
    case A_SEARCH_FIELD: kb_alt_[0] = 0; kb_caret_to(x); if (srch_kb) return P_FAST; srch_kb = 1; return P_NAV;
    case A_KB_CARET: kb_alt_[0] = 0; kb_caret_to(x); return P_FAST;
    case A_KB_ALT: return kb_alt_pick(h->arg);
    case A_SEARCH_CLEAR: srch_text[0] = 0; srch_kb = 1; search_run(); f->page = 0; return P_NAV;
    case A_NET_SEARCH:
        snprintf(net_q_, sizeof net_q_, "%s", srch_text);
        free(net_tracks_); net_tracks_ = NULL; nnet_ = 0;
        net_radio_wanted_ = 0;
        online_start(ON_SEARCH, NULL, srch_text, srch_text);
        srch_kb = 0;
        return P_UPDATE;
    case A_SETTINGS: push(V_SETTINGS, PG_ROOT); return P_NAV;
    case A_UPLOAD: open_upload(); return P_NAV;
    case A_SPEED: open_choice(now_kind() == NK_POD ? SET_POD_SPEED : CH_BOOK_SPEED); return P_UPDATE;
    case A_LYRICS: lyrics_on_ = !lyrics_on_; lyr_page_ = 0; return P_NAV;
    case A_LYRICS_PAGE: lyr_page_++; return P_UPDATE;
    case A_SET: return settings_act(h->arg, 0);
    case A_SET_DEC: return settings_act(h->arg, -1);
    case A_SET_INC: return settings_act(h->arg, 1);
    case A_SET_EQV: return eq_drag(h->arg, drag_y_, 1);
    case A_SET_BALV: return bal_drag(x, 1);
    case A_EQ: return eq_act(h->arg);
    case A_TAG: return tag_act(h->arg);
    case A_TAG_OPEN: { int t = f->id; open_tags(&t, 1); return P_NAV; }
    case A_TAG_PICK: return tag_pick(h->arg);
    case A_EQ_DOT: return eq_dot(h->arg, x, drag_y_, 1);
    case A_SORT: open_choice(CH_SORT + h->arg); return P_UPDATE;
    case A_RESUME_BOOK: {   /* its album from this file on; the daemon picks up the place */
        Album *al = &lib->albums[lib->tracks[h->arg].alb];
        int at = 0;
        for (int k = 0; k < al->ntracks; k++) if (al->tracks[k] == h->arg) at = k;
        play_list(al->tracks, al->ntracks, at, 0, "ALBUM", al->title);
        return P_NAV;
    }
    case A_PLAY_SEARCH: {
        char name[120];
        snprintf(name, sizeof name, "\xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
        play_list(srch_songs_, nsrch_songs_, h->arg, 0, "SEARCH", name);
        return P_NAV;
    }
    case A_MARKS: open_marks(h->arg); return P_NAV;
    case A_MARK: mark_play(h->arg); return P_NAV;
    case A_MARK_ADD: mark_add_here(); return P_NAV;
    case A_MARK_SCOPE: f->id = h->arg; f->page = 0; return P_NAV;
    case A_KB_DONE: {
        if (f->id != KB_PLAYLIST) {
            if (f->id == KB_SERVER) { if (!srv_named()) return P_UPDATE; }
            else if (f->id >= KB_TAG) { if (!tag_typed()) return P_UPDATE; }
            else if (f->id >= KB_EQ_HZ && f->id <= KB_EQ_Q) { if (!eq_typed(f->id - KB_EQ_HZ)) return P_UPDATE; }
            else if (f->id == KB_PRESET) preset_named(); else mark_named(f->id == KB_MARK_RENAME);
            pop();
            return P_NAV;
        }
        int pl = playlist_create(lib, kb_text);
        if (pl >= 0) {
            playlist_add(lib, pl, kb_tracks, kb_ntracks);
            toast("Made %s", lib->playlists[pl].name);
        } else toast("That name doesn't work");
        pop();
        return P_NAV;
    }
    case A_TAB:
        tab_ = h->arg;
        if (f->v == V_EMPTY) {   /* no music: radio and podcasts open the library anyway */
            cfg.tabs |= 1u << tab_;
            depth_ = 0;
            push(V_LIBRARY, 0);
        }
        if (tab_ == TAB_PODCASTS) podcasts_shown();
        if (tab_ == TAB_PLAYLISTS) library_refresh_auto(lib);
        return P_NAV;
    case A_OPEN_ALBUM: push(V_ALBUM, h->arg); return P_NAV;
    case A_OPEN_ARTIST: push(V_ARTIST, h->arg); return P_NAV;
    case A_OPEN_PLAYLIST:
        if (lib->playlists[h->arg].autok) library_refresh_auto(lib);
        push(V_PLAYLIST, h->arg);
        return P_NAV;
    case A_OPEN_GENRE: push(V_GENRE, h->arg); return P_NAV;
    case A_OPEN_PANEL: open_panel(); return P_NAV;
    case A_PLAY_SONG: play_list(lib->songs, lib->nsongs, h->arg, 0, "SONGS", "All songs"); return P_NAV;
    case A_SHUFFLE_SONGS: play_list(lib->songs, lib->nsongs, -1, 1, "SONGS", "All songs"); return P_NAV;
    case A_PLAY_IN_VIEW: case A_PLAY_VIEW: case A_SHUFFLE_VIEW: {
        const int *tr;
        int n;
        view_tracks(f, &tr, &n);
        const char *kind = f->v == V_ALBUM ? "ALBUM" : f->v == V_GENRE ? "GENRE" : "PLAYLIST";
        const char *name = f->v == V_ALBUM ? lib->albums[f->id].title : f->v == V_GENRE ? lib->genres[f->id].name
                                                                                       : lib->playlists[f->id].name;
        int start = h->act == A_PLAY_IN_VIEW ? h->arg : h->act == A_PLAY_VIEW ? 0 : -1;
        play_list(tr, n, start, h->act == A_SHUFFLE_VIEW, kind, name);
        return P_NAV;
    }
    case A_PAGE_PREV: page_turn(-1); return P_NAV;
    case A_PAGE_NEXT: page_turn(1); return P_NAV;
    case A_BACK: volpanel_ = 0; pop(); return P_NAV;
    case A_CLOSE: quit_ = 1; return P_UPDATE;
    case A_NOW: push(V_NOW, 0); return P_NAV;
    case A_TOGGLE: ipcf("TOGGLE"); break;
    case A_NEXT: ipcf("NEXT"); break;
    case A_PREV: ipcf("PREV"); break;
    case A_SHUFFLE: ipcf("SHUFFLE %d", !S.shuf); break;
    case A_REPEAT: ipcf("REPEAT %d", (S.rep + 1) % 3); break;
    case A_SEEK:
        if (S.dur > 0) {
            double t = CLAMP((double)(x - PADX) / CW, 0, 1) * S.dur;
            ipcf("SEEK %.1f", t);
            S.pos = seek_hold_pos_ = t;   /* the bar moves now, not when the seek lands */
            seek_hold_until_ = now_ms() + 10000;
            snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", S.path);
            return P_FAST;
        }
        break;
    case A_FAV: { int t = cur_track(); if (t >= 0) library_toggle_fav(lib, t); break; }
    case A_VOLPANEL: volpanel_ = 1; volpanel_at = now_ms(); break;
    case A_VOL_DOWN: ipcf("VOL %d", MAX(0, S.vol - 10)); volpanel_at = now_ms(); break;
    case A_VOL_UP: ipcf("VOL %d", MIN(100, S.vol + 10)); volpanel_at = now_ms(); break;
    case A_VOL_SET: ipcf("VOL %d", h->arg); volpanel_at = now_ms(); break;
    case A_QUEUE: {
        if (now_kind() == NK_SPOT) { toast("Up next is in the Spotify app"); return P_UPDATE; }
        load_order();
        push(V_QUEUE, 0);
        TOP.page = S.cur / Q_PER;
        return P_NAV;
    }
    case A_JUMP: ipcf("JUMP %d", h->arg); break;
    case A_GOTO_ALBUM: {
        char pk[12], pid[20];
        if (!pod_parse_path(S.path, pk, pid)) { open_show(pk); return P_NAV; }
        int t = cur_track();
        if (t >= 0) push(V_ALBUM, lib->tracks[t].alb);
        if (t >= 0) {
            const Album *al = &lib->albums[lib->tracks[t].alb];
            for (int i = 0; i < al->ntracks; i++) if (al->tracks[i] == t) TOP.page = i / TRACKS_PER;
        }
        return P_NAV;
    }
    case A_BT: open_bt_sheet(); return P_UPDATE;
    case A_RESCAN: reload_library(); return P_NAV;
    }
    status_refresh();
    return P_UPDATE;
}
