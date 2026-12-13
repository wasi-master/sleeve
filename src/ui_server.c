/* One media server's page: everything about it that can be changed. Drawn
 * and tapped like a settings page (PG_SERVER, PG_SRV_OPTS). Included by ui.c. */

static char srv_key_[12];            /* the server on the page */
static long long srv_kept_;          /* its songs kept on this Kindle, in bytes */
static HelperOpts srv_opts_;         /* a helper's own settings, as it last sent them */
static char srv_opts_key_[12], srv_opts_err_[200];
static int srv_asked_, srv_gen_;     /* RQ_LIBS or RQ_OPTS being waited for, and the last answer seen */

static int on_server_page(void) { return TOP.v == V_SETTINGS && TOP.id >= PG_SERVER; }

static const char *srv_page_name(void)
{
    int i = srv_index(srv_key_);
    return TOP.id == PG_SRV_OPTS ? "Helper settings" : i >= 0 ? srv_[i].name : "Server";
}

static int srv_is_https(const Server *s) { return !strncmp(s->url, "https://", 8); }

static void srv_measure(void)
{
    char dir[400];
    snprintf(dir, sizeof dir, "%s/cache/%s", REMOTE_DIR, srv_key_);
    srv_kept_ = du(dir);
}

static void open_server(int i)
{
    remote_server_key(&srv_[i], srv_key_);
    srv_measure();
    srv_asked_ = 0;
    push(V_SETTINGS, PG_SERVER);
}

static void every_name(char *out, size_t cap, int hours, int usual)
{
    if (!hours) hours = usual;
    if (hours < 0) snprintf(out, cap, "Never");
    else if (hours == 1) snprintf(out, cap, "Every hour");
    else if (hours == 24) snprintf(out, cap, "Every day");
    else snprintf(out, cap, "Every %d hours", hours);
}

static IconFn srv_row_icon(int id)
{
    switch (id) {
    case SET_SRV_ON: return ic_cloud;
    case SET_SRV_SYNC: case SET_SRV_RETRY: return ic_refresh;
    case SET_SRV_EVERY: case SET_SRV_HOURS: return ic_clock;
    case SET_SRV_NAME: return ic_doc;
    case SET_SRV_ADDR: return ic_globe;
    case SET_SRV_LOGIN: case SET_SRV_PHONE: return ic_person;
    case SET_SRV_LIB: return ic_library;
    case SET_SRV_RATE: return ic_bars;
    case SET_SRV_OPTS: case SET_SRV_OPT: return ic_sliders;
    case SET_SRV_CLEAR: return ic_storage;
    case SET_SRV_ALL: return ic_download;
    case SET_SRV_REMOVE: return ic_trash;
    }
    return NULL;
}

static int srv_rows(int page, SRow *r)
{
    int n = 0, i = srv_index(srv_key_);
    if (i < 0) { r[n++] = (SRow){ .label = "This server was removed" }; return n; }
    Server *sv = &srv_[i];
    int helper = sv->type == SRV_HELPER, here = local_helper_is(sv);

    if (page == PG_SRV_OPTS) {
        r[n++] = (SRow){ .header = 1, .label = "GETTING SONGS AHEAD" };   /* this Kindle's own, for every server */
        n += ahead_rows(r + n);
        r[n++] = (SRow){ .header = 1, .label = "THE HELPER" };
        if (strcmp(srv_opts_key_, srv_key_)) {
            SRow w = { .label = srv_asked_ ? "Asking the helper\xe2\x80\xa6" : srv_opts_err_[0] ? srv_opts_err_ : "No answer" };
            if (!srv_asked_) { w.id = SET_SRV_RETRY; w.button = "Try again"; }
            r[n++] = w;
            return n;
        }
        for (int k = 0; k < srv_opts_.n; k++) {
            SRow o = { .label = srv_opts_.opt[k].label, .toggle = 1, .on = srv_opts_.opt[k].on, .id = SET_SRV_OPT, .arg = k };
            snprintf(o.sub, sizeof o.sub, "%s", srv_opts_.opt[k].sub);
            r[n++] = o;
        }
        SRow hr = { .label = "Look for new music", .id = SET_SRV_HOURS };
        every_name(hr.value, sizeof hr.value, srv_opts_.hours ? srv_opts_.hours : -1, 0);
        r[n++] = hr;
        SRow se = { .label = "Services", .icon = ic_cloud };
        snprintf(se.sub, sizeof se.sub, "%s", srv_opts_.services[0] ? srv_opts_.services : "None connected");
        r[n++] = se;
        return n;
    }

    SRow on = { .label = "Show its music", .toggle = 1, .on = !sv->off, .id = SET_SRV_ON };
    r[n++] = on;
    if (!sv->off) {
        char sub[300];
        HelperStatus hs;
        srv_status(i, sub, sizeof sub, &hs);
        SRow sy = { .label = "Sync", .id = SET_SRV_SYNC, .button = "Sync" };
        snprintf(sy.sub, sizeof sy.sub, "%.150s", sub);
        r[n++] = sy;
        SRow ev = { .label = "Sync by itself", .id = SET_SRV_EVERY };
        every_name(ev.value, sizeof ev.value, sv->every, helper ? 1 : 12);
        r[n++] = ev;
        if (!helper) {
            SRow lb = { .label = "Music library", .id = SET_SRV_LIB };
            if (srv_asked_ == RQ_LIBS) snprintf(lb.value, sizeof lb.value, "Looking\xe2\x80\xa6");
            else if (sv->libname[0]) snprintf(lb.value, sizeof lb.value, "%.24s%s", sv->libname, strlen(sv->libname) > 24 ? "\xe2\x80\xa6" : "");
            else snprintf(lb.value, sizeof lb.value, "%s", sv->type == SRV_PLEX ? "Choose" : "All");
            r[n++] = lb;
        }
        if (!helper && sv->type != SRV_PLEX) {
            SRow ra = { .label = "Sound quality", .id = SET_SRV_RATE };
            if (sv->rate) snprintf(ra.value, sizeof ra.value, "%d kbps", sv->rate);
            else snprintf(ra.value, sizeof ra.value, "Original");
            r[n++] = ra;
        }
        if (helper) {
            SRow op = { .label = "Helper settings", .id = SET_SRV_OPTS };
            snprintf(op.sub, sizeof op.sub, "Getting songs ahead, search, suggestions");
            r[n++] = op;
        }
        if (here) {
            SRow ph = { .label = "Sign in by phone", .id = SET_SRV_PHONE };
            snprintf(ph.sub, sizeof ph.sub, "YouTube Music and other services");
            r[n++] = ph;
        }
    }
    r[n++] = (SRow){ .header = 1, .label = "DETAILS" };
    SRow nm = { .label = "Name", .id = SET_SRV_NAME };
    snprintf(nm.sub, sizeof nm.sub, "%s", sv->name);
    r[n++] = nm;
    if (!here) {
        SRow ad = { .label = "Address", .id = SET_SRV_ADDR };
        snprintf(ad.sub, sizeof ad.sub, "%.150s", sv->url);
        r[n++] = ad;
    }
    if (helper && sv->away[0] && strcmp(sv->away, sv->url)) {   /* the helper says what it is */
        SRow aw = { .label = "Away from home", .icon = ic_globe };
        snprintf(aw.sub, sizeof aw.sub, "%.150s", sv->away);
        r[n++] = aw;
    }
    SRow lo = { .label = helper ? "Connect again" : "Account", .id = SET_SRV_LOGIN };
    if (helper) snprintf(lo.sub, sizeof lo.sub, "If it stopped letting this Kindle in");
    else if (sv->type == SRV_PLEX) snprintf(lo.sub, sizeof lo.sub, "Sign in again with a code");
    else snprintf(lo.sub, sizeof lo.sub, "%s", sv->user);
    r[n++] = lo;

    r[n++] = (SRow){ .header = 1, .label = "ON THIS KINDLE" };
    if (!sv->off) {
        SRow al = { .label = "Download every album", .id = SET_SRV_ALL, .button = "Download" };
        snprintf(al.sub, sizeof al.sub, "Into the music folder");
        r[n++] = al;
    }
    SRow cl = { .label = "Songs kept after playing", .id = SET_SRV_CLEAR, .button = "Clear" };
    fmt_size(cl.sub, sizeof cl.sub, srv_kept_);
    r[n++] = cl;
    SRow rm = { .label = "Remove this server", .id = SET_SRV_REMOVE, .button = "Remove" };
    snprintf(rm.sub, sizeof rm.sub, "Downloaded albums stay");
    r[n++] = rm;
    return n;
}

static int srv_store(void)
{
    if (!servers_save(srv_, nsrv_)) { srv_saved_ = servers_saved(); return 1; }
    toast("Couldn't save that");
    servers_reload();
    return 0;
}

static enum Present srv_onoff(int i)
{
    Server *sv = &srv_[i];
    sv->off = !sv->off;
    if (!srv_store()) return P_UPDATE;
    if (sv->off && local_helper_is(sv)) local_helper_stop();
    lib_dirty_ = 1;
    toast(sv->off ? "%s is off" : "%s is on", sv->name);
    return P_UPDATE;
}

/* ---- names ---- */

static int srv_named(void)
{
    int i = srv_index(srv_key_);
    if (i < 0) return 1;
    for (int k = 0; k < nsrv_; k++)
        if (k != i && !strcmp(srv_[k].name, kb_text)) { toast("Another server has that name"); return 0; }
    Server *sv = &srv_[i];
    if (!sv->dir[0]) snprintf(sv->dir, sizeof sv->dir, "%s", sv->name);   /* downloads stay in the folder they are in */
    snprintf(sv->name, sizeof sv->name, "%s", kb_text);
    srv_store();
    return 1;
}

/* ---- address and sign-in: the same screens that add a server ---- */

static void srv_edit(int i, int account)
{
    Server sv = srv_[i];
    char key[12];
    remote_server_key(&sv, key);
    open_add_server();
    snprintf(edit_key_, sizeof edit_key_, "%s", key);
    add_type_ = sv.type;
    edit_moving_ = sv.type == SRV_HELPER && !account;
    const char *url = sv.url;
    if (!strncmp(url, "http://", 7)) url += 7;
    snprintf(add_text_[0], sizeof add_text_[0], "%s", url);
    snprintf(add_text_[1], sizeof add_text_[1], "%s", sv.user);
    if (sv.type == SRV_PLEX && !account) add_last_ = 0;
    else if (sv.type != SRV_HELPER) add_field_ = account && sv.type != SRV_PLEX ? 2 : 0;
    else if (edit_moving_) hlp_step_ = 1;
    else if (local_helper_is(&sv)) { hlp_step_ = 3; browse_pair("local", ""); add_sent_ = 1; }
    else if (srv_is_https(&sv)) { hlp_step_ = 1; browse_find(sv.url); add_sent_ = 1; }
    else {
        snprintf(hlp_url_, sizeof hlp_url_, "%s", sv.url);
        snprintf(hlp_name_, sizeof hlp_name_, "%s", sv.name);
        hlp_code_[0] = 0;
        hlp_step_ = 2;
        remote_helper_hello(hlp_url_);
    }
}

/* ---- choices ---- */

static void srv_choice(int id)
{
    int i = srv_index(srv_key_);
    if (i < 0) return;
    Server *sv = &srv_[i];
    char l[40];
    if (id == SET_SRV_EVERY) {
        int usual = sv->type == SRV_HELPER ? 1 : 12, cur = sv->every ? sv->every : usual;
        static const int v[] = { 1, 6, 12, 24, -1 };
        sheet_open(SH_CHOICE, "Sync by itself", "While Sleeve is open");
        for (int k = 0; k < (int)ARRAY_LEN(v); k++) { every_name(l, sizeof l, v[k], 0); choice_add(l, v[k], cur); }
    } else if (id == SET_SRV_HOURS) {
        static const int v[] = { 3, 6, 12, 24 };
        sheet_open(SH_CHOICE, "Look for new music", "In your streaming accounts");
        for (int k = 0; k < (int)ARRAY_LEN(v); k++) { every_name(l, sizeof l, v[k], 0); choice_add(l, v[k], srv_opts_.hours); }
        if (srv_opts_.can_stop) choice_add("Never", 0, srv_opts_.hours);
    } else if (id == SET_SRV_RATE) {
        sheet_open(SH_CHOICE, "Sound quality", "For songs not on the Kindle yet");
        choice_add("Original file", 0, sv->rate);
        choice_add("320 kbps", 320, sv->rate);
        choice_add("192 kbps", 192, sv->rate);
        choice_add("128 kbps, smallest", 128, sv->rate);
    } else if (id == SET_SRV_LIB) {
        Browse *b;
        browse_lock(&b);
        sheet_open(SH_CHOICE, "Music library", NULL);
        if (sv->type != SRV_PLEX) choice_add("All", -1, sv->lib[0] ? -2 : -1);
        for (int k = 0; k < b->nlibs; k++)
            sheet_item(b->libs[k].name, SA_CHOICE, k, !strcmp(b->libs[k].id, sv->type == SRV_PLEX ? sv->uid : sv->lib));
        browse_unlock();
    }
}

static enum Present srv_choice_set(int id, int v)
{
    int i = srv_index(srv_key_);
    if (i < 0) return P_UPDATE;
    Server *sv = &srv_[i];
    if (id == SET_SRV_HOURS) {
        srv_opts_.hours = v;
        browse_opts(sv, "sync_hours", v);
        srv_asked_ = RQ_OPTS;
        return P_UPDATE;
    }
    if (id == SET_SRV_EVERY) sv->every = v;
    if (id == SET_SRV_RATE) sv->rate = v;
    if (id == SET_SRV_LIB) {
        RLib l = { 0 };
        Browse *b;
        browse_lock(&b);
        if (v >= 0 && v < b->nlibs) l = b->libs[v];
        browse_unlock();
        char *to = sv->type == SRV_PLEX ? sv->uid : sv->lib;
        int moved = strcmp(to, l.id) != 0;
        if (sv->type == SRV_PLEX) snprintf(sv->uid, sizeof sv->uid, "%s", l.id);
        else snprintf(sv->lib, sizeof sv->lib, "%s", l.id);
        snprintf(sv->libname, sizeof sv->libname, "%s", l.name);
        if (srv_store() && moved) sync_start(sv);
        return P_UPDATE;
    }
    srv_store();
    return P_UPDATE;
}

/* ---- removing ---- */

static void srv_remove(int i)
{
    static const char *const files[] = { ".tsv", ".lists", ".extra.tsv", ".found.tsv" };
    char key[12], p[400], name[96];
    remote_server_key(&srv_[i], key);
    snprintf(name, sizeof name, "%s", srv_[i].name);
    if (local_helper_is(&srv_[i])) local_helper_stop();
    memmove(&srv_[i], &srv_[i + 1], sizeof(Server) * (size_t)(nsrv_ - i - 1));
    nsrv_--;
    if (!srv_store()) return;
    for (size_t k = 0; k < ARRAY_LEN(files); k++) {
        snprintf(p, sizeof p, "%s/%s%s", REMOTE_DIR, key, files[k]);
        unlink(p);
    }
    snprintf(p, sizeof p, "%s/cache/%s", REMOTE_DIR, key);
    rmtree_files(p);
    rmdir(p);
    servers_reload();
    lib_dirty_ = 1;
    pop();
    toast("Removed %s", name);
}

/* ---- taps ---- */

static void srv_ask_opts(const Server *sv)
{
    srv_opts_err_[0] = 0;
    browse_opts(sv, NULL, 0);
    srv_asked_ = RQ_OPTS;
}

static enum Present srv_set(int id, int arg)
{
    int i = srv_index(srv_key_);
    if (i < 0) return P_UPDATE;
    Server *sv = &srv_[i];
    switch (id) {
    case SET_SRV_ON: return srv_onoff(i);
    case SET_SRV_SYNC: sync_start(sv); return P_UPDATE;
    case SET_SRV_NAME:
        snprintf(kb_text, sizeof kb_text, "%s", sv->name);
        kb_shift = kb_sym = 0;
        push(V_KEYBOARD, KB_SERVER);
        return P_NAV;
    case SET_SRV_ADDR: srv_edit(i, 0); return P_NAV;
    case SET_SRV_LOGIN: srv_edit(i, 1); return P_NAV;
    case SET_SRV_LIB:
        if (srv_asked_ == RQ_LIBS) return P_UPDATE;
        browse_libs(sv);
        srv_asked_ = RQ_LIBS;
        return P_UPDATE;
    case SET_SRV_EVERY: case SET_SRV_RATE: open_choice(id); return P_UPDATE;
    case SET_SRV_HOURS: if (!srv_asked_) open_choice(id); return P_UPDATE;
    case SET_SRV_OPTS:
        srv_opts_key_[0] = 0;
        srv_ask_opts(sv);
        push(V_SETTINGS, PG_SRV_OPTS);
        return P_NAV;
    case SET_SRV_RETRY: srv_ask_opts(sv); return P_UPDATE;
    case SET_SRV_OPT:
        if (srv_asked_ || arg >= srv_opts_.n) return P_UPDATE;   /* one change at a time */
        srv_opts_.opt[arg].on = !srv_opts_.opt[arg].on;
        browse_opts(sv, srv_opts_.opt[arg].key, srv_opts_.opt[arg].on);
        srv_asked_ = RQ_OPTS;
        return P_UPDATE;
    case SET_SRV_PHONE: { Hit q = { .act = A_HLP_PHONE, .arg = i }; return act(&q, 0); }
    case SET_SRV_ALL: {
        int n = keep_all_offline(sv);
        if (n) toast("Downloading %d album%s", n, n == 1 ? "" : "s");
        else toast(srv_songs_[i] ? "Already downloaded" : "Sync it first");
        return P_UPDATE;
    }
    case SET_SRV_CLEAR: {
        if (!confirmed(id, "clear its songs")) return P_UPDATE;
        char dir[400];
        snprintf(dir, sizeof dir, "%s/cache/%s", REMOTE_DIR, srv_key_);
        rmtree_files(dir);
        srv_measure();
        toast("Cleared");
        return P_UPDATE;
    }
    case SET_SRV_REMOVE:
        if (!confirmed(id, "remove this server")) return P_UPDATE;
        srv_remove(i);
        return P_NAV;
    }
    return P_UPDATE;
}

/* Libraries or a helper's settings arriving. */
static int srv_page_poll(void)
{
    if (!srv_asked_) return 0;
    if (!on_server_page()) { srv_asked_ = 0; return 0; }
    Browse *b;
    browse_lock(&b);
    int mine = b->kind == srv_asked_, busy = b->busy, ok = b->ok;
    char err[200];
    snprintf(err, sizeof err, "%s", b->err);
    if (mine && !busy && ok && srv_asked_ == RQ_OPTS && !strcmp(b->okey, srv_key_)) {
        srv_opts_ = b->opts;
        snprintf(srv_opts_key_, sizeof srv_opts_key_, "%s", srv_key_);
    }
    browse_unlock();
    if (mine && busy) return 0;
    int what = srv_asked_;
    srv_asked_ = 0;
    if (mine && ok) {
        if (what == RQ_LIBS && sheet_.kind == SH_NONE && TOP.id == PG_SERVER) open_choice(SET_SRV_LIB);
        return 1;
    }
    if (what == RQ_OPTS) {   /* a change that didn't arrive: ask again, rather than show it as made */
        srv_opts_key_[0] = 0;
        snprintf(srv_opts_err_, sizeof srv_opts_err_, "%s", err);
    } else toast("%s", err[0] ? err : "No answer");
    return 1;
}

#ifdef SLEEVE_HOST
static void snap(const char *dir, const char *name);
static void snap_servers(const char *out)
{
    Browse *b;
    for (int i = 0; i < nsrv_; i++) {
        char nm[40];
        open_server(i);
        snprintf(nm, sizeof nm, "server-%d", i);
        snap(out, nm);
        TOP.page = 1;
        snprintf(nm, sizeof nm, "server-%d-more", i);
        snap(out, nm);
        if (srv_[i].type == SRV_JELLYFIN) {
            srv_edit(i, 1); snap(out, "server-account"); pop();
            browse_lock(&b);
            b->nlibs = 2;
            snprintf(b->libs[0].id, sizeof b->libs[0].id, "1");
            snprintf(b->libs[1].id, sizeof b->libs[1].id, "2");
            snprintf(b->libs[0].name, sizeof b->libs[0].name, "Music");
            snprintf(b->libs[1].name, sizeof b->libs[1].name, "Audiobooks");
            browse_unlock();
            TOP.page = 0; open_choice(SET_SRV_LIB); snap(out, "server-library"); sheet_close();
            snprintf(kb_text, sizeof kb_text, "%s", srv_[i].name);
            push(V_KEYBOARD, KB_SERVER); snap(out, "server-name"); pop();
        }
        if (srv_[i].type == SRV_HELPER) {
            snprintf(srv_opts_key_, sizeof srv_opts_key_, "%s", srv_key_);
            srv_opts_ = (HelperOpts){ .n = 2, .hours = 6, .can_stop = 1, .services = "YouTube Music, Spotify",
                .opt = { { "a", "Search YouTube Music", "From Sleeve's search", 1 }, { "b", "Quick picks and mixes", "Added to your playlists", 0 } } };
            push(V_SETTINGS, PG_SRV_OPTS); snap(out, "server-helper-settings");
            srv_opts_key_[0] = 0; snprintf(srv_opts_err_, sizeof srv_opts_err_, "Update the helper first");
            snap(out, "server-helper-settings-error"); pop();
        }
        pop();
    }
}
#endif
