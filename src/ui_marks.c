/* Bookmarks: named places in books, long files and podcast episodes.
 * Included by ui.c.
 *
 * BOOKMARKS_FILE has one a line: seconds, when it was made, the file or
 * episode, and the name (empty when none was given). The player adds a line
 * when a headphone button is set to bookmark. */

#define BOOKMARKS_FILE DATA_DIR "/bookmarks.tsv"

typedef struct { double pos; long made; char *path, *name; } Mark;
static Mark *marks_;
static int nmarks_;
static long marks_sig_ = -1;
static char marks_for_[1024];      /* what the screen is about: the file or episode it was opened from */
static int *mark_rows_, nmark_rows_;
static double mark_new_pos_;       /* the one being named */
static char mark_new_path_[1024];
static int mark_sheet_;            /* the one its menu or the keyboard is about */

static int cmp_mark(const void *a, const void *b)
{
    const Mark *x = a, *y = b;
    int c = strcmp(x->path, y->path);
    return c ? c : x->pos < y->pos ? -1 : x->pos > y->pos;
}

static void marks_load(void)
{
    long sig = file_sig(BOOKMARKS_FILE);
    if (sig == marks_sig_) return;
    marks_sig_ = sig;
    for (int i = 0; i < nmarks_; i++) { free(marks_[i].path); free(marks_[i].name); }
    nmarks_ = 0;
    char *d, *save;
    if (read_file(BOOKMARKS_FILE, &d, NULL)) return;
    int cap = 0;
    free(marks_);
    marks_ = NULL;
    for (char *line = strtok_r(d, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL, *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
        if (!t3) continue;
        *t3 = 0;
        if (nmarks_ == cap) { cap = cap ? cap * 2 : 32; marks_ = xrealloc(marks_, sizeof *marks_ * cap); }
        marks_[nmarks_++] = (Mark){ atof(line), atol(t1 + 1), xstrdup(t2 + 1), xstrdup(t3 + 1) };
    }
    free(d);
    if (nmarks_) qsort(marks_, nmarks_, sizeof *marks_, cmp_mark);
}

/* Puts the list on disk, then reads it back. skip leaves one out. */
static int marks_save(int skip, const Mark *add)
{
    if (file_sig(BOOKMARKS_FILE) != marks_sig_) {   /* the player added one meanwhile: keep it */
        Mark old = { 0 };
        if (skip >= 0 && skip < nmarks_) old = (Mark){ marks_[skip].pos, marks_[skip].made, xstrdup(marks_[skip].path), NULL };
        marks_load();
        skip = -1;
        for (int i = 0; i < nmarks_ && old.path; i++)
            if (marks_[i].made == old.made && fabs(marks_[i].pos - old.pos) < 0.06 && !strcmp(marks_[i].path, old.path)) { skip = i; break; }
        free(old.path);
    }
    FILE *f = fopen(BOOKMARKS_FILE ".tmp", "w");
    if (!f) return -1;
    for (int i = 0; i <= nmarks_; i++) {
        const Mark *m = i < nmarks_ ? &marks_[i] : add;
        if (!m || i == skip) continue;
        fprintf(f, "%.1f\t%ld\t%s\t%s\n", m->pos, m->made, m->path, m->name);
    }
    int bad = commit_file(f, BOOKMARKS_FILE ".tmp", BOOKMARKS_FILE);
    marks_sig_ = -1;
    marks_load();
    return bad;
}

static int marks_count(void) { marks_load(); return nmarks_; }

/* The same book: another file of the album, when the album is one. */
static int mark_same_item(const char *a, const char *b)
{
    if (!strcmp(a, b)) return 1;
    int x = library_find(lib, a), y = library_find(lib, b);
    return x >= 0 && y >= 0 && lib->tracks[x].alb == lib->tracks[y].alb &&
           (marked_book(&lib->tracks[x]) || long_chapters(&lib->tracks[x]));
}

static int cmp_mark_row(const void *a, const void *b)
{
    const Mark *x = &marks_[*(const int *)a], *y = &marks_[*(const int *)b];
    int tx = library_find(lib, x->path), ty = library_find(lib, y->path);
    if (tx >= 0 && ty >= 0 && tx != ty && lib->tracks[tx].alb == lib->tracks[ty].alb) {   /* chapters in order */
        const Album *al = &lib->albums[lib->tracks[tx].alb];
        for (int i = 0; i < al->ntracks; i++) {
            if (al->tracks[i] == tx) return -1;
            if (al->tracks[i] == ty) return 1;
        }
    }
    return *(const int *)a - *(const int *)b;
}

/* Frame id 0 lists this book's or episode's, 1 everything. */
static void mark_rows(int all)
{
    marks_load();
    mark_rows_ = xrealloc(mark_rows_, sizeof(int) * (nmarks_ + 1));
    nmark_rows_ = 0;
    for (int i = 0; i < nmarks_; i++)
        if (all || mark_same_item(marks_[i].path, marks_for_)) mark_rows_[nmark_rows_++] = i;
    if (nmark_rows_) qsort(mark_rows_, nmark_rows_, sizeof(int), cmp_mark_row);
}

static void open_marks(int all)
{
    snprintf(marks_for_, sizeof marks_for_, "%s", all ? "" : S.path);
    push(V_MARKS, all);
}

/* What the bookmark is in. */
static void mark_where(const Mark *m, char *out, size_t cap)
{
    int t = library_find(lib, m->path);
    out[0] = 0;
    if (t >= 0) {
        const Track *tk = &lib->tracks[t];
        const char *al = lib->albums[tk->alb].title;
        snprintf(out, cap, "%s%s%s", track_title(tk), strcmp(al, track_title(tk)) ? " \xc2\xb7 " : "",
                 strcmp(al, track_title(tk)) ? al : "");
    } else if (pod_is_path(m->path)) {
        double d = 0;
        char sub[400] = "";
        item_text(m->path, out, cap, sub, sizeof sub, &d);
    } else snprintf(out, cap, "%s \xc2\xb7 not in the library now", path_base(m->path));
}

#define MARK_TOP 420
#define MARK_ROW 124
#define MARK_PER ((int)((PAGER_Y - 12 - MARK_TOP) / MARK_ROW))

static void draw_marks(cairo_t *cr)
{
    int all = TOP.id;
    mark_rows(all);
    draw_back(cr, "Back");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Bookmarks");
    /* this one or all of them, when there is a "this one" */
    cairo_set_line_width(cr, 2.5);
    int here = marks_for_[0] && !strcmp(S.path, marks_for_) && S.dur > 0;
    if (marks_for_[0]) {
        const char *own = pod_is_path(marks_for_) ? "This episode" : "This book";
        double x = PADX + text_w(&T_BTN, own) + 56;
        draw_small_pill(cr, x, 290, own, !all, A_MARK_SCOPE, 0);
        draw_small_pill(cr, x + 16 + text_w(&T_BTN, "All") + 56, 290, "All", all, A_MARK_SCOPE, 1);
    } else {
        char n[40];
        snprintf(n, sizeof n, "%d saved", nmark_rows_);
        gray(cr, 0x55);
        text(cr, &T_META, PADX, 338, LEFT, CW, n);
    }
    if (here) draw_small_pill(cr, W - PADX, 290, "Add one here", 1, A_MARK_ADD, 0);

    gray(cr, 0);
    cairo_rectangle(cr, PADX, MARK_TOP - 8, CW, 2);
    cairo_fill(cr);
    if (!nmark_rows_) {
        gray(cr, 0);
        text(cr, &T_H1_IT_SM, PADX, MARK_TOP + 130, LEFT, CW, "No bookmarks yet");
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, MARK_TOP + 200, LEFT, CW, "Saves your place");
        text(cr, &T_BODY, PADX, MARK_TOP + 250, LEFT, CW, "and come back to it by name.");
    }
    int pages = pages_for(nmark_rows_, MARK_PER), page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    for (int k = 0; k < MARK_PER && page * MARK_PER + k < nmark_rows_; k++) {
        int i = mark_rows_[page * MARK_PER + k];
        const Mark *m = &marks_[i];
        double y = MARK_TOP + k * MARK_ROW;
        char at[32], where[500], name[300];
        fmt_duration(at, sizeof at, m->pos);
        mark_where(m, where, sizeof where);
        if (m->name[0]) snprintf(name, sizeof name, "%s", m->name);
        else snprintf(name, sizeof name, "Bookmark at %s", at);
        double tw = text_w(&T_TIME, at);
        gray(cr, 0);
        row_glyph(cr, ic_bookmark, y, MARK_ROW);
        text(cr, &T_ROW_B, PADX + ROW_IN, y + 54, LEFT, CW - ROW_IN - tw - 40, name);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 94, LEFT, CW - ROW_IN - tw - 40, where);
        gray(cr, 0x44);
        text(cr, &T_TIME, W - PADX, y + 74, RIGHT, 0, at);
        hit(PADX, y, CW, MARK_ROW, A_MARK, i, 1);
        row_divider(cr, y + MARK_ROW);
    }
    draw_pager(cr, page, pages);
    draw_mini(cr);
}

/* ---------- actions ---------- */

static void mark_add_here(void)
{
    status_refresh();   /* the place as of now, not as of the last look */
    if (!S.path[0] || S.dur <= 0) return;
    snprintf(mark_new_path_, sizeof mark_new_path_, "%s", S.path);
    mark_new_pos_ = S.pos;
    kb_text[0] = 0;
    push(V_KEYBOARD, KB_MARK);
}

static void mark_play(int i)
{
    if (i < 0 || i >= nmarks_) return;
    char path[1024];
    double pos = marks_[i].pos;
    snprintf(path, sizeof path, "%s", marks_[i].path);
    if (strcmp(S.path, path) || S.st == ST_STOPPED) {
        int t = library_find(lib, path), ok = 0;
        char key[12], id[20];
        if (t >= 0) {
            const Album *al = &lib->albums[lib->tracks[t].alb];
            for (int k = 0; k < al->ntracks && !ok; k++)
                if (al->tracks[k] == t) { play_list(al->tracks, al->ntracks, k, 0, "ALBUM", al->title); ok = 1; }
            if (!ok) { play_list(&t, 1, 0, 0, "BOOKMARK", track_title(&lib->tracks[t])); ok = 1; }   /* a hidden one */
        } else if (!pod_parse_path(path, key, id)) {
            feeds_reload();
            eps_reload(key);
            for (int k = 0; k < neps_ && !ok; k++) if (!strcmp(eps_[k].id, id)) { play_episode(k); ok = 1; }
        }
        if (!ok) { toast("That one isn't on this Kindle any more"); return; }
    } else {
        int at = -1;   /* opened from Now Playing: back to it */
        for (int d = 0; d < depth_; d++) if (stack_[d].v == V_NOW) at = d;
        if (at >= 0) depth_ = at + 1; else push(V_NOW, 0);
    }
    ipcf("SEEK %.1f", pos);
    ipcf("PLAY");
    status_refresh();
    S.pos = seek_hold_pos_ = pos;
    seek_hold_until_ = now_ms() + 10000;
    snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", path);
}

static int mark_long_press(int i)
{
    if (i < 0 || i >= nmarks_) return 0;
    char at[32], where[256];
    fmt_duration(at, sizeof at, marks_[i].pos);
    mark_where(&marks_[i], where, sizeof where);
    mark_sheet_ = i;
    sheet_open(SH_ITEM, marks_[i].name[0] ? marks_[i].name : at, where);
    sheet_item("Rename", SA_MARK_RENAME, 0, 0);
    sheet_item("Delete bookmark", SA_MARK_DELETE, 0, 0);
    return 1;
}

static void mark_rename(void)
{
    if (mark_sheet_ >= nmarks_) return;
    snprintf(kb_text, sizeof kb_text, "%s", marks_[mark_sheet_].name);
    push(V_KEYBOARD, KB_MARK_RENAME);
    kb_shift = !kb_text[0];
}

static void mark_delete(void)
{
    if (mark_sheet_ < nmarks_) toast(marks_save(mark_sheet_, NULL) ? "Couldn't delete it" : "Deleted");
}

/* The keyboard is done: saves the name. */
static void mark_named(int renaming)
{
    char name[sizeof kb_text];
    snprintf(name, sizeof name, "%s", kb_text);
    str_trim(name);
    int bad;
    if (renaming) {
        if (mark_sheet_ >= nmarks_) return;
        Mark m = marks_[mark_sheet_];
        m.name = name;
        Mark copy = { m.pos, m.made, xstrdup(m.path), name };
        bad = marks_save(mark_sheet_, &copy);
        free(copy.path);
    } else {
        Mark m = { mark_new_pos_, (long)time(NULL), mark_new_path_, name };
        bad = marks_save(-1, &m);
    }
    toast(bad ? "Couldn't save the bookmark" : renaming ? "Renamed" : "Bookmark saved");
}
