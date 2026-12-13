/* Scans MUSIC_DIR, reuses cached tags for unchanged files, and groups tracks
 * into albums, artists, genres and playlists, plus server songs and playlists. */
#include "common.h"
#include "remote.h"
#include "settings.h"
#include "library.h"
#include "decode.h"
#include "plays.h"
#include "lookup.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---------- small growable arrays ---------- */

#define PUSH(arr, n, cap, val) do { \
    if ((n) == (cap)) { (cap) = (cap) ? (cap) * 2 : 64; (arr) = xrealloc((arr), sizeof(*(arr)) * (cap)); } \
    (arr)[(n)++] = (val); } while (0)

typedef struct { char *path; long mtime, size; } FileEnt;

static int is_audio(const char *name)
{
    const char *d = strrchr(name, '.');
    if (!d) return 0;
    static const char *ext[] = { ".mp3", ".flac", ".wav", ".ogg", ".oga", ".opus", ".m4a", ".m4b", ".aac" };
    for (size_t i = 0; i < sizeof ext / sizeof *ext; i++)
        if (!strcasecmp(d, ext[i])) return 1;
    return 0;
}
static int is_playlist(const char *name)
{
    const char *d = strrchr(name, '.');
    return d && (!strcasecmp(d, ".m3u") || !strcasecmp(d, ".m3u8"));
}

static void walk(const char *dir, FileEnt **files, int *nf, int *cf, char ***pls, int *np, int *cp,
                 ScanProgress cb, void *ud, int depth)
{
    if (depth > 12) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char *p = xmalloc(strlen(dir) + strlen(e->d_name) + 2);
        sprintf(p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st)) { free(p); continue; }
        if (S_ISDIR(st.st_mode)) {
            walk(p, files, nf, cf, pls, np, cp, cb, ud, depth + 1);
            free(p);
        } else if (is_audio(e->d_name)) {
            FileEnt fe = { p, (long)st.st_mtime, (long)st.st_size };
            PUSH(*files, *nf, *cf, fe);
            if (cb && *nf % 50 == 0) cb(*nf, ud);
        } else if (is_playlist(e->d_name)) {
            PUSH(*pls, *np, *cp, p);
        } else {
            free(p);
        }
    }
    closedir(d);
}

static int cmp_fileent(const void *a, const void *b)
{
    return strcmp(((const FileEnt *)a)->path, ((const FileEnt *)b)->path);
}

/* ---------- tag cache (tab separated, one line per file) ---------- */

/* First line of the cache. A cache without it (or with another version) is
 * read as empty, so every file's tags are read again. v2 added the genre. */
#define CACHE_HEADER "#sleeve-library 2"

typedef struct { char *line; const char *path; } CacheEnt;

static int cmp_cache(const void *a, const void *b)
{
    return strcmp(((const CacheEnt *)a)->path, ((const CacheEnt *)b)->path);
}

static char *field(char **p)
{
    char *s = *p, *t = strchr(s, '\t');
    if (t) { *t = 0; *p = t + 1; } else *p = s + strlen(s);
    return s;
}

static int track_from_cache(Track *t, const CacheEnt *c, long mtime, long size)
{
    char *dup = xstrdup(c->line), *p = dup;
    field(&p); /* path */
    long m = atol(field(&p)), s = atol(field(&p));
    if (m != mtime || s != size) { free(dup); return -1; }
    t->title = xstrdup(field(&p));
    t->artist = xstrdup(field(&p));
    t->album = xstrdup(field(&p));
    t->albumartist = xstrdup(field(&p));
    t->year = atoi(field(&p));
    t->track = atoi(field(&p));
    t->disc = atoi(field(&p));
    t->dur = atof(field(&p));
    t->has_art = atoi(field(&p));
    t->genre = xstrdup(field(&p));
    free(dup);
    return 0;
}

/* ---------- grouping ---------- */

static const char *album_artist_of(const Track *t)
{
    if (t->albumartist[0]) return t->albumartist;
    if (t->artist[0]) return t->artist;
    return "Unknown artist";
}

static char *album_title_of(const Track *t)
{
    if (t->album[0]) return xstrdup(t->album);
    char *d = path_dir(t->path);          /* untagged: use the folder name */
    char *r = xstrdup(strcmp(d, MUSIC_DIR) ? path_base(d) : "Unsorted");
    free(d);
    return r;
}

static Library *G; /* for qsort comparators */

static int cmp_album_tracks(const void *a, const void *b)
{
    const Track *x = &G->tracks[*(const int *)a], *y = &G->tracks[*(const int *)b];
    if (x->disc != y->disc) return x->disc - y->disc;
    if (x->track != y->track) return x->track - y->track;
    return str_casecmp_natural(path_base(x->path), path_base(y->path));
}
static int cmp_albums(const void *a, const void *b)
{
    const Album *x = a, *y = b;
    int c = str_casecmp_natural(x->title, y->title);
    return c ? c : str_casecmp_natural(x->artist, y->artist);
}
static int cmp_artists(const void *a, const void *b)
{
    return str_casecmp_natural(((const Artist *)a)->name, ((const Artist *)b)->name);
}
static int cmp_songs(const void *a, const void *b)
{
    const Track *x = &G->tracks[*(const int *)a], *y = &G->tracks[*(const int *)b];
    int c = str_casecmp_natural(track_title(x), track_title(y));
    return c ? c : str_casecmp_natural(track_artist(x), track_artist(y));
}

const char *track_title(const Track *t) { return t->title[0] ? t->title : path_base(t->path); }
const char *track_artist(const Track *t) { return t->artist[0] ? t->artist : album_artist_of(t); }

static void build_albums(Library *lib)
{
    int cap = 0;
    for (int i = 0; i < lib->ntracks; i++) {
        Track *t = &lib->tracks[i];
        char *title = album_title_of(t);
        const char *artist = album_artist_of(t);
        char keysrc[600];
        snprintf(keysrc, sizeof keysrc, "%s\x1f%s%s", title, artist, t->hidden ? "\x1ehidden" : "");
        for (char *s = keysrc; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32;
        uint32_t key = fnv1a(keysrc);
        int a = -1;
        for (int k = lib->nalbums - 1; k >= 0; k--) /* recent first: files of an album sit together */
            if (lib->albums[k].key == key) { a = k; break; }
        if (a < 0) {
            Album al = { 0 };
            al.title = title;
            al.artist = xstrdup(artist);
            al.key = key;
            al.hidden = t->hidden;
            PUSH(lib->albums, lib->nalbums, cap, al);
            a = lib->nalbums - 1;
        } else {
            free(title);
        }
        Album *al = &lib->albums[a];
        al->tracks = xrealloc(al->tracks, sizeof(int) * (al->ntracks + 1));
        al->tracks[al->ntracks++] = i;
        al->dur += t->dur;
        if (t->year && (!al->year || t->year < al->year)) al->year = t->year;
        if (t->has_art && !al->art_embedded) {
            free(al->art_path);
            al->art_path = xstrdup(t->path);
            al->art_embedded = 1;
        }
    }
    static const char *covers[] = { "cover.jpg", "folder.jpg", "front.jpg", "cover.png", "folder.png", "Cover.jpg", "Folder.jpg", "AlbumArt.jpg" };
    for (int a = 0; a < lib->nalbums; a++) {
        Album *al = &lib->albums[a];
        for (int k = 0; k < al->ntracks; k++) {
            const Track *t = &lib->tracks[al->tracks[k]];
            if (!t->ralbum) continue;   /* (hidden albums are still all in here: sorting comes after) */
            al->remote = 1;
            if (al->art_path) break;
            char key[12], id[100], cp[400];
            struct stat st;
            if (remote_parse_path(t->path, key, id, sizeof id)) break;
            remote_cover_path(key, t->ralbum, cp, sizeof cp);
            if (!stat(cp, &st)) al->art_path = xstrdup(cp);
            break;
        }
        if (al->art_path) continue;
        char *dir = path_dir(lib->tracks[al->tracks[0]].path);
        for (unsigned k = 0; k < ARRAY_LEN(covers); k++) {
            char p[1024];
            snprintf(p, sizeof p, "%s/%s", dir, covers[k]);
            struct stat st;
            if (!stat(p, &st)) { al->art_path = xstrdup(p); break; }
        }
        free(dir);
        if (al->art_path) continue;
        char fp[300];   /* one looked up on the internet earlier */
        struct stat fs;
        lookup_cover_path(al->key, fp, sizeof fp);
        if (!stat(fp, &fs)) al->art_path = xstrdup(fp);
    }
    G = lib;
    for (int a = 0; a < lib->nalbums; a++)
        qsort(lib->albums[a].tracks, lib->albums[a].ntracks, sizeof(int), cmp_album_tracks);
    qsort(lib->albums, lib->nalbums, sizeof(Album), cmp_albums);
    /* hidden albums go last, past what the lists show */
    int shown = 0;
    for (int a = 0; a < lib->nalbums; a++) if (!lib->albums[a].hidden) shown++;
    if (shown < lib->nalbums) {
        Album *sorted = xmalloc(sizeof(Album) * lib->nalbums);
        int v = 0, h = shown;
        for (int a = 0; a < lib->nalbums; a++) sorted[lib->albums[a].hidden ? h++ : v++] = lib->albums[a];
        free(lib->albums);
        lib->albums = sorted;
    }
    lib->nalbums_all = lib->nalbums;
    lib->nalbums = shown;
    for (int a = 0; a < lib->nalbums_all; a++)
        for (int k = 0; k < lib->albums[a].ntracks; k++) lib->tracks[lib->albums[a].tracks[k]].alb = a;
}

static void build_artists(Library *lib)
{
    int cap = 0;
    for (int a = 0; a < lib->nalbums; a++) {
        Album *al = &lib->albums[a];
        int r = -1;
        for (int k = 0; k < lib->nartists; k++)
            if (!strcasecmp(lib->artists[k].name, al->artist)) { r = k; break; }
        if (r < 0) {
            Artist ar = { xstrdup(al->artist), NULL, 0, 0 };
            PUSH(lib->artists, lib->nartists, cap, ar);
            r = lib->nartists - 1;
        }
        Artist *ar = &lib->artists[r];
        ar->albums = xrealloc(ar->albums, sizeof(int) * (ar->nalbums + 1));
        ar->albums[ar->nalbums++] = a;
        ar->ntracks += al->ntracks;
    }
    qsort(lib->artists, lib->nartists, sizeof(Artist), cmp_artists);
}

static int cmp_genre_tracks(const void *a, const void *b)
{
    const Track *x = &G->tracks[*(const int *)a], *y = &G->tracks[*(const int *)b];
    const Album *ax = &G->albums[x->alb], *ay = &G->albums[y->alb];
    int c = str_casecmp_natural(ax->artist, ay->artist);
    if (!c) c = str_casecmp_natural(ax->title, ay->title);
    if (!c && x->alb != y->alb) return x->alb - y->alb;   /* same names, different albums: keep them apart */
    if (c) return c;
    return cmp_album_tracks(a, b);
}
static int cmp_genres(const void *a, const void *b)
{
    return str_casecmp_natural(((const Genre *)a)->name, ((const Genre *)b)->name);
}

/* Visible tracks grouped by genre (trimmed, case ignored), after build_albums. */
static void build_genres(Library *lib)
{
    int cap = 0;
    for (int i = 0; i < lib->ntracks; i++) {
        Track *t = &lib->tracks[i];
        if (t->hidden || !t->genre) continue;
        str_trim(t->genre);
        if (!t->genre[0]) continue;
        int g = -1;
        for (int k = lib->ngenres - 1; k >= 0; k--)
            if (!strcasecmp(lib->genres[k].name, t->genre)) { g = k; break; }
        if (g < 0) {
            Genre ge = { xstrdup(t->genre), NULL, 0 };
            PUSH(lib->genres, lib->ngenres, cap, ge);
            g = lib->ngenres - 1;
        }
        Genre *ge = &lib->genres[g];
        ge->tracks = xrealloc(ge->tracks, sizeof(int) * (ge->ntracks + 1));
        ge->tracks[ge->ntracks++] = i;
    }
    G = lib;
    for (int g = 0; g < lib->ngenres; g++)
        qsort(lib->genres[g].tracks, lib->genres[g].ntracks, sizeof(int), cmp_genre_tracks);
    qsort(lib->genres, lib->ngenres, sizeof(Genre), cmp_genres);
}

int library_find(const Library *lib, const char *path)
{
    int lo = 0, hi = lib->ntracks - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(lib->tracks[mid].path, path);
        if (!c) return mid;
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

/* ---------- playlists ---------- */

static void load_m3u(Library *lib, Playlist *pl, const char *file)
{
    char *data;
    if (read_file(file, &data, NULL)) return;
    char *dir = path_dir(file);
    char *save, *line = strtok_r(data, "\r\n", &save);
    int cap = 0;
    while (line) {
        str_trim(line);
        if (line[0] && line[0] != '#') {
            char full[1024];
            if (line[0] == '/' || !strncmp(line, "srv:", 4)) snprintf(full, sizeof full, "%s", line);
            else snprintf(full, sizeof full, "%s/%s", dir, line);
            for (char *s = full; *s; s++) if (*s == '\\') *s = '/';
            int t = library_find(lib, full);
            if (t >= 0) PUSH(pl->tracks, pl->n, cap, t);
        }
        line = strtok_r(NULL, "\r\n", &save);
    }
    free(dir);
    free(data);
}

/* ---------- automatic playlists ---------- */

static double *auto_rank_;   /* by track: higher comes first; 0 leaves it out */
static long *auto_tie_;
static int cmp_auto(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    if (auto_rank_[x] != auto_rank_[y]) return auto_rank_[x] > auto_rank_[y] ? -1 : 1;
    if (auto_tie_[x] != auto_tie_[y]) return auto_tie_[x] > auto_tie_[y] ? -1 : 1;
    /* an album copied in one go: keep it in order */
    if (G->tracks[x].alb != G->tracks[y].alb) return G->tracks[x].alb - G->tracks[y].alb;
    return cmp_album_tracks(a, b);
}

void library_refresh_auto(Library *lib)
{
    PlayCount *pc;
    int npc = plays_load(&pc);
    size_t sz = lib->ntracks + 1;
    G = lib;
    auto_rank_ = xmalloc(sizeof(double) * sz);
    auto_tie_ = xmalloc(sizeof(long) * sz);
    for (int p = 0; p < lib->nplaylists; p++) {
        Playlist *pl = &lib->playlists[p];
        if (!pl->autok) continue;
        memset(auto_rank_, 0, sizeof(double) * sz);
        memset(auto_tie_, 0, sizeof(long) * sz);
        if (pl->autok == AUTO_MOST) {
            for (int i = 0; i < npc; i++) {
                int t = library_find(lib, pc[i].path);
                if (t >= 0) { auto_rank_[t] = pc[i].count; auto_tie_[t] = pc[i].last; }
            }
        } else for (int i = 0; i < lib->ntracks; i++) {
            const Track *t = &lib->tracks[i];
            if (t->hidden) continue;
            /* the day a file was copied in; songs on servers have no such date */
            if (pl->autok == AUTO_ADDED) auto_rank_[i] = t->mtime > 0 ? (double)(t->mtime / 86400) : 0;
            else if (t->dur >= AUTO_LONG_SECS) auto_rank_[i] = t->dur;
        }
        int *v = xmalloc(sizeof(int) * sz), n = 0;
        for (int i = 0; i < lib->ntracks; i++) if (auto_rank_[i] > 0) v[n++] = i;
        qsort(v, n, sizeof(int), cmp_auto);
        free(pl->tracks);
        pl->tracks = v;
        pl->n = MIN(n, AUTO_MAX);
    }
    free(auto_rank_);
    free(auto_tie_);
    auto_rank_ = NULL;
    auto_tie_ = NULL;
    plays_free(pc, npc);
}

static void build_playlists(Library *lib, char **files, int nfiles)
{
    static const struct { int kind; const char *name; } autos[] = {
        { AUTO_MOST, "Most played" }, { AUTO_ADDED, "Recently added" }, { AUTO_LONG, "Long tracks" },
    };
    lib->playlists = xcalloc(nfiles + 1 + ARRAY_LEN(autos), sizeof(Playlist));
    Playlist *fav = &lib->playlists[0];
    fav->name = xstrdup("Favourites");
    fav->favourites = 1;
    load_m3u(lib, fav, FAV_FILE);
    lib->nplaylists = 1;
    for (size_t i = 0; i < ARRAY_LEN(autos); i++) {
        Playlist *pl = &lib->playlists[lib->nplaylists++];
        pl->name = xstrdup(autos[i].name);
        pl->autok = autos[i].kind;
    }
    library_refresh_auto(lib);
    for (int i = 0; i < nfiles; i++) {
        Playlist *pl = &lib->playlists[lib->nplaylists++];
        char *name = xstrdup(path_base(files[i]));
        char *dot = strrchr(name, '.');
        if (dot) *dot = 0;
        pl->name = name;
        pl->path = files[i];
        load_m3u(lib, pl, files[i]);
    }
}

int library_is_fav(const Library *lib, int track)
{
    const Playlist *f = &lib->playlists[0];
    for (int i = 0; i < f->n; i++) if (f->tracks[i] == track) return 1;
    return 0;
}

static void playlist_write(Library *lib, int pi)
{
    Playlist *pl = &lib->playlists[pi];
    const char *file = pl->favourites ? FAV_FILE : pl->path;
    if (!file) return;
    char *dir = pl->favourites ? NULL : path_dir(file);
    size_t dl = dir ? strlen(dir) : 0;
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *o = fopen(tmp, "w");
    if (!o) { free(dir); logmsg("cannot write %s", file); return; }
    fprintf(o, "#EXTM3U\n");
    for (int i = 0; i < pl->n; i++) {
        const char *p = lib->tracks[pl->tracks[i]].path;
        /* relative paths keep the playlist working on a computer too */
        if (dir && !strncmp(p, dir, dl) && p[dl] == '/') p += dl + 1;
        fprintf(o, "%s\n", p);
    }
    commit_file(o, tmp, file);
    free(dir);
}

void library_toggle_fav(Library *lib, int track)
{
    Playlist *f = &lib->playlists[0];
    int at = -1;
    for (int i = 0; i < f->n; i++) if (f->tracks[i] == track) { at = i; break; }
    if (at >= 0) playlist_remove(lib, 0, at);
    else playlist_add(lib, 0, &track, 1);
}

int playlist_create(Library *lib, const char *name)
{
    char clean[200];
    size_t k = 0;
    for (const char *s = name; *s && k < sizeof clean - 1; s++)
        clean[k++] = strchr("/\\:*?\"<>|", *s) ? '-' : *s;
    clean[k] = 0;
    str_trim(clean);
    if (!clean[0]) return -1;
    mkdir_p(MUSIC_DIR "/Playlists");
    char path[1024];
    snprintf(path, sizeof path, "%s/Playlists/%s.m3u", MUSIC_DIR, clean);
    for (int i = 1; i < lib->nplaylists; i++)
        if (lib->playlists[i].path && !strcmp(lib->playlists[i].path, path)) return i;
    lib->playlists = xrealloc(lib->playlists, sizeof(Playlist) * (lib->nplaylists + 1));
    Playlist *pl = &lib->playlists[lib->nplaylists];
    memset(pl, 0, sizeof *pl);
    pl->name = xstrdup(clean);
    pl->path = xstrdup(path);
    playlist_write(lib, lib->nplaylists);
    return lib->nplaylists++;
}

void playlist_add(Library *lib, int pi, const int *tracks, int n)
{
    Playlist *pl = &lib->playlists[pi];
    pl->tracks = xrealloc(pl->tracks, sizeof(int) * (pl->n + n + 1));
    for (int i = 0; i < n; i++) {
        int dup = 0;
        if (pl->favourites)
            for (int j = 0; j < pl->n; j++) if (pl->tracks[j] == tracks[i]) { dup = 1; break; }
        if (!dup) pl->tracks[pl->n++] = tracks[i];
    }
    playlist_write(lib, pi);
}

void playlist_remove(Library *lib, int pi, int pos)
{
    Playlist *pl = &lib->playlists[pi];
    if (pos < 0 || pos >= pl->n) return;
    memmove(pl->tracks + pos, pl->tracks + pos + 1, sizeof(int) * (pl->n - pos - 1));
    pl->n--;
    playlist_write(lib, pi);
}

void playlist_move(Library *lib, int pi, int from, int to)
{
    Playlist *pl = &lib->playlists[pi];
    if (from < 0 || from >= pl->n || to < 0 || to >= pl->n || from == to) return;
    int t = pl->tracks[from];
    if (from < to) memmove(pl->tracks + from, pl->tracks + from + 1, sizeof(int) * (to - from));
    else memmove(pl->tracks + to + 1, pl->tracks + to, sizeof(int) * (from - to));
    pl->tracks[to] = t;
    playlist_write(lib, pi);
}

int playlist_delete(Library *lib, int pi)
{
    if (pi <= 0 || pi >= lib->nplaylists) return -1;
    Playlist *pl = &lib->playlists[pi];
    if (!PLAYLIST_OWN(pl)) return -1;
    if (pl->path && unlink(pl->path)) { logmsg("cannot delete %s", pl->path); return -1; }
    free(pl->name); free(pl->path); free(pl->tracks);
    memmove(pl, pl + 1, sizeof(Playlist) * (lib->nplaylists - pi - 1));
    lib->nplaylists--;
    return 0;
}

/* ---------- load ---------- */

/* ---------- server songs from the catalogues ---------- */

static uint32_t dup_key(const char *album, const char *title)
{
    char k[600];
    snprintf(k, sizeof k, "%s\x1f%s", album, title);
    for (char *s = k; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32;
    return fnv1a(k);
}
static int cmp_track_path(const void *a, const void *b)
{
    return strcmp(((const Track *)a)->path, ((const Track *)b)->path);
}

/* Appends every server song not already here as a file (kept offline,
 * or the same album copied in by hand). Their srv: paths sort after the
 * music folder's, so the track list stays in path order. */
/* A server song that is here as a file too: server playlists find the file through this. */
typedef struct { char *srv, *local; } Alias;
static Alias *alias_;
static int nalias_, calias_;
typedef struct { uint32_t key; int idx; } Have;
static int cmp_have(const void *a, const void *b)
{
    uint32_t x = ((const Have *)a)->key, y = ((const Have *)b)->key;
    return x < y ? -1 : x > y;
}

static void track_free_fields(Track *t)
{
    free(t->path); free(t->title); free(t->artist); free(t->album); free(t->albumartist); free(t->ralbum);
    free(t->genre);
}

static void load_remote(Library *lib, int *cap)
{
    Server sv[MAX_SERVERS];
    int ns = servers_on(sv, servers_load(sv, MAX_SERVERS));
    if (!ns) return;
    Have *have = xmalloc(sizeof(Have) * (lib->ntracks + 1));
    for (int i = 0; i < lib->ntracks; i++) {
        Track *t = &lib->tracks[i];
        have[i].key = dup_key(t->album[0] ? t->album : "", track_title(t));
        have[i].idx = i;
    }
    qsort(have, lib->ntracks, sizeof(Have), cmp_have);
    int first = lib->ntracks;
    for (int k = 0; k < ns * 3; k++) {
        /* each server's catalogue, then (helpers) the songs only its playlists
         * have, then what internet searches and radios found */
        char key[12], file[400], *buf;
        int extra = k >= ns;
        static const char *const suffix[3] = { ".tsv", ".extra.tsv", ".found.tsv" };
        remote_server_key(&sv[k % ns], key);
        snprintf(file, sizeof file, "%s/%s%s", REMOTE_DIR, key, suffix[k / ns]);
        if (read_file(file, &buf, NULL)) continue;
        char *save, *line = strtok_r(buf, "\n", &save);
        for (; line; line = strtok_r(NULL, "\n", &save)) {
            /* 11 fields; a 12th, the genre, since 0.4 */
            char *f[12];
            int n = 0;
            for (char *p = line; n < 12; ) {
                f[n++] = p;
                char *tab = strchr(p, '\t');
                if (!tab) break;
                *tab = 0;
                p = tab + 1;
            }
            if (n < 11) continue;
            Have dk = { dup_key(f[5], f[3]), 0 };
            char path[300];
            snprintf(path, sizeof path, "srv:%s/%s", key, f[0]);
            const Have *h = first ? bsearch(&dk, have, first, sizeof(Have), cmp_have) : NULL;
            if (h) {
                Alias a = { xstrdup(path), xstrdup(lib->tracks[h->idx].path) };
                PUSH(alias_, nalias_, calias_, a);
                continue;
            }
            Track t = { 0 };
            t.hidden = extra;
            t.path = xstrdup(path);
            t.ralbum = xstrdup(f[1]);
            t.title = xstrdup(f[3]);
            t.artist = xstrdup(f[4]);
            t.album = xstrdup(f[5]);
            t.albumartist = xstrdup(f[6]);
            t.year = atoi(f[7]);
            t.track = atoi(f[8]);
            t.disc = atoi(f[9]);
            t.dur = atof(f[10]);
            t.genre = xstrdup(n > 11 ? f[11] : "");
            str_trim(t.genre);
            PUSH(lib->tracks, lib->ntracks, *cap, t);
        }
        free(buf);
    }
    free(have);
    qsort(lib->tracks + first, lib->ntracks - first, sizeof(Track), cmp_track_path);
    /* a song can be in more than one file (found, then liked): keep one, shown if any is */
    int w = first;
    for (int i = first; i < lib->ntracks; i++) {
        Track *t = &lib->tracks[i];
        if (w > first && !strcmp(lib->tracks[w - 1].path, t->path)) {
            Track *keep = &lib->tracks[w - 1];
            if (keep->hidden && !t->hidden) { Track x = *keep; *keep = *t; *t = x; }
            track_free_fields(t);
            continue;
        }
        if (w != i) lib->tracks[w] = *t;
        w++;
    }
    lib->ntracks = w;
    if (lib->ntracks > first) logmsg("library: %d songs on servers", lib->ntracks - first);
}

static int find_server_song(const Library *lib, const char *path)
{
    int t = library_find(lib, path);
    if (t >= 0) return t;
    for (int i = 0; i < nalias_; i++) if (!strcmp(alias_[i].srv, path)) return library_find(lib, alias_[i].local);
    return -1;
}

/* Playlists the helpers keep (liked songs, playlists, suggestions), after
 * the Kindle's own. Read-only here: they change on the service. */
static void load_server_playlists(Library *lib)
{
    Server sv[MAX_SERVERS];
    int ns = servers_on(sv, servers_load(sv, MAX_SERVERS));
    for (int k = 0; k < ns; k++) {
        char key[12], file[400], *buf;
        remote_server_key(&sv[k], key);
        snprintf(file, sizeof file, "%s/%s.lists", REMOTE_DIR, key);
        if (read_file(file, &buf, NULL)) continue;
        Playlist *pl = NULL;
        int cap = 0;
        for (char *save, *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            if (line[0] == 'L' && line[1] == '\t') {
                char *f[5] = { 0 }, *p = line + 2;
                for (int i = 0; i < 4; i++) f[i] = field(&p);
                lib->playlists = xrealloc(lib->playlists, sizeof(Playlist) * (lib->nplaylists + 1));
                pl = &lib->playlists[lib->nplaylists++];
                memset(pl, 0, sizeof *pl);
                pl->name = xstrdup(f[1]);
                pl->rid = xstrdup(f[0]);
                pl->kind = xstrdup(f[2]);
                snprintf(pl->srv, sizeof pl->srv, "%s", key);
                cap = 0;
            } else if (line[0] == '\t' && pl) {
                char path[300];
                snprintf(path, sizeof path, "srv:%s/%s", key, line + 1);
                int t = find_server_song(lib, path);
                if (t >= 0) PUSH(pl->tracks, pl->n, cap, t);
            }
        }
        free(buf);
    }
}

Library *library_load(ScanProgress cb, void *ud)
{
    double t0 = now_ms();
    Library *lib = xcalloc(1, sizeof *lib);
    FileEnt *files = NULL;
    int nf = 0, cf = 0;
    char **pls = NULL;
    int np = 0, cp = 0;
    walk(MUSIC_DIR, &files, &nf, &cf, &pls, &np, &cp, cb, ud, 0);
    qsort(files, nf, sizeof(FileEnt), cmp_fileent);

    char *cache = NULL;
    CacheEnt *ce = NULL;
    int nce = 0, cce = 0;
    if (!read_file(LIB_CACHE, &cache, NULL)) {
        char *save, *line = strtok_r(cache, "\n", &save);
        if (line && strcmp(line, CACHE_HEADER)) line = NULL;   /* older format: rebuild */
        else if (line) line = strtok_r(NULL, "\n", &save);
        while (line) {
            char *tab = strchr(line, '\t');
            if (tab) {
                CacheEnt e = { line, NULL };
                char *p = xmalloc(tab - line + 1);
                memcpy(p, line, tab - line);
                p[tab - line] = 0;
                e.path = p;
                PUSH(ce, nce, cce, e);
            }
            line = strtok_r(NULL, "\n", &save);
        }
        qsort(ce, nce, sizeof(CacheEnt), cmp_cache);
    }

    lib->tracks = xcalloc(nf, sizeof(Track));
    int fresh = 0;
    for (int i = 0; i < nf; i++) {
        Track *t = &lib->tracks[lib->ntracks];
        t->path = files[i].path;
        t->mtime = files[i].mtime;
        t->size = files[i].size;
        CacheEnt key = { NULL, files[i].path };
        CacheEnt *hit = nce ? bsearch(&key, ce, nce, sizeof(CacheEnt), cmp_cache) : NULL;
        if (!hit || track_from_cache(t, hit, t->mtime, t->size)) {
            TagInfo ti;
            tags_read(t->path, &ti);
            if (ti.dur <= 0) ti.dur = decode_duration(t->path);
            t->title = xstrdup(ti.title);
            t->artist = xstrdup(ti.artist);
            t->album = xstrdup(ti.album);
            t->albumartist = xstrdup(ti.albumartist);
            t->year = ti.year;
            t->track = ti.track;
            t->disc = ti.disc;
            t->dur = ti.dur;
            t->has_art = ti.has_art;
            t->genre = xstrdup(ti.genre);
            fresh++;
            if (cb && fresh % 10 == 0) cb(i, ud);
        }
        lib->ntracks++;
    }
    free(files);
    for (int i = 0; i < nce; i++) free((char *)ce[i].path);
    free(ce);
    free(cache);

    if (fresh || nce != lib->ntracks) {
        mkdir_p(DATA_DIR);
        FILE *o = fopen(LIB_CACHE ".tmp", "w");
        if (o) {
            fprintf(o, "%s\n", CACHE_HEADER);
            for (int i = 0; i < lib->ntracks; i++) {
                Track *t = &lib->tracks[i];
                fprintf(o, "%s\t%ld\t%ld\t%s\t%s\t%s\t%s\t%d\t%d\t%d\t%.3f\t%d\t%s\n", t->path, t->mtime, t->size,
                        t->title, t->artist, t->album, t->albumartist, t->year, t->track, t->disc, t->dur, t->has_art,
                        t->genre ? t->genre : "");
            }
            commit_file(o, LIB_CACHE ".tmp", LIB_CACHE);
        }
    }

    int tcap = nf;
    load_remote(lib, &tcap);
    if (cfg.min_len > 0) {   /* Settings: skip short files (jingles, intros) */
        int k = 0;
        for (int i = 0; i < lib->ntracks; i++) {
            Track *t = &lib->tracks[i];
            if (t->dur > 0 && t->dur < cfg.min_len) {
                free(t->path); free(t->title); free(t->artist); free(t->album); free(t->albumartist); free(t->ralbum);
                free(t->genre);
                continue;
            }
            lib->tracks[k++] = *t;
        }
        lib->ntracks = k;
    }
    build_albums(lib);
    build_artists(lib);
    build_genres(lib);
    lib->songs = xmalloc(sizeof(int) * (lib->ntracks ? lib->ntracks : 1));
    lib->nsongs = 0;
    for (int i = 0; i < lib->ntracks; i++) if (!lib->tracks[i].hidden) lib->songs[lib->nsongs++] = i;
    G = lib;
    qsort(lib->songs, lib->nsongs, sizeof(int), cmp_songs);
    build_playlists(lib, pls, np);
    free(pls);
    load_server_playlists(lib);
    for (int i = 0; i < nalias_; i++) { free(alias_[i].srv); free(alias_[i].local); }
    free(alias_);
    alias_ = NULL;
    nalias_ = calias_ = 0;
    logmsg("library: %d tracks (%d read fresh), %d albums, %d artists, %d genres, %d playlists in %.0f ms",
           lib->ntracks, fresh, lib->nalbums, lib->nartists, lib->ngenres, lib->nplaylists - 4, now_ms() - t0);
    return lib;
}

void library_free(Library *lib)
{
    if (!lib) return;
    for (int i = 0; i < lib->ntracks; i++) {
        Track *t = &lib->tracks[i];
        free(t->path); free(t->title); free(t->artist); free(t->album); free(t->albumartist); free(t->ralbum);
        free(t->genre);
    }
    for (int i = 0; i < lib->ngenres; i++) { free(lib->genres[i].name); free(lib->genres[i].tracks); }
    free(lib->genres);
    for (int i = 0; i < lib->nalbums_all; i++) {
        free(lib->albums[i].title); free(lib->albums[i].artist);
        free(lib->albums[i].tracks); free(lib->albums[i].art_path);
    }
    for (int i = 0; i < lib->nartists; i++) { free(lib->artists[i].name); free(lib->artists[i].albums); }
    for (int i = 0; i < lib->nplaylists; i++) {
        free(lib->playlists[i].name); free(lib->playlists[i].path); free(lib->playlists[i].tracks);
        free(lib->playlists[i].rid); free(lib->playlists[i].kind);
    }
    free(lib->tracks); free(lib->albums); free(lib->artists); free(lib->songs); free(lib->playlists);
    free(lib);
}
