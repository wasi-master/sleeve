/* The music library: tracks, albums, artists, genres, playlists, and
 * server songs/albums/playlists merged in. */
#ifndef SLEEVE_LIBRARY_H
#define SLEEVE_LIBRARY_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *path, *title, *artist, *album, *albumartist;
    int year, track, disc;
    double dur;            /* seconds */
    int has_art;           /* embedded picture present */
    long mtime, size;
    int alb;               /* index into Library.albums */
    char *ralbum;          /* server songs (path srv:<key>/<id>): the server's album id; NULL here */
    int hidden;            /* only in a server playlist (a suggestion, a search): not in Albums, Artists or Songs */
    char *genre;           /* the first genre tag; "" (or NULL) when unknown */
} Track;

typedef struct {
    char *title, *artist;
    int year;
    int *tracks, ntracks;  /* indices into Library.tracks, in play order */
    double dur;
    uint32_t key;
    char *art_path;        /* file with embedded art, or a folder image; NULL = draw one */
    int art_embedded;
    int remote;            /* songs only on a server (some or all) */
    int hidden;            /* every song hidden; such albums sit after lib->nalbums */
} Album;

typedef struct {
    char *name;
    int *albums, nalbums;
    int ntracks;
} Artist;

typedef struct {
    char *name;            /* as first seen; tracks group by it trimmed, case ignored */
    int *tracks, ntracks;  /* indices into Library.tracks: by album artist, album, disc, track */
} Genre;

typedef struct {
    char *name, *path;     /* path NULL for Favourites */
    int *tracks, n;        /* indices into Library.tracks; missing files are dropped */
    int favourites;
    char *rid, *kind;      /* a server's playlist (read-only here): its id and kind (liked, playlist, suggestion) */
    char srv[12];          /* the server's key */
    int autok;             /* AUTO_*: a list Sleeve keeps itself (read-only), 0 for the others */
} Playlist;
enum { AUTO_NONE, AUTO_MOST, AUTO_ADDED, AUTO_LONG };   /* most played, recently added, long tracks */
#define AUTO_MAX 100          /* songs in an automatic playlist */
#define AUTO_LONG_SECS 600.0
/* One that can be edited, renamed or deleted here: not a server's, not automatic. */
#define PLAYLIST_OWN(pl) (!(pl)->rid && !(pl)->autok)

typedef struct {
    Track *tracks; int ntracks;       /* sorted by path */
    Album *albums; int nalbums;       /* sorted by title; hidden ones follow, up to nalbums_all */
    int nalbums_all;
    Artist *artists; int nartists;    /* sorted by name */
    int *songs; int nsongs;           /* track indices sorted by title, hidden ones left out */
    Playlist *playlists; int nplaylists; /* [0] is Favourites */
    Genre *genres; int ngenres;       /* sorted by name; hidden tracks and untagged ones left out */
} Library;

typedef void (*ScanProgress)(int found, void *ud);

Library *library_load(ScanProgress cb, void *ud);
void     library_free(Library *lib);
int      library_find(const Library *lib, const char *path);   /* -1 if absent */
int      library_is_fav(const Library *lib, int track);
void     library_toggle_fav(Library *lib, int track);
void     library_refresh_auto(Library *lib);                    /* works the automatic playlists out again */
/* Playlist editing. Each call rewrites the playlist's file. */
int      playlist_create(Library *lib, const char *name);       /* new index, -1 on failure */
void     playlist_add(Library *lib, int pl, const int *tracks, int n);
void     playlist_remove(Library *lib, int pl, int pos);
void     playlist_move(Library *lib, int pl, int from, int to);
int      playlist_delete(Library *lib, int pl);                 /* not Favourites; 0 on success */
const char *track_title(const Track *t);                      /* title, or file name */
const char *track_artist(const Track *t);

/* tags.c */
typedef struct {
    char title[256], artist[256], album[256], albumartist[256];
    char genre[128];       /* the first genre, by name; "" if none */
    int year, track, disc;
    double dur;
    int has_art;
    /* ReplayGain in dB and peaks (linear); has_rg bit 1 track, bit 2 album */
    int has_rg;
    float rg_track, rg_album, rg_tpeak, rg_apeak;
} TagInfo;
int tags_read(const char *path, TagInfo *ti);                  /* 0 on success */
int tags_art(const char *path, uint8_t **data, size_t *len);   /* embedded picture bytes */

/* tags_write.c (included by tags.c): changing them */
enum { TF_TITLE, TF_ARTIST, TF_ALBUM, TF_ALBUMARTIST, TF_GENRE, TF_YEAR, TF_TRACK, TF_DISC, TF_N };
#define TF_CAP 512
typedef struct { char v[TF_N][TF_CAP]; } TagFields;   /* as written: "3/12", "2019-05-01", several artists as "A; B" */
typedef struct {
    const char *v[TF_N];   /* NULL: leave it; "": remove it */
    int art;               /* 0 leave it, 1 put this picture in, 2 remove it */
    const uint8_t *pic;    /* JPEG or PNG */
    size_t npic;
} TagEdit;
int tags_can_edit(const char *path);                           /* by its name; tags_write may still refuse the file */
int tags_fields(const char *path, TagFields *tf);              /* 0 on success */
/* Writes a changed copy beside Sleeve's data, checks it, and puts it in the
 * file's place: the sound is copied as it is, and a failure leaves the old
 * file. step (may be NULL) is told how far along it is, 0..1. */
int tags_write(const char *path, const TagEdit *e, char *err, size_t cap, void (*step)(double));
int tags_main(int argc, char **argv);                          /* sleeve tag */
char *tags_lyrics(const char *path);                            /* embedded lyrics, malloc'd, or NULL */

#endif
