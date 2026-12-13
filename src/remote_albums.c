/* Browsing a server's albums and downloading them into the music folder.
 * Included by remote.c. */
/* ===================================================================== */
/* Albums and tracks                                                       */
/* ===================================================================== */

/* What Sleeve plays as it comes (Plex: original files only, else unplayable);
 * Jellyfin/Emby/Subsonic fetch anything else as MP3. */
static int playable(const char *container, const char *codec, char *ext)
{
    char c[64];
    snprintf(c, sizeof c, "%s", container);
    for (char *p = c; *p; p++) *p = (char)(*p | 32);
    if (!strcmp(c, "mp3") || !strcmp(c, "flac") || !strcmp(c, "wav") || !strcmp(c, "opus") || !strcmp(c, "aac")) {
        strcpy(ext, c);
        return 1;
    }
    if (!strcmp(c, "ogg") || !strcmp(c, "oga")) {
        strcpy(ext, !strcasecmp(codec, "opus") ? "opus" : "ogg");
        return !codec[0] || !strcasecmp(codec, "vorbis") || !strcasecmp(codec, "opus");
    }
    if (strstr(c, "m4a") || strstr(c, "mp4") || strstr(c, "m4b") || strstr(c, "mov")) {
        strcpy(ext, strstr(c, "m4b") ? "m4b" : "m4a");
        return !codec[0] || !strcasecmp(codec, "aac");   /* ALAC needs converting */
    }
    return 0;
}

/* Where a song comes from, and whether Sleeve plays it as is. */
static void jf_source(const Server *s, const cJSON *it, RTrack *t)
{
    const cJSON *ms = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "MediaSources"), 0);
    const char *codec = "";
    const cJSON *st;
    cJSON_ArrayForEach(st, cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams"))
        if (!strcmp(jstr(st, "Type"), "Audio")) { codec = jstr(st, "Codec"); break; }
    const char *cont = *jstr(ms, "Container") ? jstr(ms, "Container") : jstr(it, "Container");
    t->playable = 1;
    double kbps = jnum(ms, "Bitrate") / 1000;
    if (playable(cont, codec, t->ext) && !(s->rate && (!kbps || kbps > s->rate * 1.1)))
        snprintf(t->src, sizeof t->src, "%s/Audio/%s/stream?static=true", s->url, t->id);
    else {
        t->transcode = 1;
        strcpy(t->ext, "mp3");
        snprintf(t->src, sizeof t->src, "%s/Audio/%s/stream.mp3?AudioCodec=mp3&AudioBitRate=%d", s->url, t->id,
                 (s->rate ? s->rate : 256) * 1000);
    }
}

static void sub_source(const Server *s, const cJSON *it, RTrack *t)
{
    t->playable = 1;
    /* lossless in an .m4a is ALAC; ask for MP3 then */
    const char *suffix = jstr(it, "suffix");
    int alac = !strcasecmp(suffix, "m4a") && jnum(it, "bitRate") > 500;
    char u[1600];
    double kbps = jnum(it, "bitRate");
    int big = s->type == SRV_SUBSONIC && s->rate && (!kbps || kbps > s->rate * 1.1);
    if (!alac && !big && playable(suffix, "", t->ext)) sub_url(s, u, sizeof u, "stream", "id=%s&format=raw", esc(t->id));
    else {
        t->transcode = 1;
        strcpy(t->ext, "mp3");
        sub_url(s, u, sizeof u, "stream", "id=%s&format=mp3&maxBitRate=%d", esc(t->id), s->rate ? s->rate : 256);
    }
    COPY(t->src, u);
}

static void plex_source(const Server *s, const cJSON *it, RTrack *t)
{
    const cJSON *m = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Media"), 0);
    const cJSON *p = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(m, "Part"), 0);
    const char *cont = *jstr(p, "container") ? jstr(p, "container") : jstr(m, "container");
    t->playable = playable(cont, jstr(m, "audioCodec"), t->ext);   /* Plex: original files only */
    snprintf(t->src, sizeof t->src, "%s%s?download=1", s->url, jstr(p, "key"));
}

/* One song's source, asked for when it is about to play. */
static int track_source(const Server *s, const char *id, RTrack *t, char *err, int cap)
{
    char url[1200];
    Hdr H;
    memset(t, 0, sizeof *t);
    COPY(t->id, id);
    cJSON *j;
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        snprintf(url, sizeof url, "%s/Users/%s/Items/%s?Fields=MediaSources", s->url, s->uid, id);
        if (!(j = get_json(url, headers_for(s, &H), NULL, err, cap))) return -1;
        jf_source(s, j, t);
    } else if (IS_SUB(s)) {
        if (!(j = sub_get(s, "getSong", err, cap, "id=%s", esc(id)))) return -1;
        sub_source(s, jget(j, "subsonic-response.song"), t);
    } else {
        snprintf(url, sizeof url, "%s/library/metadata/%s", s->url, id);
        if (!(j = get_json(url, headers_for(s, &H), NULL, err, cap))) return -1;
        const cJSON *it = cJSON_GetArrayItem(jget(j, "MediaContainer.Metadata"), 0);
        if (!it) { cJSON_Delete(j); snprintf(err, (size_t)cap, "The server no longer has this song"); return -1; }
        plex_source(s, it, t);
    }
    cJSON_Delete(j);
    if (!t->playable) { snprintf(err, (size_t)cap, "Sleeve can't play this song's format"); return -1; }
    return 0;
}

int remote_albums(const Server *s, const char *query, int offset, int count, RAlbum *out, int *n, int *total,
                  char *err, int cap)
{
    char url[2000];
    Hdr H;
    *n = *total = 0;
    int searching = query && query[0];
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        char q[700] = "";
        if (searching) snprintf(q, sizeof q, "&SearchTerm=%s", esc(query));
        snprintf(url, sizeof url, "%s/Users/%s/Items?IncludeItemTypes=MusicAlbum&Recursive=true&SortBy=SortName"
                 "&SortOrder=Ascending&StartIndex=%d&Limit=%d&Fields=ChildCount,ProductionYear%s",
                 s->url, s->uid, offset, count, q);
        cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
        if (!j) return -1;
        *total = (int)jnum(j, "TotalRecordCount");
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
            if (*n >= count) break;
            RAlbum *a = &out[(*n)++];
            memset(a, 0, sizeof *a);
            COPY(a->id, jstr(it, "Id"));
            COPY(a->title, jstr(it, "Name"));
            const char *ar = jstr(it, "AlbumArtist");
            if (!ar[0]) { const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0); if (cJSON_IsString(aa)) ar = aa->valuestring; }
            COPY(a->artist, ar);
            a->year = (int)jnum(it, "ProductionYear");
            a->ntracks = (int)jnum(it, "ChildCount");
        }
        cJSON_Delete(j);
        return 0;
    }
    if (IS_SUB(s)) {
        cJSON *j = searching
                       ? sub_get(s, "search3", err, cap, "query=%s&artistCount=0&songCount=0&albumCount=%d&albumOffset=%d",
                                 esc(query), count, offset)
                       : sub_get(s, "getAlbumList2", err, cap, "type=alphabeticalByName&size=%d&offset=%d", count, offset);
        if (!j) return -1;
        const cJSON *list = jget(j, searching ? "subsonic-response.searchResult3.album" : "subsonic-response.albumList2.album");
        const cJSON *it;
        cJSON_ArrayForEach(it, list) {
            if (*n >= count) break;
            RAlbum *a = &out[(*n)++];
            memset(a, 0, sizeof *a);
            COPY(a->id, jstr(it, "id"));
            COPY(a->title, *jstr(it, "name") ? jstr(it, "name") : jstr(it, "title"));
            COPY(a->artist, jstr(it, "artist"));
            COPY(a->cover, jstr(it, "coverArt"));
            a->year = (int)jnum(it, "year");
            a->ntracks = (int)jnum(it, "songCount");
        }
        /* Subsonic gives no total: say there is more while pages come back full */
        *total = offset + *n + (*n == count ? 1 : 0);
        cJSON_Delete(j);
        return 0;
    }
    /* Plex */
    char q[700] = "";
    if (searching) snprintf(q, sizeof q, "&title=%s", esc(query));
    snprintf(url, sizeof url, "%s/library/sections/%s/all?type=9&sort=titleSort&X-Plex-Container-Start=%d"
             "&X-Plex-Container-Size=%d%s", s->url, s->uid, offset, count, q);
    cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
    if (!j) return -1;
    const cJSON *mc = jget(j, "MediaContainer");
    *total = (int)(jnum(mc, "totalSize") ? jnum(mc, "totalSize") : offset + jnum(mc, "size"));
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(mc, "Metadata")) {
        if (*n >= count) break;
        RAlbum *a = &out[(*n)++];
        memset(a, 0, sizeof *a);
        COPY(a->id, jstr(it, "ratingKey"));
        COPY(a->title, jstr(it, "title"));
        COPY(a->artist, jstr(it, "parentTitle"));
        COPY(a->cover, jstr(it, "thumb"));
        a->year = (int)jnum(it, "year");
        a->ntracks = (int)jnum(it, "leafCount");
    }
    cJSON_Delete(j);
    return 0;
}

int remote_tracks(const Server *s, const RAlbum *al, RTrack *out, int max, int *n, char *err, int cap)
{
    char url[1200];
    Hdr H;
    *n = 0;
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        snprintf(url, sizeof url, "%s/Users/%s/Items?ParentId=%s&IncludeItemTypes=Audio&Recursive=true"
                 "&SortBy=ParentIndexNumber,IndexNumber,SortName&Fields=MediaSources", s->url, s->uid, al->id);
        cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
        if (!j) return -1;
        const cJSON *it;
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
            if (*n >= max) break;
            RTrack *t = &out[(*n)++];
            memset(t, 0, sizeof *t);
            COPY(t->id, jstr(it, "Id"));
            COPY(t->title, jstr(it, "Name"));
            const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0);
            COPY(t->artist, cJSON_IsString(aa) ? aa->valuestring : jstr(it, "AlbumArtist"));
            t->track = (int)jnum(it, "IndexNumber");
            t->disc = (int)jnum(it, "ParentIndexNumber");
            t->dur = jnum(it, "RunTimeTicks") / 1e7;
            jf_source(s, it, t);
        }
        cJSON_Delete(j);
        return 0;
    }
    if (IS_SUB(s)) {
        cJSON *j = sub_get(s, "getAlbum", err, cap, "id=%s", esc(al->id));
        if (!j) return -1;
        const cJSON *it;
        cJSON_ArrayForEach(it, jget(j, "subsonic-response.album.song")) {
            if (*n >= max) break;
            RTrack *t = &out[(*n)++];
            memset(t, 0, sizeof *t);
            COPY(t->id, jstr(it, "id"));
            COPY(t->title, jstr(it, "title"));
            COPY(t->artist, jstr(it, "artist"));
            t->track = (int)jnum(it, "track");
            t->disc = (int)jnum(it, "discNumber");
            t->dur = jnum(it, "duration");
            sub_source(s, it, t);
        }
        cJSON_Delete(j);
        return 0;
    }
    snprintf(url, sizeof url, "%s/library/metadata/%s/children", s->url, al->id);
    cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
    if (!j) return -1;
    const cJSON *it;
    cJSON_ArrayForEach(it, jget(j, "MediaContainer.Metadata")) {
        if (*n >= max) break;
        RTrack *t = &out[(*n)++];
        memset(t, 0, sizeof *t);
        COPY(t->id, jstr(it, "ratingKey"));
        COPY(t->title, jstr(it, "title"));
        COPY(t->artist, *jstr(it, "originalTitle") ? jstr(it, "originalTitle") : jstr(it, "grandparentTitle"));
        t->track = (int)jnum(it, "index");
        t->disc = (int)jnum(it, "parentIndex");
        t->dur = jnum(it, "duration") / 1000;
        plex_source(s, it, t);
    }
    cJSON_Delete(j);
    return 0;
}

/* ===================================================================== */
/* Where downloads go                                                      */
/* ===================================================================== */

/* Names that work on any file system, FAT included. */
static void clean_name(char *out, size_t cap, const char *in, const char *fallback)
{
    size_t n = 0;
    for (const char *p = in; *p && n + 1 < cap; p++) {
        unsigned char c = (unsigned char)*p;
        out[n++] = c < 32 || strchr("<>:\"/\\|?*", c) ? '_' : (char)c;
    }
    out[n] = 0;
    while (n && (out[n - 1] == ' ' || out[n - 1] == '.')) out[--n] = 0;
    char *s = out;
    while (*s == ' ' || *s == '.') s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    if (strlen(out) > 100) out[100] = 0;   /* keep paths short; cut at a UTF-8 boundary */
    for (n = strlen(out); n && ((unsigned char)out[n - 1] & 0xc0) == 0x80; ) out[--n] = 0;
    if (n && ((unsigned char)out[n - 1] & 0xc0) == 0xc0) out[--n] = 0;
    if (!out[0]) snprintf(out, cap, "%s", fallback);
}

void remote_album_dir(const Server *s, const RAlbum *al, char *out, int cap)
{
    char sv[120], ar[120], ti[120];
    clean_name(sv, sizeof sv, s->dir[0] ? s->dir : s->name, "Server");
    clean_name(ar, sizeof ar, al->artist, "Unknown artist");
    clean_name(ti, sizeof ti, al->title, "Unknown album");
    snprintf(out, (size_t)cap, "%s/%s/%s/%s", MUSIC_DIR, sv, ar, ti);
}

/* A marker in the folder notes how many songs arrived out of how many. */
int remote_album_state(const Server *s, const RAlbum *al)
{
    char dir[900], mk[960];
    remote_album_dir(s, al, dir, sizeof dir);
    snprintf(mk, sizeof mk, "%s/.sleeve-download", dir);
    FILE *f = fopen(mk, "r");
    if (!f) return 0;
    int got = 0, want = 1;
    if (fscanf(f, "%d %d", &got, &want) != 2) got = 0;
    fclose(f);
    return got >= want ? 2 : 1;
}

/* ===================================================================== */
/* Browse worker                                                           */
/* ===================================================================== */

static pthread_mutex_t bmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bcv = PTHREAD_COND_INITIALIZER;
static void submit(int kind, const Server *s);
static Browse B;
static struct { int kind, seq; Server srv; char pass[160], query[200]; int offset, count; RAlbum al; } req_;
static int req_seq_, started_;
static volatile int bcancel_;

static void *browse_thread(void *arg)
{
    (void)arg;
    int done_seq = 0;
    for (;;) {
        pthread_mutex_lock(&bmu);
        while (req_seq_ == done_seq) pthread_cond_wait(&bcv, &bmu);
        typeof(req_) r = req_;
        done_seq = req_seq_;
        bcancel_ = 0;
        pthread_mutex_unlock(&bmu);

        char err[200] = "";
        int ok = 0;
        Server srv = r.srv;
        RAlbum *albums = NULL;
        RTrack *tracks = NULL;
        int n = 0, total = 0;
        char pin[16] = "";
        int kind = r.kind;   /* a search for a helper may turn into a wait for its link */
        if (r.kind == RQ_LOGIN) ok = remote_login(&srv, r.pass, err, sizeof err) == 0;
        else if (r.kind == RQ_CHECK) ok = remote_check(&srv, err, sizeof err) == 0;
        else if (r.kind == RQ_LIBS) {
            RLib l[MAX_LIBS];
            int nl = remote_libs(&srv, l, MAX_LIBS, err, sizeof err);
            ok = nl > 0;
            if (!nl) snprintf(err, sizeof err, "No music libraries there");
            pthread_mutex_lock(&bmu);
            if (ok && req_seq_ == done_seq) { memcpy(B.libs, l, sizeof l); B.nlibs = nl; }
            pthread_mutex_unlock(&bmu);
        } else if (r.kind == RQ_OPTS) {
            HelperOpts o;
            ok = helper_opts(&srv, r.query[0] ? r.query : NULL, r.offset, &o, err, sizeof err) == 0;
            pthread_mutex_lock(&bmu);
            if (ok && req_seq_ == done_seq) { B.opts = o; remote_server_key(&srv, B.okey); }
            pthread_mutex_unlock(&bmu);
        } else if (r.kind == RQ_ALBUMS) {
            albums = calloc((size_t)r.count, sizeof *albums);
            ok = remote_albums(&srv, r.query, r.offset, r.count, albums, &n, &total, err, sizeof err) == 0;
        } else if (r.kind == RQ_TRACKS) {
            tracks = calloc(300, sizeof *tracks);
            ok = remote_tracks(&srv, &r.al, tracks, 300, &n, err, sizeof err) == 0;
        } else if (r.kind == RQ_DISCOVER) {
            HelperFound f[MAX_FOUND];
            int nf = remote_helper_discover(f, MAX_FOUND, 2500);
            pthread_mutex_lock(&bmu);
            if (req_seq_ == done_seq) { memcpy(B.found, f, sizeof f); B.nfound = nf; }
            pthread_mutex_unlock(&bmu);
            ok = 1;
        } else if (r.kind == RQ_PAIR) {
            ok = (!strcmp(r.query, "local") ? local_helper_pair(&srv, err, sizeof err)
                                            : remote_helper_pair(r.query, r.pass, &srv, err, sizeof err)) == 0;
        } else if (r.kind == RQ_FIND) {
            HelperFound f;
            LinkCode lc;
            ok = remote_helper_find(r.query, &f, err, sizeof err) == 0;
            if (ok && f.link) ok = remote_helper_link_start(&f, &lc, err, sizeof err) == 0;
            if (ok) {
                pthread_mutex_lock(&bmu);
                if (req_seq_ == done_seq) {
                    B.at = f;
                    if (f.link) { B.link = lc; B.kind = kind = RQ_LINK; B.gen++; }
                }
                pthread_mutex_unlock(&bmu);
            }
            if (ok && f.link) {   /* until somebody says yes in a browser */
                ok = 0;
                for (double end = now_ms() + lc.expires * 1000.0; now_ms() < end && !bcancel_ && req_seq_ == done_seq; ) {
                    nap(lc.interval * 1000, &bcancel_);
                    if (bcancel_) break;
                    err[0] = 0;
                    int c = remote_helper_link_poll(&f, &lc, &srv, err, sizeof err);
                    if (c == 1) { ok = 1; break; }
                    if (c < 0) break;
                }
                if (!ok && !err[0]) snprintf(err, sizeof err, "The code expired");
            }
        } else if (r.kind == RQ_PLEX_PIN) {
            long long id = 0;
            ok = remote_plex_pin(pin, sizeof pin, &id, err, sizeof err) == 0;
            if (ok) {
                pthread_mutex_lock(&bmu);
                if (req_seq_ == done_seq) { COPY(B.pin, pin); B.kind = RQ_PLEX_WAIT; B.gen++; }
                pthread_mutex_unlock(&bmu);
                /* wait for the code to be typed, up to 10 minutes */
                ok = 0;
                for (int i = 0; i < 300 && !bcancel_ && req_seq_ == done_seq; i++) {
                    sleep(2);
                    err[0] = 0;
                    int c = remote_plex_claim(id, &srv, err, sizeof err);
                    if (c == 1) { ok = 1; break; }
                    if (c < 0 && err[0] && !strstr(err, "answer")) break;
                }
                if (!ok && !err[0]) snprintf(err, sizeof err, "The code expired");
            }
        }
        pthread_mutex_lock(&bmu);
        if (req_seq_ == done_seq) {   /* nobody asked for something newer */
            if (r.kind == RQ_ALBUMS) {
                free(B.albums);
                B.albums = albums; B.nalbums = ok ? n : 0; B.total = total; B.offset = r.offset;
                snprintf(B.akey, sizeof B.akey, "%s|%s|%d", srv.url, r.query, r.offset);
                albums = NULL;
            } else if (r.kind == RQ_TRACKS) {
                free(B.tracks);
                B.tracks = tracks; B.ntracks = ok ? n : 0;
                snprintf(B.tkey, sizeof B.tkey, "%s|%s", srv.url, r.al.id);
                tracks = NULL;
            }
            B.srv = srv;
            B.ok = ok;
            B.busy = 0;
            COPY(B.err, ok ? "" : err);
            B.gen++;
        }
        pthread_mutex_unlock(&bmu);
        free(albums);
        free(tracks);
    }
    return NULL;
}

void browse_find(const char *address)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, address);
    pthread_mutex_unlock(&bmu);
    submit(RQ_FIND, NULL);
}

static void submit(int kind, const Server *s)
{
    pthread_mutex_lock(&bmu);
    if (!started_) {
        pthread_t t;
        pthread_create(&t, NULL, browse_thread, NULL);
        pthread_detach(t);
        started_ = 1;
    }
    req_.kind = kind;
    if (s) req_.srv = *s;
    req_seq_++;
    bcancel_ = 1;
    B.kind = kind;
    B.busy = 1;
    B.ok = 0;
    B.err[0] = 0;
    B.pin[0] = 0;
    pthread_cond_signal(&bcv);
    pthread_mutex_unlock(&bmu);
}

void browse_login(const Server *s, const char *password)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.pass, password);
    pthread_mutex_unlock(&bmu);
    submit(RQ_LOGIN, s);
}
void browse_albums(const Server *s, const char *query, int offset, int count)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, query ? query : "");
    req_.offset = offset;
    req_.count = count;
    pthread_mutex_unlock(&bmu);
    submit(RQ_ALBUMS, s);
}
void browse_tracks(const Server *s, const RAlbum *al)
{
    pthread_mutex_lock(&bmu);
    req_.al = *al;
    pthread_mutex_unlock(&bmu);
    submit(RQ_TRACKS, s);
}
void browse_check(const Server *s) { submit(RQ_CHECK, s); }
void browse_libs(const Server *s) { submit(RQ_LIBS, s); }
void browse_opts(const Server *s, const char *key, int value)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, key ? key : "");
    req_.offset = value;
    pthread_mutex_unlock(&bmu);
    submit(RQ_OPTS, s);
}
void browse_plex(void) { submit(RQ_PLEX_PIN, NULL); }
void browse_discover(void) { submit(RQ_DISCOVER, NULL); }
void browse_pair(const char *url, const char *code)
{
    pthread_mutex_lock(&bmu);
    COPY(req_.query, url);
    COPY(req_.pass, code);
    pthread_mutex_unlock(&bmu);
    submit(RQ_PAIR, NULL);
}
void browse_cancel(void)
{
    pthread_mutex_lock(&bmu);
    if (B.busy) { req_seq_++; bcancel_ = 1; B.busy = 0; B.kind = RQ_NONE; B.gen++; }
    pthread_mutex_unlock(&bmu);
}
void browse_lock(Browse **b) { pthread_mutex_lock(&bmu); *b = &B; }
void browse_unlock(void) { pthread_mutex_unlock(&bmu); }

/* ===================================================================== */
/* Download worker                                                         */
/* ===================================================================== */

typedef struct Job { Server srv; RAlbum al; char pid[80]; struct Job *next; } Job;   /* pid: a playlist */
static pthread_mutex_t dmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t dcv = PTHREAD_COND_INITIALIZER;
static Job *queue_;
static DownloadStatus D;
static volatile int dstop_;
static int dstarted_;

static void dl_progress(long long got, long long total)
{
    pthread_mutex_lock(&dmu);
    D.bytes = got;
    D.total = total;
    pthread_mutex_unlock(&dmu);
}

static void dl_note(const char *text)
{
    pthread_mutex_lock(&dmu);
    COPY(D.note, text);
    pthread_mutex_unlock(&dmu);
}

static int fetch_to(const Server *s, const char *url, const char *path, char *err, int cap)
{
    Hdr H;
    GetOpt o = { .cancel = &dstop_, .progress = dl_progress, .note = dl_note, .wait_s = 120 };
    return get_file(url, headers_for(s, &H), path, &o, err, cap);
}

void remote_cover_path(const char *key, const char *album_id, char *out, int cap);
static void cover_for(const Server *s, const RAlbum *al, const char *dir)
{
    char url[1600], path[1000], err[200];
    snprintf(path, sizeof path, "%s/cover.jpg", dir);
    struct stat st;
    if (!stat(path, &st)) return;
    char key[12], cached[400], *buf;
    size_t len;
    remote_server_key(s, key);
    remote_cover_path(key, al->id, cached, sizeof cached);
    if (!read_file(cached, &buf, &len)) {   /* the catalogue's copy will do */
        FILE *f = fopen(path, "wb");
        if (f) { fwrite(buf, 1, len, f); fclose(f); }
        free(buf);
        return;
    }
    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY)
        snprintf(url, sizeof url, "%s/Items/%s/Images/Primary?maxWidth=800&format=Jpg", s->url, al->id);
    else if (IS_SUB(s)) {
        if (!al->cover[0]) return;
        sub_url(s, url, sizeof url, "getCoverArt", "id=%s&size=800", esc(al->cover));
    } else {
        if (!al->cover[0]) return;
        snprintf(url, sizeof url, "%s/photo/:/transcode?width=800&height=800&minSize=1&format=jpeg&url=%s", s->url,
                 esc(al->cover));
    }
    if (fetch_to(s, url, path, err, sizeof err)) logmsg("remote: no cover for %s: %s", al->title, err);
}

/* A helper downloads the song first (on the computer, or on this Kindle);
 * the status line says so. */
static int dl_prepare(Server *s, const char *id, char *err, int cap)
{
    char n[160];
    snprintf(n, sizeof n, "Waiting for %s", s->name);
    dl_note(n);
    int rc = helper_prepare(s, id, &dstop_, 0, err, cap, NULL);
    dl_note("");
    return rc;
}

static void run_playlist_job(Job *j);

static void run_job(Job *j)
{
    if (j->pid[0]) { run_playlist_job(j); return; }
    char err[200] = "", dir[900];
    RTrack *t = calloc(300, sizeof *t);
    int n = 0;
    if (remote_tracks(&j->srv, &j->al, t, 300, &n, err, sizeof err)) {
        pthread_mutex_lock(&dmu);
        COPY(D.err, err);
        D.failed++;
        pthread_mutex_unlock(&dmu);
        free(t);
        return;
    }
    remote_album_dir(&j->srv, &j->al, dir, sizeof dir);
    mkdir_p(dir);
    cover_for(&j->srv, &j->al, dir);
    int multi_disc = 0;
    for (int i = 0; i < n; i++) if (t[i].disc > 1) multi_disc = 1;
    int got = 0, skipped = 0;
    for (int i = 0; i < n && !dstop_; i++) {
        pthread_mutex_lock(&dmu);
        D.track = i + 1;
        D.ntracks = n;
        D.bytes = D.total = 0;
        pthread_mutex_unlock(&dmu);
        if (!t[i].playable) { skipped++; continue; }
        char name[140], file[1100];
        clean_name(name, sizeof name, t[i].title, "Track");
        if (multi_disc) snprintf(file, sizeof file, "%s/%d-%02d %s.%s", dir, MAX(1, t[i].disc), t[i].track, name, t[i].ext);
        else snprintf(file, sizeof file, "%s/%02d %s.%s", dir, t[i].track ? t[i].track : i + 1, name, t[i].ext);
        struct stat st;
        if (!stat(file, &st) && st.st_size > 0) { got++; continue; }   /* from an earlier try */
        if ((j->srv.type == SRV_HELPER && dl_prepare(&j->srv, t[i].id, err, sizeof err)) ||
            fetch_to(&j->srv, t[i].src, file, err, sizeof err)) {
            logmsg("remote: %s: %s", t[i].title, err);
            pthread_mutex_lock(&dmu);
            COPY(D.err, err);
            D.failed++;
            pthread_mutex_unlock(&dmu);
            if (dstop_) break;
            continue;
        }
        got++;
    }
    char mk[960];
    snprintf(mk, sizeof mk, "%s/.sleeve-download", dir);
    FILE *f = fopen(mk, "w");
    if (f) { fprintf(f, "%d %d\n%s\n", got, n - skipped, j->al.id); fclose(f); }
    pthread_mutex_lock(&dmu);
    D.skipped += skipped;
    if (got) D.finished++;
    pthread_mutex_unlock(&dmu);
    free(t);
}

/* A playlist's songs go where an album download would put them, each in its own album's folder. */
static void run_playlist_job(Job *j)
{
    char err[200] = "";
    cJSON *x = sub_get(&j->srv, "getPlaylist", err, sizeof err, "id=%s", esc(j->pid));
    if (!x) {
        pthread_mutex_lock(&dmu);
        COPY(D.err, err);
        D.failed++;
        pthread_mutex_unlock(&dmu);
        return;
    }
    const cJSON *list = jget(x, "subsonic-response.playlist.entry");
    int n = cJSON_GetArraySize(list), got = 0, i = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, list) {
        if (dstop_) break;
        i++;
        pthread_mutex_lock(&dmu);
        D.track = i;
        D.ntracks = n;
        D.bytes = D.total = 0;
        pthread_mutex_unlock(&dmu);
        RTrack t = { 0 };
        COPY(t.id, jstr(it, "id"));
        COPY(t.title, jstr(it, "title"));
        t.track = (int)jnum(it, "track");
        t.disc = (int)jnum(it, "discNumber");
        sub_source(&j->srv, it, &t);
        RAlbum al = { 0 };
        COPY(al.id, jstr(it, "albumId"));
        COPY(al.title, *jstr(it, "album") ? jstr(it, "album") : t.title);
        COPY(al.artist, *jstr(it, "displayAlbumArtist") ? jstr(it, "displayAlbumArtist") : jstr(it, "artist"));
        COPY(al.cover, jstr(it, "coverArt"));
        char dir[900], name[140], file[1100];
        remote_album_dir(&j->srv, &al, dir, sizeof dir);
        clean_name(name, sizeof name, t.title, "Track");
        if (t.disc > 1) snprintf(file, sizeof file, "%s/%d-%02d %s.%s", dir, t.disc, t.track, name, t.ext);
        else if (t.track) snprintf(file, sizeof file, "%s/%02d %s.%s", dir, t.track, name, t.ext);
        else snprintf(file, sizeof file, "%s/%s.%s", dir, name, t.ext);
        struct stat st;
        if (!stat(file, &st) && st.st_size > 0) { got++; continue; }
        mkdir_p(dir);
        cover_for(&j->srv, &al, dir);
        if ((j->srv.type == SRV_HELPER && dl_prepare(&j->srv, t.id, err, sizeof err)) ||
            fetch_to(&j->srv, t.src, file, err, sizeof err)) {
            logmsg("remote: %s: %s", t.title, err);
            pthread_mutex_lock(&dmu);
            COPY(D.err, err);
            D.failed++;
            pthread_mutex_unlock(&dmu);
            continue;
        }
        got++;
    }
    cJSON_Delete(x);
    pthread_mutex_lock(&dmu);
    if (got) D.finished++;
    pthread_mutex_unlock(&dmu);
}

static void *download_thread(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&dmu);
        while (!queue_) pthread_cond_wait(&dcv, &dmu);
        Job *j = queue_;
        COPY(D.album, j->al.title);
        D.track = 0;
        D.ntracks = j->al.ntracks;
        pthread_mutex_unlock(&dmu);
        dstop_ = 0;
        run_job(j);
        pthread_mutex_lock(&dmu);
        queue_ = j->next;
        D.queued--;
        if (!D.queued) D.album[0] = 0;
        pthread_mutex_unlock(&dmu);
        free(j);
    }
    return NULL;
}

static void enqueue(const Server *s, const RAlbum *al, const char *pid);
void download_album(const Server *s, const RAlbum *al) { enqueue(s, al, NULL); }

void download_playlist(const Server *s, const char *pid, const char *name)
{
    RAlbum al = { 0 };
    COPY(al.id, pid);
    COPY(al.title, name);
    enqueue(s, &al, pid);
}

static void enqueue(const Server *s, const RAlbum *al, const char *pid)
{
    pthread_mutex_lock(&dmu);
    if (!dstarted_) {
        pthread_t t;
        pthread_create(&t, NULL, download_thread, NULL);
        pthread_detach(t);
        dstarted_ = 1;
    }
    Job *j = calloc(1, sizeof *j);
    j->srv = *s;
    j->al = *al;
    if (pid) COPY(j->pid, pid);
    Job **p = &queue_;
    while (*p) p = &(*p)->next;
    *p = j;
    if (!D.queued) { D.skipped = D.failed = 0; D.err[0] = 0; }
    D.queued++;
    pthread_cond_signal(&dcv);
    pthread_mutex_unlock(&dmu);
}

int download_queued(const Server *s, const RAlbum *al)
{
    pthread_mutex_lock(&dmu);
    int q = 0;
    for (Job *j = queue_; j; j = j->next)
        if (!strcmp(j->al.id, al->id) && !strcmp(j->srv.url, s->url)) q = j == queue_ ? 2 : 1;
    pthread_mutex_unlock(&dmu);
    return q;
}

void download_status(DownloadStatus *out)
{
    pthread_mutex_lock(&dmu);
    *out = D;
    pthread_mutex_unlock(&dmu);
}

void download_stop(void)
{
    pthread_mutex_lock(&dmu);
    if (queue_) {   /* keep the album in progress; the thread drops it when the file aborts */
        Job *rest = queue_->next;
        queue_->next = NULL;
        while (rest) { Job *n = rest->next; free(rest); rest = n; D.queued--; }
    }
    dstop_ = 1;
    pthread_mutex_unlock(&dmu);
}
