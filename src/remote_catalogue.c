/* A server's songs, playlists and covers, kept in files. Included by remote.c. */
/* ===================================================================== */
/* The catalogue                                                           */
/* ===================================================================== */

void remote_server_key(const Server *s, char out[12])
{
    if (s->key[0]) { snprintf(out, 12, "%s", s->key); return; }
    char src[400];
    snprintf(src, sizeof src, "%s|%s|%d", s->url, s->user, s->type);
    snprintf(out, 12, "%08x", fnv1a(src));
}

int remote_server_for(const char *key, Server *out)
{
    Server sv[MAX_SERVERS];
    int n = servers_load(sv, MAX_SERVERS);
    for (int i = 0; i < n; i++) {
        char k[12];
        remote_server_key(&sv[i], k);
        if (!strcmp(k, key)) { *out = sv[i]; return 0; }
    }
    return -1;
}

int remote_parse_path(const char *path, char key[12], char *id, int idcap)
{
    if (strncmp(path, "srv:", 4)) return -1;
    const char *slash = strchr(path + 4, '/');
    if (!slash || slash - path - 4 >= 12) return -1;
    snprintf(key, 12, "%.*s", (int)(slash - path - 4), path + 4);
    snprintf(id, (size_t)idcap, "%s", slash + 1);
    return 0;
}

static void safe_id(char *out, size_t cap, const char *id)
{
    size_t n = 0;
    for (; *id && n + 1 < cap; id++) out[n++] = isalnum((unsigned char)*id) || *id == '-' || *id == '_' ? *id : '_';
    out[n] = 0;
}

void remote_cover_path(const char *key, const char *album_id, char *out, int cap)
{
    char a[100];
    safe_id(a, sizeof a, album_id);
    snprintf(out, (size_t)cap, "%s/covers/%s-%s.jpg", REMOTE_DIR, key, a);
}

static void tsv_field(FILE *f, const char *s, int last)
{
    for (; *s; s++) fputc(*s == '\t' || *s == '\n' || *s == '\r' ? ' ' : *s, f);
    fputc(last ? '\n' : '\t', f);
}

typedef struct { char id[80], cover[200]; } CoverJob;

/* A song's first genre: Jellyfin/Emby "Genres": ["Rock"], Subsonic "genre":
 * "Rock" (OpenSubsonic also "genres": [{"name"}]), Plex "Genre": [{"tag"}]. */
static const char *first_genre(const cJSON *it)
{
    const cJSON *g = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Genres"), 0);
    if (cJSON_IsString(g) && g->valuestring) return g->valuestring;
    if (*jstr(it, "genre")) return jstr(it, "genre");
    g = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "genres"), 0);
    if (*jstr(g, "name")) return jstr(g, "name");
    return jstr(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Genre"), 0), "tag");
}

/* Writes one catalogue line; notes the album's cover for later. */
static void cat_line(FILE *f, const char *id, const char *album_id, const char *cover, const char *title,
                     const char *artist, const char *album, const char *albumartist, int year, int track, int disc,
                     double dur, const char *genre, CoverJob **cv, int *ncv, int *ccv)
{
    tsv_field(f, id, 0);
    tsv_field(f, album_id, 0);
    tsv_field(f, cover, 0);
    tsv_field(f, title, 0);
    tsv_field(f, artist, 0);
    tsv_field(f, album, 0);
    tsv_field(f, albumartist, 0);
    fprintf(f, "%d\t%d\t%d\t%.2f\t", year, track, disc, dur);
    tsv_field(f, genre ? genre : "", 1);
    if (!album_id[0] || (*ncv && !strcmp((*cv)[*ncv - 1].id, album_id))) return;
    for (int i = *ncv - 1; i >= 0 && i >= *ncv - 50; i--) if (!strcmp((*cv)[i].id, album_id)) return;
    CoverJob j;
    COPY(j.id, album_id);
    COPY(j.cover, cover);
    PUSH(*cv, *ncv, *ccv, j);
}

static void sync_note(const char *text);
static int helper_lists(const Server *s, const char *key, volatile int *cancel, CoverJob **cv, int *ncv, int *ccv,
                        char *err, int cap);

/* A helper first reads your services afresh; this waits for it, saying what it is doing. */
static void helper_deep_sync(const Server *s, volatile int *cancel, void (*progress)(int, int, int))
{
    char err[200] = "";
    if (helper_sync_now(s, err, sizeof err)) return;
    double give_up = now_ms() + 20 * 60 * 1000.0;
    sleep(1);
    while (!*cancel && now_ms() < give_up) {
        HelperStatus h;
        if (helper_status_now(s, &h, err, sizeof err) || !h.syncing) break;
        char n[200];
        snprintf(n, sizeof n, "%s\xe2\x80\xa6", h.sync_text[0] ? h.sync_text : "Syncing your services");
        sync_note(n);
        if (progress) progress(2, 0, 0);
        sleep(2);
    }
    sync_note("");
}

static int sync_deep_;   /* set by the sync thread for the server it is on */

int remote_sync(const Server *s, volatile int *cancel, void (*progress)(int phase, int done, int total),
                char *err, int cap)
{
    if (local_helper_is(s) && !sync_deep_ && !local_helper_answers()) return 0;   /* not woken just for a routine sync */
    if (local_helper_is(s) && local_helper_ensure(120000)) {
        snprintf(err, (size_t)cap, "Sleeve Helper didn't start");
        return -1;
    }
    if (s->type == SRV_HELPER && sync_deep_) helper_deep_sync(s, cancel, progress);
    char key[12], path[400], tmp[420];
    remote_server_key(s, key);
    mkdir_p(REMOTE_DIR "/covers");
    snprintf(path, sizeof path, "%s/%s.tsv", REMOTE_DIR, key);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) { snprintf(err, (size_t)cap, "Couldn't write the catalogue"); return -1; }
    CoverJob *cv = NULL;
    int ncv = 0, ccv = 0, count = 0, total = 0, rc = 0;
    const int page = 500;
    Hdr H;
    char url[1600], only[300] = "";
    if (s->lib[0] && s->type != SRV_PLEX && s->type != SRV_HELPER)
        snprintf(only, sizeof only, IS_SUB(s) ? "&musicFolderId=%s" : "&ParentId=%s", esc(s->lib));

    if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY) {
        for (int off = 0; !*cancel; off += page) {
            snprintf(url, sizeof url, "%s/Users/%s/Items?IncludeItemTypes=Audio&Recursive=true&SortBy=Album,ParentIndexNumber,"
                     "IndexNumber&StartIndex=%d&Limit=%d&Fields=ProductionYear,Genres%s", s->url, s->uid, off, page, only);
            cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
            if (!j) { rc = -1; break; }
            total = (int)jnum(j, "TotalRecordCount");
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "Items")) {
                const cJSON *aa = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(it, "Artists"), 0);
                const char *aid = jstr(it, "AlbumId");
                cat_line(f, jstr(it, "Id"), aid, *jstr(it, "AlbumPrimaryImageTag") ? aid : "", jstr(it, "Name"),
                         cJSON_IsString(aa) ? aa->valuestring : "", jstr(it, "Album"), jstr(it, "AlbumArtist"),
                         (int)jnum(it, "ProductionYear"), (int)jnum(it, "IndexNumber"), (int)jnum(it, "ParentIndexNumber"),
                         jnum(it, "RunTimeTicks") / 1e7, first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, total);
            if (got < page || count >= total) break;
        }
    } else if (IS_SUB(s)) {
        /* album artists and years come with the albums; songs then page in by search */
        typedef struct { char id[80], artist[160]; int year; } AlbInfo;
        AlbInfo *al = NULL;
        int nal = 0, cal = 0;
        for (int off = 0; !*cancel && !rc; off += page) {
            cJSON *j = sub_get(s, "getAlbumList2", err, cap, "type=alphabeticalByName&size=%d&offset=%d%s", page, off, only);
            if (!j) { rc = -1; break; }
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, jget(j, "subsonic-response.albumList2.album")) {
                AlbInfo a;
                COPY(a.id, jstr(it, "id"));
                COPY(a.artist, jstr(it, "artist"));
                a.year = (int)jnum(it, "year");
                PUSH(al, nal, cal, a);
                got++;
            }
            cJSON_Delete(j);
            if (got < page) break;
        }
        for (int off = 0; !*cancel && !rc; off += page) {
            cJSON *j = sub_get(s, "search3", err, cap, "query=&artistCount=0&albumCount=0&songCount=%d&songOffset=%d%s", page, off, only);
            if (!j) { rc = -1; break; }
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, jget(j, "subsonic-response.searchResult3.song")) {
                const char *aid = jstr(it, "albumId");
                const char *aart = "";
                int year = (int)jnum(it, "year");
                for (int k = 0; k < nal; k++)
                    if (!strcmp(al[k].id, aid)) { aart = al[k].artist; if (!year) year = al[k].year; break; }
                cat_line(f, jstr(it, "id"), aid, aid[0] ? aid : jstr(it, "coverArt"), jstr(it, "title"), jstr(it, "artist"),
                         jstr(it, "album"), aart, year, (int)jnum(it, "track"), (int)jnum(it, "discNumber"),
                         jnum(it, "duration"), first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, 0);
            if (got < page) break;
        }
        free(al);
        if (!rc && !*cancel && s->type == SRV_HELPER) rc = helper_lists(s, key, cancel, &cv, &ncv, &ccv, err, cap);
    } else {
        for (int off = 0; !*cancel; off += page) {
            snprintf(url, sizeof url, "%s/library/sections/%s/all?type=10&sort=album,index&X-Plex-Container-Start=%d"
                     "&X-Plex-Container-Size=%d", s->url, s->uid, off, page);
            cJSON *j = get_json(url, headers_for(s, &H), NULL, err, cap);
            if (!j) { rc = -1; break; }
            const cJSON *mc = jget(j, "MediaContainer");
            total = (int)jnum(mc, "totalSize");
            int got = 0;
            const cJSON *it;
            cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(mc, "Metadata")) {
                cat_line(f, jstr(it, "ratingKey"), jstr(it, "parentRatingKey"), jstr(it, "parentThumb"), jstr(it, "title"),
                         *jstr(it, "originalTitle") ? jstr(it, "originalTitle") : jstr(it, "grandparentTitle"),
                         jstr(it, "parentTitle"), jstr(it, "grandparentTitle"),
                         (int)(jnum(it, "parentYear") ? jnum(it, "parentYear") : jnum(it, "year")), (int)jnum(it, "index"),
                         (int)jnum(it, "parentIndex"), jnum(it, "duration") / 1000, first_genre(it), &cv, &ncv, &ccv);
                got++;
            }
            cJSON_Delete(j);
            count += got;
            if (progress) progress(0, count, total);
            if (got < page || (total && count >= total)) break;
        }
    }
    if (rc || *cancel) { fclose(f); unlink(tmp); }
    else if (commit_file(f, tmp, path)) { rc = -1; snprintf(err, (size_t)cap, "The Kindle's storage is full"); }
    if (rc || *cancel) {
        free(cv);
        if (*cancel && !rc) snprintf(err, (size_t)cap, "Stopped");
        return -1;
    }
    logmsg("remote: %s: %d songs, %d albums", s->name, count, ncv);

    /* covers: small ones, only those not here yet */
    for (int i = 0; i < ncv && !*cancel; i++) {
        char cp[400], e2[200];
        remote_cover_path(key, cv[i].id, cp, sizeof cp);
        struct stat st;
        if (!cv[i].cover[0] || !stat(cp, &st)) continue;
        if (s->type == SRV_JELLYFIN || s->type == SRV_EMBY)
            snprintf(url, sizeof url, "%s/Items/%s/Images/Primary?maxWidth=500&format=Jpg", s->url, cv[i].cover);
        else if (IS_SUB(s)) sub_url(s, url, sizeof url, "getCoverArt", "id=%s&size=500", esc(cv[i].cover));
        else snprintf(url, sizeof url, "%s/photo/:/transcode?width=500&height=500&minSize=1&format=jpeg&url=%s", s->url,
                      esc(cv[i].cover));
        GetOpt o = { .cancel = cancel, .wait_s = 20 };
        if (get_file(url, headers_for(s, &H), cp, &o, e2, sizeof e2) && net_fail_ == NF_OFFLINE) break;   /* the next sync gets the rest */
        if (progress) progress(1, i + 1, ncv);
    }
    free(cv);
    return 0;
}

/* The helper's playlists (liked songs, playlists, suggestions). Their songs
 * that aren't in the library go into <key>.extra.tsv so they still play. */
static int helper_lists(const Server *s, const char *key, volatile int *cancel, CoverJob **cv, int *ncv, int *ccv,
                        char *err, int cap)
{
    char lp[400], lt[420], xp[400], xt[420];
    snprintf(lp, sizeof lp, "%s/%s.lists", REMOTE_DIR, key);
    snprintf(xp, sizeof xp, "%s/%s.extra.tsv", REMOTE_DIR, key);
    snprintf(lt, sizeof lt, "%s.tmp", lp);
    snprintf(xt, sizeof xt, "%s.tmp", xp);
    cJSON *j = sub_get(s, "getPlaylists", err, cap, NULL);
    if (!j) return -1;
    FILE *L = fopen(lt, "w"), *X = fopen(xt, "w");
    if (!L || !X) {
        if (L) fclose(L);
        if (X) fclose(X);
        cJSON_Delete(j);
        snprintf(err, (size_t)cap, "Couldn't write the playlists");
        return -1;
    }
    uint32_t *seen = NULL;
    int nseen = 0, cseen = 0, rc = 0;
    const cJSON *pl;
    cJSON_ArrayForEach(pl, jget(j, "subsonic-response.playlists.playlist")) {
        if (*cancel) break;
        const cJSON *sl = cJSON_GetObjectItemCaseSensitive(pl, "sleeve");
        const char *kind = *jstr(sl, "kind") ? jstr(sl, "kind") : "playlist";
        cJSON *p = sub_get(s, "getPlaylist", err, cap, "id=%s", esc(jstr(pl, "id")));
        if (!p) { rc = -1; break; }
        fprintf(L, "L\t");
        tsv_field(L, jstr(pl, "id"), 0);
        tsv_field(L, jstr(pl, "name"), 0);
        tsv_field(L, kind, 0);
        tsv_field(L, jstr(sl, "source"), 1);
        const cJSON *it;
        cJSON_ArrayForEach(it, jget(p, "subsonic-response.playlist.entry")) {
            const char *id = jstr(it, "id");
            fprintf(L, "\t");
            tsv_field(L, id, 1);
            const cJSON *info = cJSON_GetObjectItemCaseSensitive(it, "sleeve");
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(info, "inLibrary"))) continue;
            uint32_t h = fnv1a(id);
            int dup = 0;
            for (int k = 0; k < nseen && !dup; k++) dup = seen[k] == h;
            if (dup) continue;
            PUSH(seen, nseen, cseen, h);
            const char *aid = jstr(it, "albumId");
            cat_line(X, id, aid, aid, jstr(it, "title"), jstr(it, "artist"), jstr(it, "album"),
                     *jstr(it, "displayAlbumArtist") ? jstr(it, "displayAlbumArtist") : jstr(it, "artist"),
                     (int)jnum(it, "year"), (int)jnum(it, "track"), (int)jnum(it, "discNumber"), jnum(it, "duration"),
                     first_genre(it), cv, ncv, ccv);
        }
        cJSON_Delete(p);
    }
    cJSON_Delete(j);
    free(seen);
    if (rc || *cancel) { fclose(L); fclose(X); unlink(lt); unlink(xt); return rc ? rc : -1; }
    int bad = commit_file(X, xt, xp);
    return commit_file(L, lt, lp) || bad ? -1 : 0;
}

/* ---- playlists kept on the Kindle: <key>.keep, one id a line (older files: "id\tname") ---- */

int remote_keep(const char *key, const char *pid, int set)
{
    char path[400], *buf = NULL;
    snprintf(path, sizeof path, "%s/%s.keep", REMOTE_DIR, key);
    read_file(path, &buf, NULL);
    int found = 0;
    char out[16384] = "";
    size_t n = 0;
    for (char *save, *line = buf ? strtok_r(buf, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        size_t idl = strcspn(line, "\t");
        if (idl == strlen(pid) && !strncmp(line, pid, idl)) { found = 1; if (set == 0) continue; }
        if (set >= 0 && n + strlen(line) + 2 < sizeof out) n += (size_t)sprintf(out + n, "%s\n", line);
    }
    free(buf);
    if (set < 0 || (set == 1 && found) || (set == 0 && !found)) return found;
    if (set == 1 && n + strlen(pid) + 2 < sizeof out) n += (size_t)sprintf(out + n, "%s\n", pid);
    mkdir_p(REMOTE_DIR);
    FILE *f = fopen(path, "w");
    if (f) { fputs(out, f); fclose(f); }
    return set;
}

/* After a sync, songs new to a kept playlist come down too. */
void remote_keep_refresh(const Server *s)
{
    char key[12], path[400], lists[400], *buf, *lb;
    remote_server_key(s, key);
    snprintf(path, sizeof path, "%s/%s.keep", REMOTE_DIR, key);
    snprintf(lists, sizeof lists, "%s/%s.lists", REMOTE_DIR, key);
    if (read_file(path, &buf, NULL)) return;
    if (read_file(lists, &lb, NULL)) lb = NULL;
    for (char *save, *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        line[strcspn(line, "\t")] = 0;
        char name[200] = "Playlist", pat[120];
        snprintf(pat, sizeof pat, "L\t%s\t", line);
        char *at = lb ? strstr(lb, pat) : NULL;
        if (!at) continue;   /* gone from the server */
        at += strlen(pat);
        snprintf(name, sizeof name, "%.*s", (int)strcspn(at, "\t\n"), at);
        RAlbum probe = { 0 };
        COPY(probe.id, line);
        if (!download_queued(s, &probe)) download_playlist(s, line, name);
    }
    free(lb);
    free(buf);
}
