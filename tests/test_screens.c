/* Edits tags and the equalizer by tapping the real screens. Run with
 * tests/run-screens.sh, which makes the songs. */
#include "../src/ui.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("    FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define BAND MUSIC_DIR "/Some Band/First Album/"

static int tap(int a, int arg)
{
    render();
    for (int i = 0; i < nhits; i++)
        if (hits[i].act == a && hits[i].arg == arg) { Hit h = hits[i]; act(&h, h.r.x + 1); return 1; }
    return 0;
}
static int pick(const char *label)
{
    for (int i = 0; i < sheet_.n; i++) if (!strcmp(sheet_.items[i].label, label)) { sheet_act(i); return 1; }
    return 0;
}
static int hold(int a, int arg, const char *item)
{
    Hit h = { { 0 }, a, arg, 1 };
    return long_press(&h) && pick(item);
}
static void type(const char *s)
{
    snprintf(kb_text, sizeof kb_text, "%s", s);
    CHECK(tap(A_KB_DONE, 0), "no Set button");
}
static void settle(void)
{
    for (int i = 0; i < 400; i++) { usleep(25000); tags_poll(); if (!tags_busy()) return; }
    CHECK(0, "still busy after ten seconds");
}
static const char *has(const char *path, int f)
{
    static TagFields t;
    tags_fields(path, &t);
    return t.v[f];
}
static int song(const char *path) { return library_find(lib, path); }
static size_t cover(const char *path)
{
    uint8_t *d = NULL;
    size_t n = 0;
    tags_art(path, &d, &n);
    free(d);
    return n;
}

static void tags(void)
{
    const char *p1 = BAND "01 Opening.mp3", *p2 = BAND "02 Middle.flac", *p3 = BAND "03 - A Guest - Ending.m4a", *p4 = BAND "04.opus";
    int a = lib->tracks[song(p1)].alb;
    push(V_ALBUM, a);
    CHECK(hold(A_OPEN_ALBUM, a, "Edit tags") && TOP.v == V_TAGS && ed_.n == 4, "the album opens: %d", ed_.n);
    CHECK(tag_mixed(TAG_ALL, TF_TITLE) && !tag_mixed(TAG_ALL, TF_ARTIST), "titles differ, artists don't");
    /* a mixed field left empty stays */
    CHECK(tap(A_TAG, TA_FIELD + TF_TITLE) && !kb_text[0], "Mixed starts empty");
    type("");
    CHECK(!tags_dirty(), "nothing changed");
    /* suggestions come from the library */
    CHECK(tap(A_TAG, TA_FIELD + TF_ARTIST) && !strcmp(kb_text, "Wrong"), "has the old one: %s", kb_text);
    snprintf(kb_text, sizeof kb_text, "Some Band; dex");
    CHECK(tap(A_TAG_PICK, 0) && !strcmp(kb_text, "Some Band; Dexter"), "picked: %s", kb_text);
    type(kb_text);
    tap(A_TAG, TA_FIELD + TF_ALBUM); type("First Album");
    tap(A_TAG, TA_FIELD + TF_YEAR); type("abc");
    CHECK(TOP.v == V_KEYBOARD, "a year is a number");
    type("1987");
    CHECK(tap(A_TAG, TA_FILL) && pick("Titles and numbers from the file names"), "Fill in");
    CHECK(!strcmp(ed_.now[0].v[TF_TITLE], "Opening") && !strcmp(ed_.now[0].v[TF_TRACK], "01") == 0 && atoi(ed_.now[0].v[TF_TRACK]) == 1, "1: %s", ed_.now[0].v[TF_TITLE]);
    CHECK(!strcmp(ed_.now[2].v[TF_TITLE], "Ending") && !strcmp(ed_.now[2].v[TF_ARTIST], "A Guest"), "3: %s by %s", ed_.now[2].v[TF_TITLE], ed_.now[2].v[TF_ARTIST]);
    CHECK(!strcmp(ed_.now[3].v[TF_TITLE], "Track 4") && atoi(ed_.now[3].v[TF_TRACK]) == 4, "4 keeps its title: %s", ed_.now[3].v[TF_TITLE]);
    CHECK(tap(A_TAG, TA_FILL) && pick("Number them in this order"), "Fill in");
    CHECK(tap(A_TAG, TA_COVER) && pick("art.jpg"), "the picture beside the songs");
    /* one of them by itself */
    CHECK(tap(A_TAG, TA_SONGS) && tap(A_TAG, TA_SONG + 1) && TOP.id == 1, "the second song");
    tap(A_TAG, TA_FIELD + TF_TITLE); type("The middle");
    CHECK(tap(A_TAG, TA_NEXT) && TOP.id == 2, "next");
    pop(); pop();
    CHECK(TOP.v == V_TAGS && TOP.id == TAG_ALL && tags_dirty(), "back to all of them, changes kept");
    pop();
    CHECK(sheet_.kind == SH_CHOICE && TOP.v == V_TAGS, "leaving asks");
    CHECK(pick("Save") && tags_busy(), "saving");
    settle();
    CHECK(TOP.v == V_ALBUM && !strcmp(lib->albums[TOP.id].title, "First Album"), "back on the album under its new name");
    CHECK(lib->albums[TOP.id].ntracks == 3 || lib->albums[TOP.id].ntracks == 4, "with its songs: %d", lib->albums[TOP.id].ntracks);
    CHECK(!strcmp(has(p2, TF_TITLE), "The middle") && !strcmp(has(p2, TF_ARTIST), "Some Band; Dexter") && !strcmp(has(p2, TF_TRACK), "2/4"), "in the file");
    CHECK(!strcmp(has(p4, TF_YEAR), "1987") && cover(p1) && cover(p2) && cover(p3) && cover(p4), "year and covers");
    CHECK(lib->albums[TOP.id].art_embedded && !strcmp(lib->tracks[song(p2)].title, "The middle"), "the library knows");

    /* undo */
    int t = song(p2);
    open_tags(&t, 1);
    CHECK(TOP.id == 0 && tap(A_TAG, TA_UNDO), "Undo is offered");
    settle();
    CHECK(!strcmp(has(p1, TF_TITLE), "Track 1") && !strcmp(has(p3, TF_ARTIST), "Wrong") && !strcmp(has(p4, TF_ALBUM), "Wronk") && !has(p4, TF_YEAR)[0] &&
          !cover(p1) && !cover(p3), "all as it was");
    CHECK(!undo_.n && access(TAG_UNDO_DIR "/0.pic", F_OK), "nothing left to undo");

    /* a file that can't be changed says so, and the rest goes ahead */
    char *d;
    size_t n;
    read_file(p1, &d, &n);
    FILE *f = fopen(BAND "05 Not music.flac", "w");
    fwrite(d, 1, n, f);
    fclose(f);
    free(d);
    lib_dirty_ = 1; depth_ = 1; lib_reload_if_dirty();
    int five[5], k = 0;
    for (int i = 0; i < lib->ntracks; i++) if (strstr(lib->tracks[i].path, "First Album")) five[k++] = i;
    open_tags(five, k);
    tag_set(TAG_ALL, TF_GENRE, "Folk");
    tags_save();
    settle();
    CHECK(TOP.v == V_TAGS && strstr(toast_, "1 of 5 not changed"), "says so: %s", toast_);
    CHECK(!strcmp(has(p3, TF_GENRE), "Folk") && tags_dirty(), "the others are done, the odd one still waits");
    pop(); pick("Don't save");
    CHECK(TOP.v != V_TAGS && !ed_.n, "left");

    /* from the folders */
    t = song(p1);
    open_tags(&t, 1);
    tap(A_TAG, TA_FILL); pick("Album and artist from the folders");
    CHECK(!strcmp(ed_.now[0].v[TF_ALBUM], "First Album") && !strcmp(ed_.now[0].v[TF_ALBUMARTIST], "Some Band"), "from the folders");
    tap(A_TAG, TA_FILL); pick("Start over");
    CHECK(!tags_dirty(), "started over");
    pop();
    CHECK(TOP.v != V_TAGS, "nothing to ask about");
}

static void equalizer(void)
{
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_SOUND);
    CHECK(tap(A_SET, SET_EQ_EDIT << 8) && TOP.v == V_EQ, "opens");
    CHECK(tap(A_EQ, EQ_PICK + 2) && TOP.id == 2, "the third band");
    for (int i = 0; i < 4; i++) tap(A_EQ, EQ_MORE + EQF_GAIN);
    CHECK(cfg.band[2].gain == 20, "four steps up is 2 dB: %d", cfg.band[2].gain);
    tap(A_EQ, EQ_LESS + EQF_HZ);
    CHECK(cfg.band[2].hz == 950, "a step down from 1 kHz: %d", cfg.band[2].hz);
    tap(A_EQ, EQ_TYPE + EQF_HZ); type("3k");
    CHECK(cfg.band[2].hz == 3000 && TOP.v == V_EQ, "typed: %d", cfg.band[2].hz);
    tap(A_EQ, EQ_TYPE + EQF_GAIN); type("55");
    CHECK(TOP.v == V_KEYBOARD, "55 dB is refused");
    type("-4,5");
    CHECK(cfg.band[2].gain == -45, "a decimal comma: %d", cfg.band[2].gain);
    CHECK(tap(A_EQ, EQ_SHAPE + EQ_HIGH) && cfg.band[2].kind == EQ_HIGH, "a shelf");
    CHECK(tap(A_EQ, EQ_ADD) && cfg.nband == 6 && TOP.id == 5, "another band");
    /* drag its dot: up and to the right */
    render();
    Hit dot = { 0 };
    for (int i = 0; i < nhits; i++) if (hits[i].act == A_EQ_DOT && hits[i].arg == 5) dot = hits[i];
    CHECK(dot.act && is_draggable(&dot), "has a dot");
    drag_preview(&dot, (int)eq_x(8000), (int)eq_y(6));
    drag_y_ = (int)eq_y(6);
    act(&dot, (int)eq_x(8000));
    CHECK(cfg.band[5].hz == 8000 && cfg.band[5].gain == 60, "dragged to %d Hz, %d", cfg.band[5].hz, cfg.band[5].gain);
    int was = cfg.band[5].gain;
    drag_y_ = (int)eq_y(6) + 12;
    act(&dot, (int)eq_x(8000) + 8);
    CHECK(cfg.band[5].gain == was, "a tap near its middle moves nothing");
    Settings now = cfg;
    settings_load();
    CHECK(!memcmp(&now, &cfg, sizeof cfg), "kept on disk");
    for (int i = 0; i < 9; i++) tap(A_EQ, EQ_ADD);
    CHECK(cfg.nband == EQ_MAX, "ten at most");
    for (int i = 0; i < 12; i++) tap(A_EQ, EQ_REMOVE);
    CHECK(cfg.nband == 0, "and none at least");
    render();
    tap(A_EQ, EQ_FLAT);
    CHECK(cfg.nband == 5, "flat again");
    mkdir_p(EQ_DIR);
    FILE *f = fopen(EQ_DIR "/My buds ParametricEQ.txt", "w");
    fputs("Preamp: -5 dB\nFilter 1: ON LSC Fc 105 Hz Gain 4.5 dB Q 0.70\nFilter 2: ON PK Fc 3000 Hz Gain -2 dB Q 1.4\n", f);
    fclose(f);
    CHECK(tap(A_SET, SET_EQ_LOAD << 8) && pick("My buds ParametricEQ"), "offers the file");
    CHECK(cfg.nband == 2 && cfg.band[0].gain == 45 && cfg.band[0].kind == EQ_LOW, "loaded");
}

/* Stands in for the player: says OK to everything. */
static void *player(void *arg)
{
    (void)arg;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
    unlink(SOCK_PATH);
    if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) { perror(SOCK_PATH); exit(1); }
    for (;;) {
        int c = accept(s, NULL, NULL);
        char b;
        while (c >= 0 && read(c, &b, 1) == 1) if (b == '\n' && write(c, "OK\n", 3) != 3) break;
        close(c);
    }
}

/* Each text size: every page's buttons are on the screen, and a finger on one
 * lands on it. */
static void sizes(void)
{
    static const struct { int v, id, tab; } pages[] = {
        { V_LIBRARY, 0, TAB_ALBUMS }, { V_LIBRARY, 0, TAB_SONGS }, { V_LIBRARY, 0, TAB_RADIO }, { V_ALBUM, 0, 0 }, { V_ARTIST, 0, 0 },
        { V_NOW, 0, 0 }, { V_SETTINGS, PG_ROOT, 0 }, { V_SETTINGS, PG_DISPLAY, 0 }, { V_SETTINGS, PG_SOUND, 0 }, { V_EQ, 0, 0 },
        { V_KEYBOARD, KB_PLAYLIST, 0 }, { V_EMPTY, 0, 0 }, { V_PANEL, 0, 0 } };
    int pw = W, ph = H;
    for (int bar = 0; bar < 2; bar++)
        for (int z = 0; z < TEXT_SIZES; z++) {
            cfg.text_size = z;
            cfg.status_bar = bar;
            apply_display();
            for (size_t p = 0; p < sizeof pages / sizeof *pages; p++) {
                depth_ = 0;
                if (pages[p].v != V_LIBRARY) push(V_LIBRARY, 0);
                push(pages[p].v, pages[p].id);
                tab_ = pages[p].tab;
                render();
                CHECK(nhits > 0, "page %zu has no buttons", p);
                for (int i = 0; i < nhits; i++) {
                    Rect r = on_screen(hits[i].r);
                    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
                    CHECK(cx > 0 && cx < pw && cy > 0 && cy < ph, "size %d bar %d page %zu: button %d at %d,%d", z, bar, p, hits[i].act, cx, cy);
                    int x = (int)gfx_unpx(cx), y = (int)gfx_unpx(cy) - (sb_on() ? SB_H : 0);
                    CHECK(x >= hits[i].r.x && x <= hits[i].r.x + hits[i].r.w && y >= hits[i].r.y && y <= hits[i].r.y + hits[i].r.h,
                          "size %d bar %d page %zu: a tap misses button %d", z, bar, p, hits[i].act);
                }
            }
        }
    cfg.text_size = cfg.status_bar = 0;
    apply_display();
    /* chosen from the settings page */
    depth_ = 0;
    push(V_LIBRARY, 0);
    push(V_SETTINGS, PG_DISPLAY);
    CHECK(tap(A_SET, SET_TEXT << 8) && pick("Larger") && cfg.text_size == 2 && W < pw, "Text size: %d", cfg.text_size);
    settings_load();
    CHECK(cfg.text_size == 2, "kept: %d", cfg.text_size);
    cfg.text_size = 0;
    apply_display();
}

static void backups(void)
{
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT);
    open_settings_page(PG_BACKUP);
    CHECK(!nbackups_, "none yet");
    cfg.crossfade = 7;
    settings_save();
    CHECK(tap(A_SET, SET_BACKUP << 8) && nbackups_ == 1 && strstr(toast_, "Backed up"), "backed up: %s", toast_);
    cfg.crossfade = 2;
    settings_save();
    CHECK(tap(A_SET, SET_RESTORE << 8) && !quit_ && cfg.crossfade == 2, "asks first");
    CHECK(tap(A_SET, SET_RESTORE << 8) && quit_ && restart_, "then starts over: %s", toast_);
    settings_load();
    CHECK(cfg.crossfade == 7, "with the old settings: %d", cfg.crossfade);
    quit_ = restart_ = 0;
    backups_reload();
    CHECK(nbackups_ == 2, "and one from before: %d", nbackups_);
    depth_ = 1;
}

static void updates(void)
{
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT);
    open_settings_page(PG_ABOUT);
    show(P_NAV);
    CHECK(!tap(A_SET, SET_UPDATE << 8), "no update, no row");
    const char *z[] = { "Sleeve-0.0.9.zip", "Sleeve-98.2.0.zip", "Sleeve-99.0.1 (1).zip", "Sleeve-x.zip", "Sleeve-99.5.txt" };
    for (int i = 0; i < 5; i++) { char p[500]; snprintf(p, sizeof p, "%s/%s", DRIVE, z[i]); FILE *f = fopen(p, "w"); fclose(f); }
    update_greet();
    CHECK(strstr(toast_, "99.0.1"), "said so: %s", toast_);
    show(P_NAV);
    CHECK(tap(A_SET, SET_UPDATE << 8) && quit_ && exit_code_ == UPDATE_CODE, "leaves to install it: %s", toast_);
    char *d;
    CHECK(!read_file(UPDATE_FILE, &d, NULL) && strstr(d, "Sleeve-99.0.1 (1).zip"), "names the zip");
    quit_ = exit_code_ = 0;
    FILE *f = fopen(UPDATE_FAILED_FILE, "w"); fputs("The zip is damaged.\n", f); fclose(f);
    update_greet();
    CHECK(!strcmp(toast_, "The zip is damaged.") && access(UPDATE_FAILED_FILE, F_OK), "says what went wrong, once: %s", toast_);
    depth_ = 1;
}

static void from(const char *kind, const char *name)
{
    snprintf(ctx_kind, sizeof ctx_kind, "%s", kind);
    snprintf(ctx_name, sizeof ctx_name, "%s", name);
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0);
}
static void playing_from(void)
{
    Status was = S;
    S.ok = 1; S.st = ST_PLAYING; S.fetch = -1; S.dur = 5;
    snprintf(S.path, sizeof S.path, BAND "02 Middle.flac");
    int t = song(S.path), alb = lib->tracks[t].alb;
    const char *title = lib->albums[alb].title;
    from("ALBUM", title);
    CHECK(tap(A_PLAYING_FROM, 0) && TOP.v == V_ALBUM && TOP.id == alb && depth_ == 2, "the album, in place of Now Playing: %d at %d", TOP.v, depth_);
    push(V_NOW, 0); tap(A_PLAYING_FROM, 0);
    CHECK(TOP.v == V_ALBUM && depth_ == 2, "pages don't pile up: %d", depth_);
    char words[80];
    snprintf(words, sizeof words, "%s", track_title(&lib->tracks[t]));
    char quoted[100];
    snprintf(quoted, sizeof quoted, "\xe2\x80\x9c%s\xe2\x80\x9d", words);
    from("SEARCH", quoted);
    CHECK(tap(A_PLAYING_FROM, 0) && TOP.v == V_SEARCH && !strcmp(srch_text, words) && !srch_kb && nsrch_songs_ > 0,
          "the search: %s, %d songs", srch_text, nsrch_songs_);
    CHECK(tap(A_BACK, 0) && TOP.v == V_LIBRARY, "and back");
    from("FOLDER", "Some Band");
    CHECK(tap(A_PLAYING_FROM, 0) && TOP.v == V_FOLDER && !strcmp(folders_[TOP.id].name, "Some Band"), "a folder around the song's");
    from("SONGS", "All songs");
    CHECK(tap(A_PLAYING_FROM, 0) && TOP.v == V_LIBRARY && tab_ == TAB_SONGS && depth_ == 1, "all songs");
    from("ALBUM", title);
    CHECK(tap(A_NOW_MENU, 0) && sheet_.kind == SH_ITEM && TOP.v == V_NOW, "the dots open a menu");
    for (int i = 0; i < sheet_.n; i++) CHECK(strcmp(sheet_.items[i].label, "Play next"), "it is playing already");
    CHECK(pick("Go to artist") && TOP.v == V_ARTIST, "Go to artist");
    from("ALBUM", title);
    CHECK(tap(A_NOW_MENU, 0) && pick("Go to album") && TOP.v == V_ALBUM && TOP.id == alb, "Go to album");
    /* a settings file from before lyrics had a switch of their own */
    cfg.lookup = 1; cfg.lookup_lyrics = 0;
    CHECK(!settings_save(), "saved"); settings_load();
    CHECK(cfg.lookup && !cfg.lookup_lyrics, "two switches: %d %d", cfg.lookup, cfg.lookup_lyrics);
    char *d, *l;
    read_file(DATA_DIR "/settings.conf", &d, NULL);
    if ((l = strstr(d, "lookup_lyrics="))) memcpy(l, "x", 1);
    FILE *f = fopen(DATA_DIR "/settings.conf", "w"); fputs(d, f); fclose(f); free(d);
    settings_load();
    CHECK(cfg.lookup && cfg.lookup_lyrics, "the old switch meant both");
    cfg.lookup = cfg.lookup_lyrics = 0; settings_save();
    S = was;
    depth_ = 0; push(V_LIBRARY, 0);
}

int main(void)
{
    pthread_t th;
    pthread_create(&th, NULL, player, NULL);
    usleep(50000);
    if (screen_open() || fonts_load(getenv("SLEEVE_FONTS"))) return 1;
    mkdir_p(DATA_DIR);
    settings_load();
    apply_display();
    lib = library_load(NULL, NULL);
    folders_build();
    push(V_LIBRARY, 0);
    int before = fails;
    tags();
    printf("%s  tag editor\n", fails > before ? "FAIL" : "ok  ");
    before = fails;
    playing_from();
    printf("%s  playing from and the song menu\n", fails > before ? "FAIL" : "ok  ");
    before = fails;
    equalizer();
    printf("%s  equalizer\n", fails > before ? "FAIL" : "ok  ");
    before = fails;
    sizes();
    printf("%s  text sizes\n", fails > before ? "FAIL" : "ok  ");
    before = fails;
    backups();
    printf("%s  backup page\n", fails > before ? "FAIL" : "ok  ");
    before = fails;
    updates();
    printf("%s  update from a zip\n", fails > before ? "FAIL" : "ok  ");
    printf("%d failed\n", fails);
    return fails != 0;
}
