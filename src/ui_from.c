/* "Playing from" on Now Playing: a tap opens where the music was started.
 * Only its kind and name are kept (ctx_kind, ctx_name, also on disk), so it is
 * looked up by name, and the one with the playing song in it wins. When it is
 * gone, Up next opens. Included by ui.c. */

/* Now Playing steps aside instead of staying underneath, so going back and
 * forth between a song and its album doesn't pile up pages. */
static void leave_now(void)
{
    volpanel_ = 0;
    if (TOP.v == V_NOW && depth_ > 1) depth_--;
}

static int list_has(const int *tr, int n, int t)
{
    for (int i = 0; i < n; i++) if (tr[i] == t) return i;
    return -1;
}

/* An album, a playlist or a genre, at the page with the playing song. */
static enum Present open_playing_list(int v, int id)
{
    int t = cur_track(), n;
    const int *tr;
    leave_now();
    if (TOP.v != v || TOP.id != id) push(v, id);
    view_tracks(&TOP, &tr, &n);
    int at = t >= 0 ? list_has(tr, n, t) : -1;
    if (at >= 0) TOP.page = at / TRACKS_PER;
    return P_NAV;
}

static enum Present open_queue(void)
{
    load_order();
    push(V_QUEUE, 0);
    TOP.page = S.cur / Q_PER;
    return P_NAV;
}

/* A tab of the library; 0 when it can't be shown. */
static int open_tab(int tab)
{
    if (!(cfg.tabs & (1u << tab))) return 0;
    while (depth_ > 1) {
        int d = depth_;
        pop();
        if (depth_ == d) return 1;   /* a page that asks first */
    }
    if (TOP.v != V_LIBRARY) return 0;
    tab_ = tab;
    return 1;
}

static int open_searched(void)
{
    char q[sizeof srch_text];
    const char *p = ctx_name;
    if (!strncmp(p, "\xe2\x80\x9c", 3)) p += 3;
    snprintf(q, sizeof q, "%s", p);
    char *end = strrchr(q, '\xe2');
    if (end && !strcmp(end, "\xe2\x80\x9d")) *end = 0;
    if (!q[0]) return 0;
    int t = cur_track(), there;
    leave_now();
    there = TOP.v == V_SEARCH && !strcmp(srch_text, q);   /* as you left it */
    snprintf(srch_text, sizeof srch_text, "%s", q);
    srch_kb = 0;
    net_have_ = -1;
    search_run();
    if (there) return 1;
    if (TOP.v != V_SEARCH) push(V_SEARCH, 0);
    TOP.page = 0;
    for (int i = 0; t >= 0 && i < nsres_; i++)
        if (sres_[i].type == SR_SONG && sres_[i].idx == t) { TOP.page = i / ((PAGER_Y - SR_TOP) / SR_ROW); break; }
    return 1;
}

static enum Present open_playing_from(void)
{
    char key[12], ep[20];
    int t = cur_track(), found = -1;
    if (!pod_parse_path(S.path, key, ep)) { leave_now(); if (TOP.v != V_PODCAST || strcmp(show_key_, key)) open_show(key); return P_NAV; }
    if (now_kind() == NK_RADIO && t < 0) return open_tab(TAB_RADIO) ? P_NAV : open_queue();
    if (!strcmp(ctx_kind, "ALBUM")) {
        if (t >= 0 && !strcmp(lib->albums[lib->tracks[t].alb].title, ctx_name)) found = lib->tracks[t].alb;
        for (int i = 0; i < lib->nalbums && found < 0; i++) if (!strcmp(lib->albums[i].title, ctx_name)) found = i;
        if (found >= 0) return open_playing_list(V_ALBUM, found);
    } else if (!strcmp(ctx_kind, "PLAYLIST")) {
        for (int i = 0; i < lib->nplaylists; i++) {
            const Playlist *p = &lib->playlists[i];
            if (strcmp(p->name, ctx_name)) continue;
            int has = t >= 0 && list_has(p->tracks, p->n, t) >= 0;
            if (found < 0 || has) found = i;
            if (has) break;
        }
        if (found >= 0) {
            if (lib->playlists[found].autok) library_refresh_auto(lib);
            return open_playing_list(V_PLAYLIST, found);
        }
    } else if (!strcmp(ctx_kind, "GENRE")) {
        for (int i = 0; i < lib->ngenres; i++) if (!strcmp(lib->genres[i].name, ctx_name)) return open_playing_list(V_GENRE, i);
    } else if (!strcmp(ctx_kind, "FOLDER")) {
        if (t >= 0) {   /* the song's own folder, or one around it */
            char *dir = path_dir(lib->tracks[t].path);
            for (int i = folder_of(dir); i >= 0 && found < 0; i = i > 0 ? folders_[i].parent : -1)
                if (!strcmp(folders_[i].name, ctx_name)) found = i;
            free(dir);
        }
        for (int i = 0; i < nfolders_ && found < 0; i++) if (!strcmp(folders_[i].name, ctx_name)) found = i;
        if (found >= 0) {
            leave_now();
            if (TOP.v != V_FOLDER || TOP.id != found) push(V_FOLDER, found);
            return P_NAV;
        }
    } else if (!strcmp(ctx_kind, "SEARCH")) {
        if (open_searched()) return P_NAV;
    } else if (!strcmp(ctx_kind, "SONGS")) {
        if (open_tab(TAB_SONGS)) {
            t = cur_track();   /* the library may have been read again on the way */
            int at = t >= 0 ? list_has(lib->songs, lib->nsongs, t) : -1;
            if (at >= 0) tab_page[TAB_SONGS] = at / LIST_PER;
            return P_NAV;
        }
    } else if (!strcmp(ctx_kind, "BOOKMARK")) {
        open_marks(0);
        return P_NAV;
    }
    return open_queue();
}
