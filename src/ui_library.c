/* The Library and its tabs, and the album, playlist, genre and artist screens.
 * Included by ui.c. */
/* ===================================================================== */
/* Library                                                                 */
/* ===================================================================== */

/* Subfolders first, then the tracks directly inside. */
static int folder_entries(int f) { return folders_[f].nsubs + folders_[f].ntracks; }

static void draw_folder_rows(cairo_t *cr, int f, double top, int per, int page)
{
    Folder *fd = &folders_[f];
    int playing = cur_track();
    resume_reload();
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= folder_entries(f)) break;
        double y = top + k * 112;
        char sub[600], dur[32];
        if (i < fd->nsubs) {
            Folder *s = &folders_[fd->subs[i]];
            snprintf(sub, sizeof sub, "%d song%s%s", s->total, s->total == 1 ? "" : "s",
                     s->nsubs ? " \xc2\xb7 folders inside" : "");
            gray(cr, 0);
            cairo_set_line_width(cr, 3);
            /* a small folder tab shape */
            double fx = PADX, fy = y + 34;
            cairo_move_to(cr, fx, fy + 6); cairo_line_to(cr, fx + 16, fy + 6); cairo_line_to(cr, fx + 22, fy + 12);
            cairo_line_to(cr, fx + 44, fy + 12); cairo_line_to(cr, fx + 44, fy + 42); cairo_line_to(cr, fx, fy + 42);
            cairo_close_path(cr); cairo_stroke(cr);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - 156, s->name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - 148, sub);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
            hit(PADX, y, CW, 112, A_OPEN_FOLDER, fd->subs[i], 1);
        } else {
            int t = fd->tracks[i - fd->nsubs];
            Track *tk = &lib->tracks[t];
            double at = resume_at(t);
            char when[32];
            if (at > 0) {
                fmt_duration(when, sizeof when, at);
                snprintf(sub, sizeof sub, "Resume at %s \xc2\xb7 %s", when, track_artist(tk));
            } else snprintf(sub, sizeof sub, "%s", track_artist(tk));
            fmt_duration(dur, sizeof dur, tk->dur);
            double dw = text_w(&T_TIME, dur);
            int on = t == playing;
            gray(cr, 0);
            row_glyph(cr, ic_note, y, 112);
            text(cr, on ? &T_ROW_ON : &T_ROW, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - dw - 90, track_title(tk));
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - dw - 90, sub);
            gray(cr, 0x44);
            text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
            if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - dw - 40, y + 56, 34 }); }
            hit(PADX, y, CW, 112, A_PLAY_FOLDER_TRACK, t, 1);
        }
        row_divider(cr, y + 112);
    }
}

static void ic_moon(cairo_t *cr, Icon ic)
{
    double r = ic.px * 0.42;
    cairo_save(cr);
    cairo_arc(cr, ic.cx, ic.cy, r, 0, 2 * M_PI);
    cairo_clip(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, ic.cx - r, ic.cy - r, 2 * r, 2 * r);
    cairo_arc(cr, ic.cx + r * 0.5, ic.cy - r * 0.4, r * 0.85, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_restore(cr);
}

#define LIST_TOP 322
#define LIST_ROW 112
#define LIST_PER ((PAGER_Y - LIST_TOP) / LIST_ROW)

static int library_count(int t)
{
    if (t == TAB_PODCASTS || t == TAB_RADIO) return listen_count(t);
    return t == TAB_ALBUMS ? lib->nalbums : t == TAB_ARTISTS ? lib->nartists : t == TAB_SONGS ? lib->nsongs + 1
         : t == TAB_PLAYLISTS ? lib->nplaylists : t == TAB_FOLDERS ? folder_entries(0) : t == TAB_GENRES ? lib->ngenres : 1;
}
static const char *auto_hint(int kind)
{
    return kind == AUTO_MOST ? "Fills up as you listen" : kind == AUTO_ADDED ? "New songs show up here"
                                                                             : "Anything over ten minutes";
}
static IconFn auto_icon(int kind) { return kind == AUTO_MOST ? ic_bars : kind == AUTO_ADDED ? ic_plus : ic_clock; }

static int library_per(int t) { return t == TAB_ALBUMS ? grid_per(LIST_TOP) : t == TAB_RECENT ? 1 : LIST_PER; }

static void draw_recent(cairo_t *cr)
{
    recent_reload();
    double y = LIST_TOP + 8;
    int sug[3], nsug = 0;   /* a Sleeve Helper's suggestions: Quick picks, mixes, radios */
    for (int i = 0; i < lib->nplaylists && nsug < 3; i++)
        if (lib->playlists[i].rid && !strcmp(lib->playlists[i].kind, "suggestion") && lib->playlists[i].n) sug[nsug++] = i;
    int nm = marks_count();
    if (!nrecent_books_ && !nrecent_albums_ && !nsug && !nm) {
        gray(cr, 0);
        text(cr, &T_H1_IT_SM, PADX, y + 120, LEFT, CW, "Nothing played yet");
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, y + 190, LEFT, CW, "What you play shows up here.");
        text(cr, &T_BODY, PADX, y + 240, LEFT, CW, "Books pick up where you left off.");
        return;
    }
    if (nrecent_books_) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "CONTINUE LISTENING");
        y += 52;
        for (int i = 0; i < nrecent_books_; i++) {
            Track *t = &lib->tracks[recent_books_[i].track];
            double ry = y + i * 136;
            cover_at(cr, art_album(lib, t->alb, 112), PADX, ry + 12, 112, 2);
            double tx = PADX + 112 + 32, tw = CW - 112 - 32 - 80;
            gray(cr, 0);
            text(cr, &T_ROW_B, tx, ry + 54, LEFT, tw, track_title(t));
            char sub[600], left[32];
            fmt_duration(left, sizeof left, t->dur - recent_books_[i].pos);
            snprintf(sub, sizeof sub, "%s left \xc2\xb7 %s", left, track_artist(t));
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, tx, ry + 94, LEFT, tw, sub);
            double pct = t->dur > 0 ? CLAMP(recent_books_[i].pos / t->dur, 0, 1) : 0;
            gray(cr, 0xcc); cairo_rectangle(cr, tx, ry + 112, tw, 6); cairo_fill(cr);
            gray(cr, 0); cairo_rectangle(cr, tx, ry + 112, tw * pct, 6); cairo_fill(cr);
            ic_play(cr, (Icon){ W - PADX - 28, ry + 68, 48 });
            hit(PADX, ry, CW, 136, A_RESUME_BOOK, recent_books_[i].track, 1);
        }
        y += nrecent_books_ * 136 + 24;
    }
    if (nm) {
        char b[40];
        snprintf(b, sizeof b, "Bookmarks \xc2\xb7 %d", nm);
        gray(cr, 0);
        row_glyph(cr, ic_bookmark, y - 12, 96);
        text(cr, &T_ROW_B, PADX + ROW_IN, y + 49, LEFT, CW - ROW_IN - 80, b);
        gray(cr, 0x88);
        ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 36, 44 });
        hit(PADX, y - 12, CW, 96, A_MARKS, 1, 1);
        row_divider(cr, y + 84);
        y += 108;
    }
    if (nsug) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "FOR YOU");
        y += 44;
        for (int i = 0; i < nsug; i++) {
            const Playlist *pl = &lib->playlists[sug[i]];
            char sub[200];
            snprintf(sub, sizeof sub, "%d song%s \xc2\xb7 from Sleeve Helper", pl->n, pl->n == 1 ? "" : "s");
            gray(cr, 0);
            row_glyph(cr, ic_star, y, 104);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 46, LEFT, CW - ROW_IN - 80, pl->name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 84, LEFT, CW - ROW_IN - 80, sub);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 52, 44 });
            hit(PADX, y, CW, 104, A_OPEN_PLAYLIST, sug[i], 1);
            row_divider(cr, y + 104);
            y += 104;
        }
        y += 20;
    }
    if (nrecent_albums_) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "RECENTLY PLAYED");
        y += 56;
        draw_album_grid(cr, recent_albums_, nrecent_albums_, y, 0);
    }
}


/* ===================================================================== */
/* Sorting: the A–Z label on the tab row opens a choice                    */
/* ===================================================================== */

static const char *const sort_names[NTABS][6] = {
    [TAB_ALBUMS] = { "A\xe2\x80\x93Z", "Artist", "Newest", "Recently added" },
    [TAB_ARTISTS] = { "A\xe2\x80\x93Z", "Most songs", "Most albums" },
    [TAB_SONGS] = { "A\xe2\x80\x93Z", "Artist", "Album", "Recently added", "Longest" },
    [TAB_GENRES] = { "A\xe2\x80\x93Z", "Most songs" },
};
static int sort_[NTABS], sort_loaded_;
static int *alb_order_, *art_order_, *gen_order_, *songs_title_, ord_gen_ = -1, songs_gen_ = -1;

static void sort_load(void)
{
    sort_loaded_ = 1;
    FILE *f = fopen(DATA_DIR "/sort.conf", "r");
    if (!f) return;
    for (int t = 0; t < NTABS; t++) if (fscanf(f, "%d", &sort_[t]) != 1) break;
    fclose(f);
    for (int t = 0; t < NTABS; t++) if (sort_[t] < 0 || sort_[t] >= 6 || !sort_names[t][sort_[t]]) sort_[t] = 0;
}
static void sort_save(void)
{
    FILE *f = fopen(DATA_DIR "/sort.conf", "w");
    if (!f) return;
    for (int t = 0; t < NTABS; t++) fprintf(f, "%d ", sort_[t]);
    fclose(f);
}

static long album_added(int a)
{
    long m = 0;
    for (int k = 0; k < lib->albums[a].ntracks; k++) m = MAX(m, lib->tracks[lib->albums[a].tracks[k]].mtime);
    return m;
}
static int sort_mode_;
static int cmp_album(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    Album *x = &lib->albums[a], *y = &lib->albums[b];
    if (sort_mode_ == 1) {
        r = strcasecmp(x->artist ? x->artist : "", y->artist ? y->artist : "");
        if (!r) r = x->year - y->year;
    } else if (sort_mode_ == 2) r = y->year - x->year;
    else if (sort_mode_ == 3) { long ma = album_added(a), mb = album_added(b); r = ma < mb ? 1 : ma > mb ? -1 : 0; }
    return r ? r : a - b;   /* ties keep the A–Z order */
}
static int cmp_genre(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb;
    int r = sort_mode_ == 1 ? lib->genres[b].ntracks - lib->genres[a].ntracks : 0;
    return r ? r : a - b;
}
static int cmp_artist(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    if (sort_mode_ == 1) r = lib->artists[b].ntracks - lib->artists[a].ntracks;
    else if (sort_mode_ == 2) r = lib->artists[b].nalbums - lib->artists[a].nalbums;
    return r ? r : a - b;
}
static int *title_rank_;
static int cmp_song(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    Track *x = &lib->tracks[a], *y = &lib->tracks[b];
    if (sort_mode_ == 1) {
        r = strcasecmp(track_artist(x), track_artist(y));
        if (!r) r = strcasecmp(lib->albums[x->alb].title, lib->albums[y->alb].title);
        if (!r) r = (x->disc * 1000 + x->track) - (y->disc * 1000 + y->track);
    } else if (sort_mode_ == 2) {
        r = strcasecmp(lib->albums[x->alb].title, lib->albums[y->alb].title);
        if (!r) r = x->alb - y->alb;
        if (!r) r = (x->disc * 1000 + x->track) - (y->disc * 1000 + y->track);
    } else if (sort_mode_ == 3) r = x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : 0;
    else if (sort_mode_ == 4) r = x->dur < y->dur ? 1 : x->dur > y->dur ? -1 : 0;
    return r ? r : title_rank_[a] - title_rank_[b];
}

/* Orders for the library's lists, rebuilt when the library or a sort changes. */
static void ensure_orders(void)
{
    if (!sort_loaded_) sort_load();
    if (ord_gen_ == lib_gen_) return;
    if (songs_gen_ != lib_gen_) {   /* a new library: remember its A–Z song order */
        songs_gen_ = lib_gen_;
        free(songs_title_);
        songs_title_ = xmalloc(sizeof(int) * (lib->nsongs + 1));
        memcpy(songs_title_, lib->songs, sizeof(int) * lib->nsongs);
    }
    ord_gen_ = lib_gen_;
    free(alb_order_); free(art_order_); free(gen_order_);
    gen_order_ = xmalloc(sizeof(int) * (lib->ngenres + 1));
    for (int i = 0; i < lib->ngenres; i++) gen_order_[i] = i;
    sort_mode_ = sort_[TAB_GENRES];
    if (sort_mode_) qsort(gen_order_, lib->ngenres, sizeof(int), cmp_genre);
    alb_order_ = xmalloc(sizeof(int) * (lib->nalbums + 1));
    art_order_ = xmalloc(sizeof(int) * (lib->nartists + 1));
    for (int i = 0; i < lib->nalbums; i++) alb_order_[i] = i;
    for (int i = 0; i < lib->nartists; i++) art_order_[i] = i;
    sort_mode_ = sort_[TAB_ALBUMS];
    if (sort_mode_) qsort(alb_order_, lib->nalbums, sizeof(int), cmp_album);
    sort_mode_ = sort_[TAB_ARTISTS];
    if (sort_mode_) qsort(art_order_, lib->nartists, sizeof(int), cmp_artist);
    memcpy(lib->songs, songs_title_, sizeof(int) * lib->nsongs);
    sort_mode_ = sort_[TAB_SONGS];
    if (sort_mode_) {
        title_rank_ = xmalloc(sizeof(int) * (lib->ntracks + 1));
        for (int i = 0; i < lib->nsongs; i++) title_rank_[lib->songs[i]] = i;
        qsort(lib->songs, lib->nsongs, sizeof(int), cmp_song);
        free(title_rank_);
        title_rank_ = NULL;
    }
}

static void open_sort_choice(int tab)
{
    sheet_open(SH_CHOICE, "Sort by", tab_names[tab]);
    sheet_.choice = CH_SORT + tab;
    for (int i = 0; i < 6 && sort_names[tab][i]; i++) sheet_item(sort_names[tab][i], SA_CHOICE, i, sort_[tab] == i);
}

static enum Present sort_set(int tab, int v)
{
    sort_[tab] = v;
    sort_save();
    ord_gen_ = -1;   /* rebuild; the A–Z copy stays, the library didn't change */
    tab_page[tab] = 0;
    return P_NAV;
}

static void draw_library(cairo_t *cr)
{
    ensure_orders();
    gray(cr, 0);
    text(cr, &T_HERO, PADX, 40 + 100, LEFT, 0, "Library");
    ic_close(cr, (Icon){ W - PADX - 40, 108, 56 });
    hit(W - PADX - 96, 52, 112, 112, A_CLOSE, 0, 1);
    ic_sliders(cr, (Icon){ W - PADX - 40 - 128, 108, 56 });
    hit(W - PADX - 96 - 128, 52, 112, 112, A_SETTINGS, 0, 1);
    ic_search(cr, (Icon){ W - PADX - 40 - 256, 108, 60 });
    hit(W - PADX - 96 - 256, 52, 112, 112, A_SEARCH, 0, 1);

    if (!(cfg.tabs & (1u << tab_))) tab_ = cfg.start_tab;
    double x = PADX, base = 254;
    /* nine tabs don't fit at full size when all are on: close the gaps, then shrink the text */
    static const Style T_TAB_SM = { F_INTER, 32, 0, 0 }, T_TAB_SM_ON = { F_INTER_SEMI, 32, 0, 0 };
    int ntab = 0, small = 0;
    double sum = 0, gap = 44;
    for (int k = 0; k < NTABS; k++)
        if (cfg.tabs & (1u << tab_order[k])) { sum += text_w(tab_order[k] == tab_ ? &T_TAB_ON : &T_TAB, tab_names[tab_order[k]]); ntab++; }
    if (ntab > 1 && sum + gap * (ntab - 1) > CW) gap = (CW - sum) / (ntab - 1);
    if (gap < 26) {
        small = 1;
        sum = 0;
        for (int k = 0; k < NTABS; k++)
            if (cfg.tabs & (1u << tab_order[k])) sum += text_w(tab_order[k] == tab_ ? &T_TAB_SM_ON : &T_TAB_SM, tab_names[tab_order[k]]);
        gap = ntab > 1 ? MIN(44, (CW - sum) / (ntab - 1)) : 44;
    }
    int from = 0, to = NTABS;
    if (gap < 14) {   /* bigger text: as many as fit around the open one, the rest behind arrows */
        small = 0;
        gap = 40;
        int at = 0;
        while (tab_order[at] != tab_) at++;
        from = at;
        to = at + 1;
        double used = text_w(&T_TAB_ON, tab_names[tab_]);
        for (int more = 1; more; ) {
            more = 0;
            for (int side = 0; side < 2; side++) {
                int k = side ? to : from - 1;
                while (k >= 0 && k < NTABS && !(cfg.tabs & (1u << tab_order[k]))) k += side ? 1 : -1;
                if (k < 0 || k >= NTABS) continue;
                double w = text_w(&T_TAB, tab_names[tab_order[k]]) + gap;
                if (used + w > CW - 2 * 64) continue;
                used += w;
                if (side) to = k + 1; else from = k;
                more = 1;
            }
        }
        int before = -1, after = -1;
        for (int k = 0; k < NTABS; k++)
            if (cfg.tabs & (1u << tab_order[k])) { if (k < from) before = k; else if (k >= to && after < 0) after = k; }
        gray(cr, 0);
        if (before >= 0) {
            ic_chevron_left(cr, (Icon){ PADX + 14, base - 12, 40 });
            hit(0, 184, PADX + 52, 100, A_TAB, tab_order[before], 0);
            x += 64;
        }
        if (after >= 0) {
            ic_chevron_right(cr, (Icon){ W - PADX - 14, base - 12, 40 });
            hit(W - PADX - 52, 184, PADX + 52, 100, A_TAB, tab_order[after], 0);
        }
    }
    for (int k = from; k < to; k++) {
        int i = tab_order[k];
        if (!(cfg.tabs & (1u << i))) continue;
        const Style *st = small ? (i == tab_ ? &T_TAB_SM_ON : &T_TAB_SM) : i == tab_ ? &T_TAB_ON : &T_TAB;
        gray(cr, i == tab_ ? 0 : 0x55);
        double w = text(cr, st, x, base, LEFT, 0, tab_names[i]);
        if (i == tab_) { gray(cr, 0); cairo_rectangle(cr, x, 270, w, 8); cairo_fill(cr); }
        hit(x - gap / 2, 184, w + gap, 100, A_TAB, i, 0);
        x += w + gap;
    }
    gray(cr, 0);
    cairo_rectangle(cr, PADX, 276, CW, 2);
    cairo_fill(cr);
    if (tab_ < NTABS && sort_names[tab_][0]) {   /* the sort, as a small menu */
        /* on the page row's left, where it fits whatever tabs are on */
        const char *sn = sort_names[tab_][sort_[tab_]];
        double sw = text_w(&T_META, sn), cy = PAGER_Y + 48;
        gray(cr, 0x44);
        text(cr, &T_META, PADX, cy + 11, LEFT, 0, sn);
        ic_chevron_down(cr, (Icon){ PADX + sw + 24, cy, 32 });
        hit(PADX - 20, cy - 50, sw + 80, 100, A_SORT, tab_, 1);
    }

    int n = library_count(tab_), per = library_per(tab_), pages = pages_for(n, per);
    int page = tab_page[tab_] = CLAMP(tab_page[tab_], 0, pages - 1);
    int playing = cur_track();

    if (tab_ == TAB_RECENT) {
        draw_recent(cr);
        draw_mini(cr);
        return;
    } else if (tab_ == TAB_PODCASTS) {
        draw_podcasts_tab(cr, page, per);
    } else if (tab_ == TAB_RADIO) {
        draw_radio_tab(cr, page, per);
    } else if (tab_ == TAB_ALBUMS) {
        draw_album_grid(cr, alb_order_, lib->nalbums, LIST_TOP, page);
    } else if (tab_ == TAB_FOLDERS) {
        draw_folder_rows(cr, 0, LIST_TOP, per, page);
    } else {
        for (int k = 0; k < per; k++) {
            int i = page * per + k;
            if (i >= n) break;
            double y = LIST_TOP + k * LIST_ROW;
            char sub[600], dur[32];
            if (tab_ == TAB_GENRES) {
                int gi = gen_order_[i];
                Genre *g = &lib->genres[gi];
                int nal = 0, last = -1;
                for (int k2 = 0; k2 < g->ntracks; k2++) {   /* tracks come grouped by album */
                    int a = lib->tracks[g->tracks[k2]].alb;
                    if (a != last) { nal++; last = a; }
                }
                snprintf(sub, sizeof sub, "%d song%s \xc2\xb7 %d album%s", g->ntracks, g->ntracks == 1 ? "" : "s", nal,
                         nal == 1 ? "" : "s");
                gray(cr, 0);
                row_glyph(cr, ic_tag, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, g->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_GENRE, gi, 1);
            } else if (tab_ == TAB_ARTISTS) {
                int ai = art_order_[i];
                Artist *ar = &lib->artists[ai];
                snprintf(sub, sizeof sub, "%d album%s \xc2\xb7 %d song%s", ar->nalbums, ar->nalbums == 1 ? "" : "s",
                         ar->ntracks, ar->ntracks == 1 ? "" : "s");
                gray(cr, 0);
                row_glyph(cr, ic_person, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, ar->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_ARTIST, ai, 1);
            } else if (tab_ == TAB_SONGS && i == 0) {
                gray(cr, 0);
                ic_shuffle(cr, (Icon){ PADX + 26, y + LIST_ROW / 2.0, 48 });
                text(cr, &T_ROW_B, PADX + 76, y + 50, LEFT, CW - 80, "Shuffle all");
                snprintf(sub, sizeof sub, "%d song%s", lib->nsongs, lib->nsongs == 1 ? "" : "s");
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + 76, y + 90, LEFT, CW - 80, sub);
                hit(PADX, y, CW, LIST_ROW, A_SHUFFLE_SONGS, 0, 1);
            } else if (tab_ == TAB_SONGS) {
                int si = i - 1, ti = lib->songs[si];
                Track *t = &lib->tracks[ti];
                snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
                fmt_duration(dur, sizeof dur, t->dur);
                int on = ti == playing;
                double dw = text_w(&T_TIME, dur);
                gray(cr, 0);
                row_glyph(cr, ic_note, y, LIST_ROW);
                text(cr, on ? &T_ROW_ON : &T_ROW, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - dw - 90, track_title(t));
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - dw - 90, sub);
                gray(cr, 0x44);
                text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
                if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - dw - 40, y + 56, 34 }); }
                hit(PADX, y, CW, LIST_ROW, A_PLAY_SONG, si, 1);
            } else {
                Playlist *pl = &lib->playlists[i];
                double d = 0;
                for (int k2 = 0; k2 < pl->n; k2++) d += lib->tracks[pl->tracks[k2]].dur;
                if (pl->favourites && !pl->n) snprintf(sub, sizeof sub, "Tap the heart on a song to keep it here");
                else if (pl->autok && !pl->n) snprintf(sub, sizeof sub, "%s", auto_hint(pl->autok));
                else snprintf(sub, sizeof sub, "%s%d song%s \xc2\xb7 %d min%s",
                              pl->rid && !strcmp(pl->kind, "suggestion") ? "Suggested \xc2\xb7 " : "", pl->n,
                              pl->n == 1 ? "" : "s", (int)(d / 60 + 0.5),
                              pl->rid && remote_keep(pl->srv, pl->rid, -1) ? " \xc2\xb7 kept on this Kindle" : "");
                gray(cr, 0);
                if (pl->favourites) ic_heart(cr, (Icon){ PADX + 26, y + LIST_ROW / 2.0, 46 }, 1);
                else if (pl->autok) row_glyph(cr, auto_icon(pl->autok), y, LIST_ROW);
                else row_glyph(cr, pl->rid && !strcmp(pl->kind, "suggestion") ? ic_star : ic_list, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, pl->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_PLAYLIST, i, 1);
            }
            row_divider(cr, y + LIST_ROW);
        }
    }
    draw_pager(cr, page, pages);
    draw_mini(cr);
}

/* ===================================================================== */
/* Album / playlist                                                        */
/* ===================================================================== */

#define HEAD_CS (W < 1000 ? 320 : 400)   /* the cover at the top of a list */
#define TRACKS_TOP (192 + HEAD_CS)
#define TRACK_ROW 108
#define TRACKS_PER ((PAGER_Y - 12 - TRACKS_TOP) / TRACK_ROW)

static void view_tracks(const Frame *f, const int **tracks, int *n)
{
    if (f->v == V_ALBUM) { *tracks = lib->albums[f->id].tracks; *n = lib->albums[f->id].ntracks; }
    else if (f->v == V_GENRE) { *tracks = lib->genres[f->id].tracks; *n = lib->genres[f->id].ntracks; }
    else { *tracks = lib->playlists[f->id].tracks; *n = lib->playlists[f->id].n; }
}

static void draw_tracklist(cairo_t *cr)
{
    Frame *f = &TOP;
    const int *tr;
    int n;
    view_tracks(f, &tr, &n);
    int is_album = f->v == V_ALBUM;
    double total = 0;
    for (int i = 0; i < n; i++) total += lib->tracks[tr[i]].dur;

    draw_back(cr, is_album ? (depth_ > 1 && stack_[depth_ - 2].v == V_ARTIST ? lib->artists[stack_[depth_ - 2].id].name : "Albums")
                           : f->v == V_GENRE ? "Genres" : "Playlists");

    cairo_surface_t *cov;
    const char *title, *by;
    char over[96];
    if (is_album) {
        Album *al = &lib->albums[f->id];
        cov = art_album(lib, f->id, HEAD_CS);
        title = al->title;
        by = al->artist;
        if (al->year) snprintf(over, sizeof over, "ALBUM \xc2\xb7 %d%s", al->year, al->remote ? " \xc2\xb7 ON A SERVER" : "");
        else snprintf(over, sizeof over, "ALBUM%s", al->remote ? " \xc2\xb7 ON A SERVER" : "");
    } else if (f->v == V_GENRE) {
        Genre *g = &lib->genres[f->id];
        cov = art_drawn(fnv1a(g->name), g->name, "Genre", HEAD_CS, 1);
        title = g->name;
        by = NULL;
        snprintf(over, sizeof over, "GENRE");
    } else {
        Playlist *pl = &lib->playlists[f->id];
        cov = art_drawn(fnv1a(pl->name), pl->name, pl->favourites || pl->autok ? "Sleeve" : "Playlist", HEAD_CS, 1);
        title = pl->name;
        by = NULL;
        snprintf(over, sizeof over, "%s", pl->autok ? "AUTOMATIC PLAYLIST" : "PLAYLIST");
    }
    cover_at(cr, cov, PADX, 152, HEAD_CS, 3);

    double ix = PADX + HEAD_CS + 56, iw = W - PADX - ix;
    gray(cr, 0x55);
    text(cr, &T_OVERLINE, ix, 176, LEFT, iw, over);
    gray(cr, 0);
    double y;
    if (text_w(&T_H1_IT, title) <= iw) {
        text(cr, &T_H1_IT, ix, 268, LEFT, iw, title);
        y = 268;
    } else {
        int lines = text_wrap(cr, &T_H1_IT_SM, ix, 252, iw, 82, 2, LEFT, title);
        y = 252 + (lines - 1) * 82;
    }
    if (by) { y += 56; text(cr, &T_SUB, ix, y, LEFT, iw, by); }
    char meta[96];
    snprintf(meta, sizeof meta, "%d track%s \xc2\xb7 %d min", n, n == 1 ? "" : "s", (int)(total / 60 + 0.5));
    gray(cr, 0x55);
    if (!n || y + 56 <= 152 + HEAD_CS - 96) text(cr, &T_META, ix, y + 46, LEFT, iw, meta);

    if (n) {
        double by0 = 152 + HEAD_CS - 96;
        gray(cr, 0);
        double pw = 32 + 40 + 14 + text_w(&T_BTN, "Play") + 40;
        pill(cr, ix, by0, pw, 96, 1);
        gray(cr, 0xff);
        ic_play(cr, (Icon){ ix + 32 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, ix + 32 + 40 + 14, by0 + 59, LEFT, 0, "Play");
        hit(ix, by0, pw, 96, A_PLAY_VIEW, 0, 1);
        double sx = ix + pw + 20, sw = 28 + 40 + 14 + text_w(&T_BTN, "Shuffle") + 36;
        int room = sx + sw + (is_album && lib->albums[f->id].remote ? 116 : 0) <= W - PADX;
        if (!room) sw = 96;   /* just the arrows */
        gray(cr, 0);
        pill(cr, sx, by0, sw, 96, 0);
        ic_shuffle(cr, (Icon){ sx + 28 + 20, by0 + 48, 40 });
        if (room) text(cr, &T_BTN, sx + 28 + 40 + 14, by0 + 59, LEFT, 0, "Shuffle");
        hit(sx, by0, sw, 96, A_SHUFFLE_VIEW, 0, 1);
        if (is_album && lib->albums[f->id].remote) {   /* keep offline: a round download button */
            double kx = sx + sw + 20;
            gray(cr, 0);
            cairo_set_line_width(cr, 3);
            cairo_new_sub_path(cr);
            cairo_arc(cr, kx + 48, by0 + 48, 46, 0, 2 * M_PI);
            cairo_stroke(cr);
            ic_download(cr, (Icon){ kx + 48, by0 + 48, 44 });
            hit(kx, by0, 96, 96, A_KEEP_OFFLINE, f->id, 1);
        }
    }

    gray(cr, 0);
    cairo_rectangle(cr, PADX, TRACKS_TOP, CW, 2);
    cairo_fill(cr);
    if (!n && f->v == V_PLAYLIST) {
        const Playlist *pl = &lib->playlists[f->id];
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, TRACKS_TOP + 90, LEFT, CW, pl->autok ? auto_hint(pl->autok)
             : pl->favourites ? "Tap the heart on a song to keep it here" : "Nothing in this one yet");
    }
    int pages = pages_for(n, TRACKS_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    int playing = cur_track();
    for (int k = 0; k < TRACKS_PER; k++) {
        int i = f->page * TRACKS_PER + k;
        if (i >= n) break;
        Track *t = &lib->tracks[tr[i]];
        double ry = TRACKS_TOP + 2 + k * TRACK_ROW;
        int on = tr[i] == playing;
        if (on) { gray(cr, 0xee); cairo_rectangle(cr, PADX - 24, ry, CW + 48, TRACK_ROW - 2); cairo_fill(cr); }
        char num[16], dur[32];
        snprintf(num, sizeof num, "%d", is_album && t->track ? t->track : i + 1);
        fmt_duration(dur, sizeof dur, t->dur);
        double dw = text_w(&T_TIME, dur);
        gray(cr, 0);
        if (on) ic_bars(cr, (Icon){ PADX + 20, ry + TRACK_ROW / 2.0, 40 });
        else { gray(cr, 0x55); text(cr, &T_NUM, PADX, ry + 66, LEFT, 0, num); }
        gray(cr, 0);
        const char *label = track_title(t);
        char withartist[600];
        if (!is_album) {
            snprintf(withartist, sizeof withartist, "%s", label);
        }
        char here[700];
        if (!wifi_ok_ && !strncmp(t->path, "srv:", 4) && !remote_cached(t->path, here, sizeof here)) gray(cr, 0x99);   /* can't play now */
        text(cr, on ? &T_ROW_ON : &T_ROW, PADX + 84, is_album ? ry + 66 : ry + 50, LEFT, CW - 84 - dw - 32,
             is_album ? label : withartist);
        if (!is_album) {
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + 84, ry + 88, LEFT, CW - 84 - dw - 32, track_artist(t));
        }
        gray(cr, on ? 0 : 0x44);
        text(cr, &T_TIME, W - PADX, ry + 66, RIGHT, 0, dur);
        row_divider(cr, ry + TRACK_ROW);
        hit(PADX - 24, ry, CW + 48, TRACK_ROW - 2, A_PLAY_IN_VIEW, i, 1);
    }

    if (pages > 1) {
        double cy = PAGER_Y + 48;
        char t[64];
        int a = f->page * TRACKS_PER + 1, b = MIN(n, (f->page + 1) * TRACKS_PER);
        snprintf(t, sizeof t, "Tracks %d\xe2\x80\x93%d of %d", a, b, n);
        gray(cr, 0x55);
        text(cr, &T_SMALL, PADX, cy + 10, LEFT, 0, t);
        for (int side = 0; side < 2; side++) {
            double bx = side ? W - PADX - 44 : W - PADX - 44 - 120;
            int en = side ? f->page < pages - 1 : f->page > 0;
            gray(cr, en ? 0 : 0xbb);
            cairo_set_line_width(cr, 2);
            cairo_arc(cr, bx, cy, 44, 0, 2 * M_PI);
            cairo_stroke(cr);
            gray(cr, en ? 0 : 0x88);
            if (side) ic_chevron_right(cr, (Icon){ bx, cy, 40 });
            else ic_chevron_left(cr, (Icon){ bx, cy, 40 });
            if (en) hit(bx - 56, cy - 56, 112, 112, side ? A_PAGE_NEXT : A_PAGE_PREV, 0, 1);
        }
    }
    draw_mini(cr);
}

/* ===================================================================== */
/* Artist                                                                  */
/* ===================================================================== */

static void draw_artist(cairo_t *cr)
{
    Frame *f = &TOP;
    Artist *ar = &lib->artists[f->id];
    draw_back(cr, "Artists");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 152 + 80, LEFT, CW, ar->name);
    char sub[96];
    snprintf(sub, sizeof sub, "%d album%s \xc2\xb7 %d song%s", ar->nalbums, ar->nalbums == 1 ? "" : "s",
             ar->ntracks, ar->ntracks == 1 ? "" : "s");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 152 + 80 + 56, LEFT, CW, sub);
    int pages = pages_for(ar->nalbums, grid_per(340));
    f->page = CLAMP(f->page, 0, pages - 1);
    draw_album_grid(cr, ar->albums, ar->nalbums, 340, f->page);
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}
