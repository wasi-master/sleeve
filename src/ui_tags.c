/* The tag editor: one song or many at once. Included by ui.c; tags_write.c
 * does the writing. V_TAGS's frame id says which page: all the songs, the list
 * of them, or one of them by number. */

#define TAG_ALL (-1)
#define TAG_LIST (-2)
#define TAG_SONGS 500      /* at once */
#define TAG_UNDO_DIR DATA_DIR "/undo"
enum { TA_FIELD, TA_COVER = 20, TA_FILL, TA_SAVE, TA_SONGS, TA_PREV, TA_NEXT, TA_STOP, TA_UNDO, TA_SONG = 100 };   /* A_TAG's arg; fields and songs count on from theirs */
enum { TFILL_NUMBER, TFILL_NAMES, TFILL_FOLDERS, TFILL_RESET };
enum { TCOV_KEEP = -3, TCOV_REMOVE, TCOV_FIND };   /* and up from 0, the pictures found */

static struct {
    char **path;
    TagFields *was, *now;
    int n, skipped;
    int art;                    /* as in TagEdit */
    char pic[600];              /* the picture to put in */
    uint32_t key;               /* the first song's album */
    char pics[6][600];          /* offered in the cover menu */
    int npics;
    /* the work in the background */
    pthread_t th;
    volatile int busy, stop, at, finished;   /* busy: 'r' reading, 's' saving, 'u' undoing */
    volatile double part;
    int done, failed, shown;
    char err[160];
} ed_;

static struct { char **path; TagFields *was; int *mask, n; } undo_;   /* the last save's old values; mask bit TF_N: the cover too */

static const char *rel_path(const char *p) { return strncmp(p, MUSIC_DIR "/", strlen(MUSIC_DIR) + 1) ? p : p + strlen(MUSIC_DIR) + 1; }

static void undo_path(char *p, size_t cap, int i) { snprintf(p, cap, TAG_UNDO_DIR "/%d.pic", i); }
static void undo_clear(void)
{
    char p[300];
    for (int i = 0; i < undo_.n; i++) {
        free(undo_.path[i]);
        undo_path(p, sizeof p, i);
        if (undo_.mask[i] & 1 << TF_N) unlink(p);
    }
    free(undo_.path); free(undo_.was); free(undo_.mask);
    memset(&undo_, 0, sizeof undo_);
}

static void tags_free(void)
{
    for (int i = 0; i < ed_.n; i++) free(ed_.path[i]);
    free(ed_.path); free(ed_.was); free(ed_.now);
    memset(&ed_, 0, sizeof ed_);
}

static int tag_changed(int i)   /* this song has edits; not counting the cover */
{
    for (int f = 0; f < TF_N; f++) if (strcmp(ed_.was[i].v[f], ed_.now[i].v[f])) return 1;
    return 0;
}
static int tags_dirty(void)
{
    if (ed_.art) return 1;
    for (int i = 0; i < ed_.n; i++) if (tag_changed(i)) return 1;
    return 0;
}

/* The songs a page is about: from *a up to but not including the result. */
static int tag_range(int id, int *a) { *a = id >= 0 ? id : 0; return id >= 0 ? id + 1 : ed_.n; }
static int tag_mixed(int id, int f)
{
    int a, b = tag_range(id, &a);
    for (int i = a + 1; i < b; i++) if (strcmp(ed_.now[a].v[f], ed_.now[i].v[f])) return 1;
    return 0;
}
static void tag_set(int id, int f, const char *v)
{
    int a, b = tag_range(id, &a);
    for (int i = a; i < b; i++) snprintf(ed_.now[i].v[f], TF_CAP, "%s", v);
}

/* ---- in the background ---- */

static void tag_step(double part) { ed_.part = part; }

static void undo_keep(int i, int mask)   /* before song i changes */
{
    int k = undo_.n;
    undo_.path = xrealloc(undo_.path, sizeof *undo_.path * (size_t)(k + 1));
    undo_.was = xrealloc(undo_.was, sizeof *undo_.was * (size_t)(k + 1));
    undo_.mask = xrealloc(undo_.mask, sizeof *undo_.mask * (size_t)(k + 1));
    undo_.path[k] = xstrdup(ed_.path[i]);
    undo_.was[k] = ed_.was[i];
    undo_.mask[k] = mask;
    undo_.n++;
    if (mask & 1 << TF_N) {
        char p[300];
        uint8_t *d = NULL;
        size_t n = 0;
        undo_path(p, sizeof p, k);
        mkdir_p(TAG_UNDO_DIR);
        unlink(p);
        if (!tags_art(ed_.path[i], &d, &n)) {
            FILE *f = fopen(p, "wb");
            int bad = !f || fwrite(d, 1, n, f) != n;
            if (f && fclose(f)) bad = 1;
            if (bad) { unlink(p); undo_.mask[k] &= ~(1 << TF_N); }   /* no room: the cover can't be brought back */
        }
        free(d);
    }
}
static void undo_drop(void)   /* that song wasn't changed after all */
{
    char p[300];
    undo_path(p, sizeof p, --undo_.n);
    unlink(p);
    free(undo_.path[undo_.n]);
}

static void *tags_work(void *arg)
{
    (void)arg;
    char *pic = NULL, err[160];
    size_t npic = 0;
    int kind = ed_.busy, n = kind == 'u' ? undo_.n : ed_.n;
    if (kind == 's' && ed_.art == 1 && read_file(ed_.pic, &pic, &npic)) {
        snprintf(ed_.err, sizeof ed_.err, "Couldn't read the picture");
        ed_.failed = n;
        n = 0;
    }
    for (int i = 0; i < n && !ed_.stop; i++) {
        ed_.at = i;
        ed_.part = 0;
        if (kind == 'r') {
            tags_fields(ed_.path[i], &ed_.was[i]);
            ed_.now[i] = ed_.was[i];
            continue;
        }
        TagEdit e = { 0 };
        int mask = 0, bad;
        if (kind == 'u') {
            char p[300];
            for (int f = 0; f < TF_N; f++) if (undo_.mask[i] & 1 << f) e.v[f] = undo_.was[i].v[f];
            if (undo_.mask[i] & 1 << TF_N) {
                undo_path(p, sizeof p, i);
                free(pic);
                pic = NULL;
                e.art = read_file(p, &pic, &npic) ? 2 : 1;
                e.pic = (uint8_t *)pic;
                e.npic = npic;
            }
            bad = tags_write(undo_.path[i], &e, err, sizeof err, tag_step);
        } else {
            for (int f = 0; f < TF_N; f++) if (strcmp(ed_.was[i].v[f], ed_.now[i].v[f])) { e.v[f] = ed_.now[i].v[f]; mask |= 1 << f; }
            e.art = ed_.art;
            e.pic = (uint8_t *)pic;
            e.npic = npic;
            if (ed_.art) mask |= 1 << TF_N;
            if (!mask) continue;
            undo_keep(i, mask);
            bad = tags_write(ed_.path[i], &e, err, sizeof err, tag_step);
            if (bad) undo_drop();
        }
        if (bad) { if (!ed_.failed++) snprintf(ed_.err, sizeof ed_.err, "%s", err); }
        else ed_.done++;
    }
    free(pic);
    ed_.finished = 1;
    return NULL;
}

static void tags_start(int kind)
{
    ed_.busy = kind;
    ed_.stop = ed_.at = ed_.finished = ed_.done = ed_.failed = ed_.shown = 0;
    ed_.part = 0;
    ed_.err[0] = 0;
    if (pthread_create(&ed_.th, NULL, tags_work, NULL)) { ed_.busy = 0; toast("Couldn't start"); }
}

static int tags_busy(void) { return ed_.busy != 0; }

/* The song being written is finished first; the rest is left as it was. */
static void tags_stop(void)
{
    if (!ed_.busy) return;
    ed_.stop = 1;
    pthread_join(ed_.th, NULL);
    ed_.busy = 0;
}

/* ---- the library afterwards ---- */

/* The open pages name albums and artists by number, and loading the library
 * again deals the numbers out afresh: find the same ones by a song. */
static void tags_reload(char *const *paths, int n)
{
    char *key[ARRAY_LEN(stack_)] = { 0 };
    int keep = depth_, t = tab_, pg[NTABS];
    Frame was[ARRAY_LEN(stack_)];
    uint32_t *old = xmalloc(sizeof *old * (size_t)MAX(n, 1));
    memcpy(was, stack_, sizeof was);
    memcpy(pg, tab_page, sizeof pg);
    for (int i = 0; i < n; i++) {
        int ti = library_find(lib, paths[i]);
        old[i] = ti >= 0 ? lib->albums[lib->tracks[ti].alb].key : 0;
        if (old[i] && (!i || old[i] != old[i - 1])) art_forget(old[i]);
    }
    for (int i = 0; i < depth_; i++) {
        int id = was[i].id;
        if (was[i].v == V_ALBUM && lib->albums[id].ntracks) key[i] = xstrdup(lib->tracks[lib->albums[id].tracks[0]].path);
        else if (was[i].v == V_ARTIST && lib->artists[id].nalbums) key[i] = xstrdup(lib->tracks[lib->albums[lib->artists[id].albums[0]].tracks[0]].path);
        else if (was[i].v == V_INFO) key[i] = xstrdup(lib->tracks[id].path);
        else if (was[i].v == V_GENRE) key[i] = xstrdup(lib->genres[id].name);
        else if (was[i].v == V_PLAYLIST) key[i] = xstrdup(lib->playlists[id].name);
        else if (was[i].v == V_FOLDER && folders_[id].ntracks) key[i] = xstrdup(lib->tracks[folders_[id].tracks[0]].path);
    }
    sheet_close();
    reload_library();
    if (cfg.tabs & (1u << t)) tab_ = t;
    memcpy(tab_page, pg, sizeof pg);
    if (TOP.v == V_LIBRARY) {
        for (int i = 1; i < keep; i++) {
            int id = -1, ti = key[i] ? library_find(lib, key[i]) : -1;
            switch (was[i].v) {
            case V_ALBUM: if (ti >= 0) id = lib->tracks[ti].alb; break;
            case V_ARTIST: if (ti >= 0) id = artist_of_album(lib->tracks[ti].alb); break;
            case V_INFO: id = ti; break;
            case V_FOLDER: if (ti >= 0) { char *d = path_dir(key[i]); id = folder_of(d); free(d); } break;
            case V_GENRE: for (int k = 0; key[i] && k < lib->ngenres; k++) if (!strcmp(lib->genres[k].name, key[i])) id = k; break;
            case V_PLAYLIST: for (int k = 0; key[i] && k < lib->nplaylists; k++) if (!strcmp(lib->playlists[k].name, key[i])) id = k; break;
            default: id = was[i].id;
            }
            if (id < 0 && was[i].v != V_TAGS) break;   /* it's gone: stay a page above */
            stack_[depth_++] = (Frame){ was[i].v, id, was[i].page };
        }
    }
    /* a cover that was looked up goes by the album's name: take it along */
    for (int i = 0; i < n; i++) {
        int ti = library_find(lib, paths[i]);
        char from[300], to[300], *d;
        size_t len;
        if (ti < 0 || !old[i]) continue;
        uint32_t k = lib->albums[lib->tracks[ti].alb].key;
        art_forget(k);
        if (k == old[i] || (i && old[i] == old[i - 1])) continue;
        lookup_cover_path(old[i], from, sizeof from);
        lookup_cover_path(k, to, sizeof to);
        if (!access(to, F_OK) || read_file(from, &d, &len)) continue;
        char tmp[320];
        snprintf(tmp, sizeof tmp, "%s.tmp", to);
        FILE *f = fopen(tmp, "wb");
        if (f) {
            fwrite(d, 1, len, f);
            if (!commit_file(f, tmp, to)) cover_changed(k, to);
        }
        free(d);
    }
    for (int i = 0; i < (int)ARRAY_LEN(key); i++) free(key[i]);
    free(old);
}

/* Looks in on the work; 1 when the screen should be drawn again. */
static int tags_poll(void)
{
    if (!ed_.busy) return 0;
    last_touch_ = now_ms();   /* no going to sleep halfway */
    if (!ed_.finished) {
        int now = ed_.at * 100 + (int)(ed_.part * 100);
        if (now == ed_.shown) return 0;
        ed_.shown = now;
        return 1;
    }
    pthread_join(ed_.th, NULL);
    int kind = ed_.busy, left = (kind == 'u' ? undo_.n : ed_.n) - ed_.done - ed_.failed;
    ed_.busy = 0;
    if (kind == 'r') {
        if (ed_.stop) { while (TOP.v == V_TAGS) depth_--; tags_free(); }
        return 1;
    }
    if (ed_.done) tags_reload(kind == 'u' ? undo_.path : ed_.path, kind == 'u' ? undo_.n : ed_.n);
    const char *did = kind == 'u' ? "Put back" : "Saved";
    if (ed_.failed) toast("%d of %d not changed: %s", ed_.failed, ed_.failed + ed_.done, ed_.err);
    else if (ed_.stop && left > 0) toast("%s %d song%s, then stopped", did, ed_.done, ed_.done == 1 ? "" : "s");
    else toast("%s %d song%s", did, ed_.done, ed_.done == 1 ? "" : "s");
    if (kind == 'u' && !ed_.failed && !ed_.stop) undo_clear();
    if (ed_.failed || ed_.stop) {   /* stay, showing what the files have now */
        TagFields *keep = ed_.now;
        int art = ed_.art;
        ed_.now = xmalloc(sizeof *ed_.now * (size_t)ed_.n);
        for (int i = 0; i < ed_.n; i++) {
            tags_fields(ed_.path[i], &ed_.was[i]);
            ed_.now[i] = kind == 's' ? keep[i] : ed_.was[i];
        }
        ed_.art = kind == 's' ? art : 0;
        free(keep);
        if (TOP.v == V_TAGS) return 1;
    }
    while (depth_ > 1 && TOP.v == V_TAGS) depth_--;
    tags_free();
    return 1;
}

/* ---- opening and leaving ---- */

static int tags_editable(const int *t, int n)   /* how many of these can be */
{
    int k = 0;
    for (int i = 0; i < n; i++) k += !lib->tracks[t[i]].ralbum && tags_can_edit(lib->tracks[t[i]].path);
    return k;
}

static void open_tags(const int *t, int n)
{
    int can = tags_editable(t, n);
    if (!can) { toast("Tags in these files can't be changed"); return; }
    if (can > TAG_SONGS) { toast("%d songs is the most at once", TAG_SONGS); return; }
    tags_free();
    ed_.path = xcalloc((size_t)can, sizeof *ed_.path);
    ed_.was = xcalloc((size_t)can, sizeof *ed_.was);
    ed_.now = xcalloc((size_t)can, sizeof *ed_.now);
    for (int i = 0; i < n; i++) {
        const Track *k = &lib->tracks[t[i]];
        if (k->ralbum || !tags_can_edit(k->path)) continue;
        int twice = 0;   /* a playlist may have a song twice */
        for (int m = 0; m < ed_.n && !twice; m++) twice = !strcmp(ed_.path[m], k->path);
        if (!twice) ed_.path[ed_.n++] = xstrdup(k->path);
    }
    ed_.skipped = n - can;
    ed_.key = lib->albums[lib->tracks[library_find(lib, ed_.path[0])].alb].key;
    push(V_TAGS, ed_.n == 1 ? 0 : TAG_ALL);
    if (ed_.n > 40) tags_start('r');
    else { ed_.busy = 'r'; tags_work(NULL); ed_.busy = 0; }
}

static int tags_root(void) { return depth_ < 2 || stack_[depth_ - 2].v != V_TAGS; }

/* Asked before a page closes. 1: not yet. */
static int tags_leaving(void)
{
    if (ed_.busy) { toast(ed_.busy == 'r' ? "Still reading the songs" : "Still saving"); return 1; }
    if (!tags_root()) return 0;
    if (tags_dirty()) {
        sheet_close();
        sheet_.choice = CH_TAG_LEAVE;
        sheet_open(SH_CHOICE, "Save the changes?", NULL);
        sheet_item("Save", SA_CHOICE, 1, 0);
        sheet_item("Don't save", SA_CHOICE, 0, 0);
        sheet_item("Keep editing", SA_CHOICE, 2, 0);
        return 1;
    }
    tags_free();
    return 0;
}

static enum Present tags_save(void)
{
    if (!tags_dirty()) return P_UPDATE;
    undo_clear();
    tags_start('s');
    return P_NAV;
}

/* ---- drawing ---- */

#define TAG_ROW 104

static void tag_pill(cairo_t *cr, double *x, double y, const char *label, int filled, int arg)
{
    double w = text_w(&T_BTN, label) + 56;
    cairo_set_line_width(cr, 2.5);
    draw_small_pill(cr, *x + w, y, label, filled, A_TAG, arg);
    *x += w + 16;
}

static void draw_tags_busy(cairo_t *cr)
{
    int n = ed_.busy == 'u' ? undo_.n : ed_.n;
    char t[96];
    double y = H * 0.42, done = n ? (ed_.at + ed_.part) / n : 0;
    snprintf(t, sizeof t, "%s %d of %d", ed_.busy == 'r' ? "Reading" : ed_.busy == 'u' ? "Putting back" : "Saving", MIN(ed_.at + 1, n), n);
    gray(cr, 0);
    text(cr, &T_H1, W / 2.0, y, CENTER, CW, t);
    gray(cr, 0x55);
    const char *const *p = (const char *const *)(ed_.busy == 'u' ? undo_.path : ed_.path);
    text(cr, &T_META, W / 2.0, y + 60, CENTER, CW, path_base(p[MIN(ed_.at, n - 1)]));
    gray(cr, 0xbb); cairo_rectangle(cr, PADX, y + 110, CW, 6); cairo_fill(cr);
    gray(cr, 0); cairo_rectangle(cr, PADX, y + 110, CW * CLAMP(done, 0, 1), 6); cairo_fill(cr);
    const char *l = ed_.stop ? "Stopping\xe2\x80\xa6" : "Stop after this one";
    double w = text_w(&T_BTN, l) + 56, x = (W - w) / 2;
    if (n > 1) tag_pill(cr, &x, y + 170, l, 0, TA_STOP);
}

static void draw_tag_list(cairo_t *cr)
{
    draw_back(cr, "All of them");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "One by one");
    int per = (int)((PAGER_Y - 300) / 112), pages = pages_for(ed_.n, per);
    TOP.page = CLAMP(TOP.page, 0, pages - 1);
    for (int k = 0; k < per; k++) {
        int i = TOP.page * per + k;
        if (i >= ed_.n) break;
        const TagFields *t = &ed_.now[i];
        double y = 300 + k * 112;
        char tr[12];
        snprintf(tr, sizeof tr, "%d", atoi(t->v[TF_TRACK]));
        gray(cr, 0x55);
        if (atoi(tr)) text(cr, &T_META, PADX, y + 66, LEFT, 70, tr);
        gray(cr, 0);
        text(cr, tag_changed(i) ? &T_ROW_ON : &T_ROW, PADX + 84, y + 50, LEFT, CW - 130, t->v[TF_TITLE][0] ? t->v[TF_TITLE] : "No title");
        gray(cr, 0x55);
        text(cr, &T_META, PADX + 84, y + 90, LEFT, CW - 130, path_base(ed_.path[i]));
        gray(cr, 0x88);
        ic_chevron_right(cr, (Icon){ W - PADX - 14, y + 56, 32 });
        hit(0, y, W, 112, A_TAG, TA_SONG + i, 1);
        row_divider(cr, y + 112);
    }
    draw_pager(cr, TOP.page, pages);
}

static void draw_tags(cairo_t *cr)
{
    Frame *f = &TOP;
    if (ed_.busy || !ed_.n) { if (ed_.busy) draw_tags_busy(cr); return; }
    if (f->id == TAG_LIST) { draw_tag_list(cr); return; }
    int many = f->id == TAG_ALL, root = tags_root(), one = many ? 0 : f->id;
    char t[700];
    draw_back(cr, root ? "Back" : "One by one");
    cairo_set_line_width(cr, 2.5);
    if (tags_dirty()) {
        snprintf(t, sizeof t, ed_.n == 1 ? "Save" : "Save all");
        draw_small_pill(cr, W - PADX, 44, t, 1, A_TAG, TA_SAVE);
    } else if (undo_.n && root) draw_small_pill(cr, W - PADX, 44, "Undo last save", 0, A_TAG, TA_UNDO);
    gray(cr, 0);
    if (many) snprintf(t, sizeof t, "Edit %d songs", ed_.n);
    else if (ed_.n > 1) snprintf(t, sizeof t, "Song %d of %d", one + 1, ed_.n);
    else snprintf(t, sizeof t, "Edit tags");
    text(cr, &T_H1, PADX, 232, LEFT, CW, t);
    if (many && ed_.skipped) snprintf(t, sizeof t, "%d more can't be changed here", ed_.skipped);
    else snprintf(t, sizeof t, "%s", many ? "Each change goes into all of them" : rel_path(ed_.path[one]));
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 288, LEFT, CW, t);

    /* the cover goes into every song, so it's only on the first page */
    double y = 320;
    if (root) {
        int cs = 208, a = -1;
        for (int i = 0; i < lib->nalbums_all; i++) if (lib->albums[i].key == ed_.key) { a = i; break; }
        cairo_surface_t *s = ed_.art == 1 ? art_image(ed_.pic, "", "", cs) : ed_.art == 2 || a < 0 ? art_drawn(ed_.key, "", "", cs, 0) : art_album(lib, a, cs);
        cover_at(cr, s, PADX, y, cs, 2);
        double x = PADX + cs + 36;
        gray(cr, 0x55);
        text(cr, &T_META, x, y + 56, LEFT, W - PADX - x, ed_.art == 1 ? "This cover will go in" : ed_.art == 2 ? "The cover will be removed"
             : a >= 0 && lib->albums[a].art_embedded ? "Cover from the file" : a >= 0 && lib->albums[a].art_path ? "Cover kept beside the files" : "No cover");
        double bx = x;
        tag_pill(cr, &bx, y + 96, "Cover\xe2\x80\xa6", 0, TA_COVER);
        tag_pill(cr, &bx, y + 96, "Fill in\xe2\x80\xa6", 0, TA_FILL);
        if (many) tag_pill(cr, &bx, y + 96, "One by one", 0, TA_SONGS);
        y += cs + 28;
    }
    int foot = !root ? 150 : 60, per = MAX(1, (int)((H - foot - y) / TAG_ROW)), pages = 1;
    if (per < TF_N) {
        per = MAX(1, (int)((PAGER_Y - y) / TAG_ROW));
        pages = pages_for(TF_N, per);
    }
    f->page = CLAMP(f->page, 0, pages - 1);
    for (int k = 0; k < per; k++, y += TAG_ROW) {
        int i = f->page * per + k;
        if (i >= TF_N) break;
        int mixed = tag_mixed(f->id, i), a, b = tag_range(f->id, &a), changed = 0;
        for (int m = a; m < b; m++) changed |= strcmp(ed_.was[m].v[i], ed_.now[m].v[i]) != 0;
        const char *v = mixed ? "Mixed" : ed_.now[a].v[i];
        double lw = 250, cy = y + TAG_ROW / 2.0 + 12;
        gray(cr, 0x55);
        text(cr, &T_META, PADX, cy, LEFT, lw - 10, tag_names_[i]);
        gray(cr, mixed || !*v ? 0x88 : 0);
        text(cr, changed ? &T_ROW_ON : &T_ROW, PADX + lw, cy, LEFT, CW - lw - 50, *v ? v : "None");
        gray(cr, 0x88);
        ic_chevron_right(cr, (Icon){ W - PADX - 14, y + TAG_ROW / 2.0, 32 });
        hit(0, y, W, TAG_ROW, A_TAG, TA_FIELD + i, 1);
        row_divider(cr, y + TAG_ROW);
    }
    if (pages > 1) draw_pager(cr, f->page, pages);
    else if (!root) {
        double x = PADX;
        if (one > 0) tag_pill(cr, &x, y + 30, "Previous song", 0, TA_PREV);
        if (one < ed_.n - 1) { cairo_set_line_width(cr, 2.5); draw_small_pill(cr, W - PADX, y + 30, "Next song", 0, A_TAG, TA_NEXT); }
    }
}

/* ---- typing a value ---- */

static int tag_frame_(void) { return depth_ > 1 && stack_[depth_ - 2].v == V_TAGS ? stack_[depth_ - 2].id : TAG_ALL; }

/* Values to offer below the field: what these songs have, then the library's
 * own names that go with what's typed. */
static char tag_sug_[8][TF_CAP];
static int tag_suggest(int f, int max)
{
    int n = 0, a, b = tag_range(tag_frame_(), &a);
    char q[TF_CAP], v[TF_CAP];
    const char *last = kb_text;   /* of "A; B", only B */
    if (f == TF_ARTIST || f == TF_GENRE) for (const char *p = kb_text; (p = strstr(p, "; ")); ) last = p += 2;
    str_fold(last, q, sizeof q);
    max = MIN(max, (int)ARRAY_LEN(tag_sug_));
    if (f == TF_YEAR || f == TF_TRACK || f == TF_DISC || f == TF_TITLE) {
        if (f != TF_YEAR || kb_text[0]) return 0;
    }
#define OFFER(s) do { \
        int twice = !*(s) || !strcmp(s, last); \
        for (int z = 0; z < n && !twice; z++) twice = !strcmp(tag_sug_[z], s); \
        if (!twice && n < max) snprintf(tag_sug_[n++], TF_CAP, "%s", s); \
    } while (0)
    for (int i = a; i < b && !q[0]; i++) OFFER(ed_.was[i].v[f]);
    if (q[0])
        for (int pass = 0; pass < 2; pass++) {   /* those that begin with it first */
            int total = f == TF_GENRE ? lib->ngenres : f == TF_ALBUM ? lib->nalbums : lib->nartists;
            for (int i = 0; i < total && n < max; i++) {
                const char *s = f == TF_GENRE ? lib->genres[i].name : f == TF_ALBUM ? lib->albums[i].title : lib->artists[i].name;
                str_fold(s, v, sizeof v);
                const char *at = strstr(v, q);
                if (at && (pass ? at != v && at[-1] == ' ' : at == v)) OFFER(s);
            }
        }
#undef OFFER
    return n;
}

static void draw_tag_suggest(cairo_t *cr, double y)
{
    const double row = 92;
    int f = TOP.id - KB_TAG, n = tag_suggest(f, (int)((SR_KB_TOP - 20 - y) / row));
    for (int i = 0; i < n; i++, y += row) {
        gray(cr, 0);
        text(cr, &T_ROW, PADX, y + 58, LEFT, CW, tag_sug_[i]);
        hit(0, y, W, row, A_TAG_PICK, i, 1);
        row_divider(cr, y + row);
    }
}

static enum Present tag_pick(int i)
{
    int f = TOP.id - KB_TAG;
    size_t at = 0;
    if (f == TF_ARTIST || f == TF_GENRE) for (const char *p = kb_text; (p = strstr(p, "; ")); ) at = (size_t)((p += 2) - kb_text);
    snprintf(kb_text + at, sizeof kb_text - at, "%s", tag_sug_[i]);
    return P_UPDATE;
}

static void tag_kb_sub(char *out, size_t cap)
{
    int f = TOP.id - KB_TAG, id = tag_frame_(), a, b = tag_range(id, &a);
    const char *how = f == TF_ARTIST || f == TF_GENRE ? "Put \xe2\x80\x9c; \xe2\x80\x9d between several" : f == TF_TRACK ? "Such as 3 or 3/12"
                    : f == TF_DISC ? "Such as 1 or 1/2" : f == TF_YEAR ? "Such as 1999" : "";
    if (tag_mixed(id, f)) snprintf(out, cap, "They differ now. Leave it empty to keep them.");
    else if (b - a > 1) snprintf(out, cap, "For all %d songs%s%s", b - a, *how ? ". " : "", how);
    else snprintf(out, cap, "%s", how);
}

static int tag_typed(void)
{
    int f = TOP.id - KB_TAG, id = tag_frame_();
    str_trim(kb_text);
    if (!kb_text[0] && tag_mixed(id, f)) return 1;
    if (kb_text[0] && f >= TF_YEAR && !(kb_text[0] >= '0' && kb_text[0] <= '9')) { toast("Start with a number"); return 0; }
    tag_set(id, f, kb_text);
    return 1;
}

/* ---- filling in ---- */

/* "1-03 Artist - Title.mp3" and its simpler cousins. */
static void tag_from_name(const char *path, TagFields *t)
{
    char s[TF_CAP], *p = s, *dot;
    snprintf(s, sizeof s, "%s", path_base(path));
    if ((dot = strrchr(s, '.'))) *dot = 0;
    if (!strchr(s, ' ')) for (char *c = s; *c; c++) if (*c == '_') *c = ' ';
    str_trim(s);
    int a = 0, b = 0, n = 0;
    if (sscanf(p, "%2d-%3d%n", &a, &b, &n) == 2 && n && strchr(" .-_)", p[n]) && p[n]) {
        snprintf(t->v[TF_DISC], TF_CAP, "%d", a);
        snprintf(t->v[TF_TRACK], TF_CAP, "%d", b);
        p += n;
    } else if (sscanf(p, "%3d%n", &a, &n) == 1 && n && (!p[n] || strchr(" .-_)", p[n])) && a > 0) {
        snprintf(t->v[TF_TRACK], TF_CAP, "%d", a);
        p += n;
    }
    while (*p && strchr(" .-_)", *p)) p++;
    char *dash = strstr(p, " - ");
    if (dash && dash > p) {
        *dash = 0;
        snprintf(t->v[TF_ARTIST], TF_CAP, "%s", p);
        str_trim(t->v[TF_ARTIST]);
        p = dash + 3;
    }
    str_trim(p);
    if (*p) snprintf(t->v[TF_TITLE], TF_CAP, "%s", p);
}

static void tag_from_folder(const char *path, TagFields *t)
{
    char s[700], *up;
    snprintf(s, sizeof s, "%s", rel_path(path));
    if (!(up = strrchr(s, '/'))) return;   /* loose in the music folder */
    *up = 0;
    char *al = strrchr(s, '/');
    if (al) { *al = 0; snprintf(t->v[TF_ALBUMARTIST], TF_CAP, "%s", path_base(s)); al++; }
    else al = s;
    snprintf(t->v[TF_ALBUM], TF_CAP, "%s", al);
}

static enum Present tag_fill(int how)
{
    int a, b = tag_range(TOP.id, &a), n = 0;
    for (int i = a; i < b; i++) {
        TagFields *t = &ed_.now[i], was = *t;
        if (how == TFILL_NUMBER) snprintf(t->v[TF_TRACK], TF_CAP, "%d/%d", i - a + 1, b - a);
        else if (how == TFILL_NAMES) tag_from_name(ed_.path[i], t);
        else if (how == TFILL_FOLDERS) tag_from_folder(ed_.path[i], t);
        else *t = ed_.was[i];
        n += memcmp(&was, t, sizeof was) != 0;
    }
    if (how == TFILL_RESET) ed_.art = 0;
    if (how == TFILL_RESET) toast("Back to what the files have");
    else if (n) toast("Filled in %d song%s; nothing is saved yet", n, n == 1 ? "" : "s");
    else toast("Nothing to change");
    return P_UPDATE;
}

/* ---- the cover ---- */

static void open_tag_cover(void)
{
    sheet_close();
    sheet_.choice = CH_TAG_COVER;
    sheet_open(SH_CHOICE, "Cover", ed_.n > 1 ? "Goes into every song here" : "Goes into the file");
    ed_.npics = 0;
    char p[600], l[96];
    lookup_cover_path(ed_.key, p, sizeof p);
    if (!access(p, F_OK)) {
        snprintf(ed_.pics[ed_.npics], sizeof ed_.pics[0], "%s", p);
        sheet_item("Use the one that was looked up", SA_CHOICE, ed_.npics++, ed_.art == 1 && !strcmp(ed_.pic, p));
    }
    char *dir = path_dir(ed_.path[0]);
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) && ed_.npics < (int)ARRAY_LEN(ed_.pics)) {
        const char *x = strrchr(e->d_name, '.');
        if (e->d_name[0] == '.' || !x || (strcasecmp(x, ".jpg") && strcasecmp(x, ".jpeg") && strcasecmp(x, ".png"))) continue;
        snprintf(ed_.pics[ed_.npics], sizeof ed_.pics[0], "%s/%s", dir, e->d_name);
        snprintf(l, sizeof l, "%.90s", e->d_name);
        sheet_item(l, SA_CHOICE, ed_.npics, ed_.art == 1 && !strcmp(ed_.pic, ed_.pics[ed_.npics]));
        ed_.npics++;
    }
    if (d) closedir(d);
    free(dir);
    sheet_item("Look one up", SA_CHOICE, TCOV_FIND, 0);
    sheet_item("Take the cover out", SA_CHOICE, TCOV_REMOVE, ed_.art == 2);
    if (ed_.art) sheet_item("Leave it as it is", SA_CHOICE, TCOV_KEEP, 0);
}

static enum Present tag_choice(int id, int v)
{
    if (id == CH_TAG_FILL) return tag_fill(v);
    if (id == CH_TAG_LEAVE) {
        if (v == 1) return tags_save();
        if (v == 0) { tags_free(); pop(); return P_NAV; }
        return P_UPDATE;
    }
    if (v == TCOV_REMOVE) ed_.art = 2;
    else if (v == TCOV_KEEP) ed_.art = 0;
    else if (v == TCOV_FIND) {
        int a = -1;
        for (int i = 0; i < lib->nalbums; i++) if (lib->albums[i].key == ed_.key) a = i;
        if (a >= 0) find_cover_now(a);
        else toast("Give it an album first");
    } else if (v >= 0 && v < ed_.npics) { ed_.art = 1; snprintf(ed_.pic, sizeof ed_.pic, "%s", ed_.pics[v]); }
    return P_UPDATE;
}

static enum Present tag_act(int arg)
{
    Frame *f = &TOP;
    if (arg == TA_STOP) { ed_.stop = 1; return P_UPDATE; }
    if (ed_.busy) return P_UPDATE;
    if (arg >= TA_SONG) { push(V_TAGS, arg - TA_SONG); return P_NAV; }
    switch (arg) {
    case TA_COVER: open_tag_cover(); return P_UPDATE;
    case TA_FILL:
        sheet_close();
        sheet_.choice = CH_TAG_FILL;
        sheet_open(SH_CHOICE, "Fill in", "Nothing is saved until you tap Save");
        sheet_item(ed_.n > 1 ? "Titles and numbers from the file names" : "Title and number from the file name", SA_CHOICE, TFILL_NAMES, 0);
        sheet_item("Album and artist from the folders", SA_CHOICE, TFILL_FOLDERS, 0);
        if (ed_.n > 1) sheet_item("Number them in this order", SA_CHOICE, TFILL_NUMBER, 0);
        if (tags_dirty()) sheet_item("Start over", SA_CHOICE, TFILL_RESET, 0);
        return P_UPDATE;
    case TA_SAVE: return tags_save();
    case TA_UNDO: tags_start('u'); return P_NAV;
    case TA_SONGS: push(V_TAGS, TAG_LIST); return P_NAV;
    case TA_PREV: f->id = MAX(0, f->id - 1); return P_UPDATE;
    case TA_NEXT: f->id = MIN(ed_.n - 1, f->id + 1); return P_UPDATE;
    }
    snprintf(kb_text, sizeof kb_text, "%s", tag_mixed(f->id, arg) ? "" : ed_.now[f->id < 0 ? 0 : f->id].v[arg]);
    push(V_KEYBOARD, KB_TAG + arg);
    kb_shift = !kb_text[0];
    return P_NAV;
}
