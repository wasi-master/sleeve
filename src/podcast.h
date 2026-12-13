/* Podcasts: RSS feeds, kept on the Kindle so the lists work with Wi-Fi off.
 * Episodes play as "pod:<feed key>/<episode id>" paths; the player downloads
 * one before it plays, into DATA_DIR/podcasts/dl. */
#ifndef SLEEVE_PODCAST_H
#define SLEEVE_PODCAST_H

#define POD_DIR DATA_DIR "/podcasts"

typedef struct {
    char key[12], url[512], title[200], author[160], image[512];
    long added, checked, latest;     /* subscribed, last looked at, newest episode (unix time) */
    int nep;                         /* episodes known */
} PodFeed;

typedef struct {
    char id[20];
    long date;                       /* published, unix time; 0 if unknown */
    int dur;                         /* seconds, as the feed says; 0 if unknown */
    long long size;
    char title[240], url[700], ext[8], desc[700];
} PodEp;

int  pod_feeds(PodFeed **out);                     /* newest episode first; malloc'd */
int  pod_feed(const char *key, PodFeed *out);      /* 0 when found */
int  pod_episodes(const char *key, PodEp **out);   /* newest first; malloc'd */
int  pod_lookup(const char *path, PodFeed *f, PodEp *e);   /* 0 when the episode is known */

/* Blocking: fetch the feed and write it down. pod_subscribe fills key. */
int  pod_subscribe(const char *url, char key[12], char *err, int cap);
int  pod_refresh(const char *key, char *err, int cap);     /* new episodes found, or -1 */
void pod_unsubscribe(const char *key);                     /* downloads go too */
int  pod_opml(const char *xml, char (**urls)[512]);        /* feed addresses in an OPML export */

/* Episode paths */
int  pod_is_path(const char *p);
int  pod_parse_path(const char *path, char key[12], char id[20]);   /* 0 if a pod: path */
void pod_path(const char *key, const char *id, char *out, int cap);
int  pod_downloaded(const char *path, char *file, int cap);        /* 1 when the file is here */
int  pod_fetch(const char *path, char *file, int cap, volatile int *cancel, volatile int *pct, char *err, int errcap);
void pod_remove_download(const char *path);
int  pod_played(const char *path);
void pod_set_played(const char *path, int on);
void pod_cover(const char *key, char *out, int cap);       /* the show's picture, once fetched */
long long pod_storage(void);                               /* bytes of downloaded episodes */
void pod_clear_downloads(void);
int  pod_unplayed_new(const PodFeed *f);                   /* unplayed episodes out since subscribing */

/* ---- background work for the screens: one job at a time, plus downloads ---- */
enum { PJ_NONE, PJ_SEARCH, PJ_TOP, PJ_SUBSCRIBE, PJ_REFRESH };
typedef struct { char title[200], author[160], url[512], genre[64]; int count; } PodHit;
typedef struct {
    int busy, kind, gen, ok;          /* gen counts finished jobs */
    int nnew;                         /* PJ_REFRESH: episodes found */
    char err[200], what[200];
    char key[12];                     /* PJ_SUBSCRIBE: the new feed */
    PodHit *hits; int nhits;          /* PJ_SEARCH, PJ_TOP */
    /* downloads */
    int dl_queued, dl_pct, dl_gen;    /* dl_gen counts finished downloads */
    char dl_path[64], dl_err[200];
} PodStatus;
void pod_search(const char *term);    /* "" asks for the most popular shows */
void pod_job_subscribe(const char *url, const char *title);
void pod_job_refresh(int force);      /* every feed, unless checked lately; downloads the newest if set to */
void pod_job_download(const char *path);
int  pod_job_downloading(const char *path);   /* queued or under way */
void pod_status_lock(PodStatus **s);
void pod_status_unlock(void);
void pod_stop(void);                  /* on exit: drop queued downloads */

#endif
