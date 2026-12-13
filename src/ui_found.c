/* Covers and lyrics looked up on the internet: asking for them, and showing
 * them when they arrive. Included by ui.c; lookup.c does the looking. */

static int found_batch_, found_got_;   /* "Find missing covers": how many were asked for and found */

static int is_found_cover(const Album *al)
{
    return al->art_path && !strncmp(al->art_path, FOUND_DIR "/", strlen(FOUND_DIR) + 1);
}

/* Worth asking about: music of your own, with names to ask by. */
static int cover_wanted(const Album *al)
{
    return !al->remote && !al->art_path && al->ntracks && al->title[0] && strcmp(al->artist, "Unknown artist") &&
           strcmp(al->title, "Unknown album");
}

static int net_ready(void)
{
    if (net_up()) return 1;
    toast(net_wanted() ? "Wi-Fi isn't connected" : "Wi-Fi is off");
    return 0;
}

static void find_cover_now(int a)
{
    const Album *al = &lib->albums[a];
    if (!net_ready()) return;
    lookup_cover(al->key, al->artist, al->title, 1);
    toast("Looking for a cover\xe2\x80\xa6");
}

static void find_lyrics_now(int ti)
{
    const Track *t = &lib->tracks[ti];
    if (!net_ready()) return;
    lookup_lyrics(t->path, track_artist(t), track_title(t), lib->albums[t->alb].title, t->dur, 1);
    toast("Looking for lyrics\xe2\x80\xa6");
}

static void find_all_covers(void)
{
    if (found_batch_) { toast("Still looking: %d to go", lookup_waiting()); return; }
    if (!net_ready()) return;
    found_batch_ = found_got_ = 0;
    char p[300];
    for (int a = 0; a < lib->nalbums; a++)
        if (cover_wanted(&lib->albums[a]) && (lookup_cover_path(lib->albums[a].key, p, sizeof p), !lookup_missed(p))) {
            lookup_cover(lib->albums[a].key, lib->albums[a].artist, lib->albums[a].title, 0);
            found_batch_++;
        }
    if (found_batch_) toast("Looking for %d cover%s", found_batch_, found_batch_ == 1 ? "" : "s");
    else toast("No more covers to look for");
}

/* The album's picture changed: draw it afresh everywhere. */
static void cover_changed(uint32_t key, const char *path)
{
    for (int a = 0; a < lib->nalbums; a++) {
        Album *al = &lib->albums[a];
        if (al->key != key) continue;
        if (path && al->art_path) continue;
        free(al->art_path);
        al->art_path = path ? xstrdup(path) : NULL;
    }
    art_forget(key);
}

static void remove_found_cover(int a)
{
    char p[300], none[320];
    uint32_t key = lib->albums[a].key;
    lookup_cover_path(key, p, sizeof p);
    unlink(p);
    snprintf(none, sizeof none, "%s.none", p);   /* it was the wrong one: don't fetch it again unasked */
    FILE *f = fopen(none, "w");
    if (f) fclose(f);
    cover_changed(key, NULL);
    toast("Cover removed");
}

static int has_found_lyrics(const char *path)
{
    char p[300];
    lookup_lyrics_path(path, p, sizeof p);
    return !access(p, F_OK);
}

static void remove_found_lyrics(const char *path)
{
    char p[300], none[320];
    lookup_lyrics_path(path, p, sizeof p);
    unlink(p);
    snprintf(none, sizeof none, "%s.none", p);
    FILE *f = fopen(none, "w");
    if (f) fclose(f);
    lyr_.path[0] = 0;
    toast("Lyrics removed");
}

/* With the settings on: looks up what the playing song lacks, once a song.
 * Servers have covers of their own, but seldom lyrics. */
static void lookup_playing(void)
{
    if ((!cfg.lookup && !cfg.lookup_lyrics) || S.st != ST_PLAYING || !strcmp(looked_up_, S.path) || lookup_resting()) return;
    int ti = cur_track();
    if (ti < 0) return;
    const Track *t = &lib->tracks[ti];
    const Album *al = &lib->albums[t->alb];
    char p[300];
    if (S.pos < 10) return;   /* not while skipping through */
    if (!net_up()) return;
    snprintf(looked_up_, sizeof looked_up_, "%s", S.path);
    lookup_cover_path(al->key, p, sizeof p);
    if (cfg.lookup && !t->ralbum && cover_wanted(al) && !lookup_missed(p)) lookup_cover(al->key, al->artist, al->title, 0);
    lookup_lyrics_path(t->path, p, sizeof p);
    if (cfg.lookup_lyrics && !is_book(t) && t->title[0] && strcmp(track_artist(t), "Unknown artist") && !lyr_load(t->path) && !lookup_missed(p))
        lookup_lyrics(t->path, track_artist(t), track_title(t), al->title, t->dur, 0);
}

/* Takes in what has been found; 1 when the screen should be drawn again. */
static int lookup_poll(void)
{
    LookDone d;
    int redraw = 0;
    lookup_playing();
    while (lookup_next(&d)) {
        const char *what = d.kind == LOOK_COVER ? "cover" : "lyrics";
        if (d.result == LOOK_FOUND) {
            if (d.kind == LOOK_COVER) {
                char p[300];
                lookup_cover_path(d.key, p, sizeof p);
                cover_changed(d.key, p);
                found_got_++;
            } else if (!strcmp(d.path, lyr_.path)) lyr_.path[0] = 0;
            redraw = 1;
        }
        if (d.asked) {
            if (d.result == LOOK_FOUND) toast(d.kind == LOOK_COVER ? "Found a cover for %s" : "Found lyrics for %s", d.name);
            else if (d.result == LOOK_NONE) toast("No %s found for %.80s", what, d.name);
            else toast("%.160s", d.err[0] ? d.err : "The search didn't answer");
            redraw = 1;
        } else if (d.result == LOOK_FAILED && found_batch_) {
            toast("Stopped after %d cover%s: %.120s", found_got_, found_got_ == 1 ? "" : "s", d.err);
            found_batch_ = 0;
            redraw = 1;
        }
    }
    if (found_batch_ && !lookup_waiting()) {
        toast("Found %d of %d covers", found_got_, found_batch_);
        found_batch_ = 0;
        redraw = 1;
    }
    return redraw;
}
