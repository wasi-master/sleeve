/* File info. Included by ui.c. */
/* ===================================================================== */
/* File info                                                               */
/* ===================================================================== */

static int is_found_cover(const Album *al);
static int tags_editable(const int *t, int n);
static int has_found_lyrics(const char *path);
static void draw_info(cairo_t *cr)
{
    Track *t = &lib->tracks[TOP.id];
    draw_back(cr, "Back");
    cairo_set_line_width(cr, 2.5);
    if (tags_editable(&TOP.id, 1)) draw_small_pill(cr, W - PADX, 44, "Edit tags", 0, A_TAG_OPEN, 0);
    gray(cr, 0);
    text(cr, &T_TITLE_SM, PADX, 220, LEFT, CW, track_title(t));
    gray(cr, 0x55);
    text(cr, &T_SUB, PADX, 282, LEFT, CW, track_artist(t));

    char file[800];
    int remote = t->ralbum != NULL, here = 1;
    if (remote) here = remote_cached(t->path, file, sizeof file);
    else snprintf(file, sizeof file, "%s", t->path);
    TagInfo ti = { 0 };
    struct stat st = { 0 };
    if (here) { tags_read(file, &ti); stat(file, &st); }

    struct { const char *k; char v[400]; } rows[20];
    int n = 0;
#define ROW(key, ...) do { rows[n].k = key; snprintf(rows[n].v, sizeof rows[n].v, __VA_ARGS__); n++; } while (0)
    ROW("Album", "%s", lib->albums[t->alb].title);
    if (t->albumartist[0]) ROW("Album artist", "%s", t->albumartist);
    if (t->year) ROW("Year", "%d", t->year);
    if (t->track) { if (t->disc > 1) ROW("Track", "%d, disc %d", t->track, t->disc); else ROW("Track", "%d", t->track); }
    char d[32];
    fmt_duration(d, sizeof d, t->dur);
    ROW("Length", "%s", d);
    if (here) {
        const char *ext = strrchr(file, '.');
        char fmt[16] = "";
        for (int i = 0; ext && ext[i + 1] && i < 15; i++) fmt[i] = (char)toupper((unsigned char)ext[i + 1]);
        char sz[32];
        fmt_size(sz, sizeof sz, st.st_size);
        if (t->dur > 0) ROW("Format", "%s \xc2\xb7 %s \xc2\xb7 about %d kbps", fmt, sz, (int)(st.st_size * 8 / t->dur / 1000));
        else ROW("Format", "%s \xc2\xb7 %s", fmt, sz);
        ROW("Cover", "%s", ti.has_art ? "In the file" : is_found_cover(&lib->albums[t->alb]) ? "Looked up" : lib->albums[t->alb].art_path ? "From a folder or the server cache" : "None");
        if (ti.has_rg & 1) ROW("ReplayGain", "Track %+.1f dB%s", ti.rg_track, (ti.has_rg & 2) ? "" : "");
        if (ti.has_rg & 2) ROW("ReplayGain album", "%+.1f dB", ti.rg_album);
        char *ly = tags_lyrics(file);
        char lrc[820];
        snprintf(lrc, sizeof lrc, "%s", file);
        char *dot = strrchr(lrc, '.');
        if (dot) strcpy(dot, ".lrc");
        struct stat ls;
        ROW("Lyrics", "%s", !stat(lrc, &ls) ? ".lrc file" : ly ? "In the file" : has_found_lyrics(t->path) ? "Looked up" : "None");
        free(ly);
    }
    if (remote) {
        char key[12], id[100];
        Server sv;
        remote_parse_path(t->path, key, id, sizeof id);
        ROW("Server", "%s", remote_server_for(key, &sv) ? "Removed" : sv.name);
        ROW("On this Kindle", "%s", here ? "In the cache" : "Not yet; it downloads when played");
    } else ROW("File", "%s", t->path + (strncmp(t->path, MUSIC_DIR "/", strlen(MUSIC_DIR) + 1) ? 0 : strlen(MUSIC_DIR) + 1));
#undef ROW
    double y = 340;
    for (int i = 0; i < n && y < PAGER_Y; i++) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 36, LEFT, CW, rows[i].k);
        gray(cr, 0);
        int l = text_wrap(cr, &T_ROW, PADX, y + 84, CW, 46, 3, LEFT, rows[i].v);
        y += 84 + (l - 1) * 46 + 32;
    }
    draw_mini(cr);
}
