/* Media servers: Jellyfin, Emby, Plex, Subsonic (Navidrome and friends) and
 * Sleeve Helper. Sleeve browses a server's catalogue; songs are fetched into
 * the local cache as they play, and chosen playlists can be downloaded into
 * the music folder to play offline. */
#ifndef SLEEVE_REMOTE_H
#define SLEEVE_REMOTE_H

enum { SRV_JELLYFIN, SRV_EMBY, SRV_PLEX, SRV_SUBSONIC, SRV_HELPER, SRV_NTYPES };
/* Sleeve Helper speaks Subsonic, plus its own calls for pairing, preparing songs and status. */
#define IS_SUB(s) ((s)->type == SRV_SUBSONIC || (s)->type == SRV_HELPER)
extern const char *const srv_type_names[SRV_NTYPES];

#define MAX_SERVERS 8

typedef struct {
    int type;
    char name[96];
    char url[256];      /* base address; for Plex the chosen connection */
    char user[96];
    char token[160];    /* Jellyfin/Emby access token; Subsonic md5(password+salt); Plex server token */
    char uid[96];       /* Jellyfin/Emby user id; Plex music section key; the helper's own id */
    char salt[24];      /* Subsonic; for Plex, which server this is */
    char key[12];       /* kept from before it moved to another address; empty: worked out from url and user */
    char away[200];     /* a home helper's https address, for when the Kindle is somewhere else */
    int off;            /* switched off: its songs leave the library, nothing syncs */
    int rate;           /* kbps to ask for, 0 for the original file (not Plex or the helper) */
    int every;          /* hours between syncs: 0 for the usual, -1 only by hand */
    char lib[80];       /* Jellyfin/Emby/Subsonic: one music library only; empty: all */
    char libname[96];
    char dir[96];       /* its folder in the music folder, when the name has changed since */
} Server;

typedef struct {
    char id[80], title[200], artist[160], cover[200];
    int year, ntracks;
} RAlbum;

typedef struct {
    char id[80], title[200], artist[160], ext[8], src[320];
    int track, disc, transcode, playable;
    double dur;
} RTrack;

int  servers_load(Server *s, int max);
void remote_server_key(const Server *s, char out[12]);   /* stable short id: paths are srv:<key>/<track id> */
int  servers_save(const Server *s, int n);
int  servers_on(Server *s, int n);   /* drops the switched-off ones; returns how many are left */

int  remote_init(void);   /* loads libcurl; 0 when servers can be used */

/* Blocking calls, for the worker threads below and the command line. */
int remote_login(Server *s, const char *password, char *err, int cap);
int remote_check(Server *s, char *err, int cap);   /* 0 if the saved sign-in works at this address */
typedef struct { char id[80], name[96]; } RLib;
#define MAX_LIBS 11
int remote_libs(const Server *s, RLib *out, int max, char *err, int cap);   /* its music libraries; -1 on error */
int remote_albums(const Server *s, const char *query, int offset, int count, RAlbum *out, int *n, int *total,
                  char *err, int cap);
int remote_tracks(const Server *s, const RAlbum *al, RTrack *out, int max, int *n, char *err, int cap);
int remote_plex_pin(char *code, int code_cap, long long *pin_id, char *err, int cap);
int remote_plex_claim(long long pin_id, Server *out, char *err, int cap);   /* 1 done, 0 not yet, -1 error */
void remote_album_dir(const Server *s, const RAlbum *al, char *out, int cap);
int  remote_album_state(const Server *s, const RAlbum *al);   /* 0 not here, 1 partly, 2 downloaded */

/* ---- the catalogue: every server song, kept on the Kindle so the library
 * lists them with Wi-Fi off. DATA_DIR/remote/<key>.tsv, one song a line:
 * id album-id cover title artist album albumartist year track disc dur genre
 * (older files stop at dur; the genre is then empty) */
#define REMOTE_DIR DATA_DIR "/remote"
int  remote_sync(const Server *s, volatile int *cancel, void (*progress)(int phase, int done, int total),
                 char *err, int cap);
void remote_cover_path(const char *key, const char *album_id, char *out, int cap);
int  remote_parse_path(const char *path, char key[12], char *id, int idcap);   /* 0 if a srv: path */
int  remote_server_for(const char *key, Server *out);                         /* 0 when found */

/* Playing: server songs are fetched into REMOTE_DIR/cache first. */
int  remote_cached(const char *path, char *out, int cap);                 /* 1 if the file is here */
int  remote_fetch(const char *path, char *out, int cap, volatile int *cancel, volatile int *pct,
                  char *err, int errcap);                                 /* 0 with out = local file */
void remote_cache_trim(long long keep_bytes);

typedef struct { int running, phase, done, total, finished; char name[96], err[200], note[160]; } SyncStatus;   /* phase 2: a helper syncing its services */
void sync_start(const Server *s);     /* queue a catalogue refresh; a helper syncs its services first */
void sync_quiet(const Server *s);     /* the same, but a helper only hands over what it has */
void sync_status(SyncStatus *out);

/* ---- background work: one browse request at a time, plus a download queue ---- */

enum { RQ_NONE, RQ_LOGIN, RQ_ALBUMS, RQ_TRACKS, RQ_PLEX_PIN, RQ_PLEX_WAIT, RQ_DISCOVER, RQ_PAIR,
       RQ_FIND, RQ_LINK, RQ_CHECK, RQ_LIBS, RQ_OPTS };   /* RQ_FIND becomes RQ_LINK when the helper wants its owner to say yes in a browser */

/* ---- Sleeve Helper: found on the Wi-Fi by a UDP broadcast, paired with a
 * six-digit code from its settings page. */
typedef struct { char name[96], url[256], version[24], id[40], away[200]; int link; } HelperFound;   /* link: no code, a browser */
#define MAX_FOUND 8
int remote_helper_discover(HelperFound *out, int max, int wait_ms);
int remote_helper_pair(const char *url, const char *code, Server *out, char *err, int cap);
void remote_helper_hello(const char *url);   /* shows the code on the computer */
/* The helper at an address somebody typed: a name on the internet (https), or
 * a computer at home (port 4540 unless given). */
int remote_helper_find(const char *typed, HelperFound *out, char *err, int cap);
/* A helper on the internet has accounts: the Kindle shows a code, its owner
 * opens the page and says yes, and the poll then brings the sign-in. */
typedef struct { char code[16], page[200], open[300], poll[120]; int expires, interval; } LinkCode;
int remote_helper_link_start(const HelperFound *h, LinkCode *out, char *err, int cap);
int remote_helper_link_poll(const HelperFound *h, const LinkCode *c, Server *out, char *err, int cap);   /* 1 done, 0 not yet, -1 no */
/* The Kindle version of the helper (helper/run.sh beside bin/), for people
 * without a computer: started when needed, on 127.0.0.1 only. */
int  local_helper_installed(void);
int  local_helper_is(const Server *s);
int  local_helper_ensure(int wait_ms);    /* 0 once it answers */
void local_helper_stop(void);
int  local_helper_pair(Server *out, char *err, int cap);
/* Lets a phone or computer on the Wi-Fi open the helper's settings (to sign
 * in): starts it, opens its port in the firewall, and gives the address with
 * the key the helper made for this run. Off again closes the port. */
typedef struct { int busy, ok; char url[160], err[200]; } PhoneShare;
void local_helper_share(int on);
void local_helper_share_status(PhoneShare *out);

/* What a helper is up to, for the servers screen. Asking registers interest:
 * a background thread refreshes it every few seconds while anyone asks. */
typedef struct {
    int ok;                      /* 0 until the first answer */
    int offline;                 /* err is about the Kindle's Wi-Fi, not the helper */
    int songs, ready, syncing, waiting, active, failed;
    char sync_text[120], current[200], stage[40], err[300];
} HelperStatus;
void helper_status(const Server *s, HelperStatus *out);
int  helper_sync_now(const Server *s, char *err, int cap);

/* The helper's own settings, as far as it lets a Kindle change them. */
typedef struct { char key[32], label[64], sub[96]; int on; } HelperOpt;
typedef struct { HelperOpt opt[10]; int n, hours, can_stop; char services[200]; } HelperOpts;
int  helper_opts(const Server *s, const char *key, int value, HelperOpts *out, char *err, int cap);   /* key NULL: only ask */

/* While a helper song is being got ready on the computer, what it says
 * ("Cutting out the non-music parts"); empty otherwise. */
void remote_fetch_note(char *out, int cap);

/* Server playlists (helpers only, for now): DATA_DIR/remote/<key>.lists,
 * "L\t<id>\t<name>\t<kind>\t<source>" then one "\t<song id>" line per song.
 * Songs that aren't in the library (suggestions, searches) are in
 * <key>.extra.tsv, laid out like the catalogue. */
int  remote_keep(const char *key, const char *playlist_id, int set);   /* set: -1 asks, 0 off, 1 on */
void download_playlist(const Server *s, const char *playlist_id, const char *name);
void remote_keep_refresh(const Server *s);     /* queue kept playlists' missing songs */

/* Internet search and song radio, through the first Sleeve Helper set up.
 * The songs found go into <key>.found.tsv (the newest 400, hidden like
 * .extra.tsv), so after a library reload they play like any server song. */
enum { ON_SEARCH = 1, ON_RADIO };
typedef struct {
    int busy, ok, gen, kind;      /* gen counts finished requests */
    char what[200];               /* the words searched, or the song the radio is from */
    char err[200];
    int n;                        /* songs found */
} OnlineStatus;
int  online_helper(void);  /* 0 when a helper is set up */
/* search: q = the words. radio: id = the song's helper id if it has one,
 * else q = "artist title" for the helper to look up. */
/* id: "<server key>/<song id>" for a song on a server, or NULL */
void online_start(int kind, const char *id, const char *q, const char *what);
void online_status(OnlineStatus *o);
int  online_results(char (*paths)[300], int max);   /* srv: paths, best first */
typedef struct {
    int kind, busy, ok, gen;      /* gen counts finished requests */
    char err[200];
    Server srv;                   /* RQ_LOGIN / RQ_PLEX_WAIT result */
    RAlbum *albums; int nalbums, total, offset;
    char akey[400];               /* which list the albums are: url|query|offset */
    RTrack *tracks; int ntracks;
    char tkey[400];               /* url|album id the tracks belong to */
    char pin[16];
    HelperFound found[MAX_FOUND]; int nfound;   /* RQ_DISCOVER */
    HelperFound at;               /* RQ_FIND */
    LinkCode link;                /* RQ_LINK */
    RLib libs[MAX_LIBS]; int nlibs;   /* RQ_LIBS */
    HelperOpts opts; char okey[12];   /* RQ_OPTS, and the key of the server they are from */
} Browse;

void browse_login(const Server *s, const char *password);
void browse_albums(const Server *s, const char *query, int offset, int count);
void browse_tracks(const Server *s, const RAlbum *al);
void browse_plex(void);           /* gets a code, then waits until it is linked */
void browse_discover(void);       /* looks for Sleeve Helpers on the Wi-Fi */
void browse_pair(const char *url, const char *code);
void browse_find(const char *address);
void browse_check(const Server *s);
void browse_libs(const Server *s);
void browse_opts(const Server *s, const char *key, int value);
void browse_cancel(void);
void browse_lock(Browse **b);     /* read the state; unlock straight after */
void browse_unlock(void);

typedef struct {
    int queued;                   /* albums waiting, the current one included */
    char album[200];
    int track, ntracks, skipped, failed;
    long long bytes, total;
    int finished;                 /* counts albums completed, for library reloads */
    char note[160];               /* a helper getting the song ready */
    char err[200];
} DownloadStatus;

void download_album(const Server *s, const RAlbum *al);
int  download_queued(const Server *s, const RAlbum *al);
void download_status(DownloadStatus *out);
void download_stop(void);         /* on exit: drop the queue, abort the current file */

#endif
