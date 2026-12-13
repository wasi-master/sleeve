/* Internet radio stations: the ones you keep, and a search of the free
 * radio-browser.info directory. A station plays by its stream address. */
#ifndef SLEEVE_RADIO_H
#define SLEEVE_RADIO_H

#define RADIO_DIR DATA_DIR "/radio"

typedef struct {
    char name[160], url[600], logo[400], tags[200], country[64], codec[16], uuid[48];
    int bitrate;
} Station;

int  radio_saved(Station **out);                  /* in the order kept; malloc'd */
int  radio_find(const char *url, Station *out);   /* 0 when it's one of yours */
int  radio_save(const Station *s);                /* 0 on success; keeps one per address */
void radio_remove(const char *url);
void radio_logo(const char *url, char *out, int cap);   /* the logo file, once fetched */
void radio_fetch_logo(const Station *s);          /* blocking */
void radio_describe(const Station *s, char *out, int cap);   /* "Jazz, smooth jazz · MP3 128k" */

/* Search, one request at a time, on its own thread. */
enum { RQ_RADIO_POPULAR = 1, RQ_RADIO_TAG, RQ_RADIO_NAME, RQ_RADIO_LOCAL };
typedef struct {
    int busy, kind, gen, ok;
    char what[120], err[200];
    Station *hits; int nhits;
} RadioStatus;
void radio_search(int kind, const char *what);
void radio_status_lock(RadioStatus **s);
void radio_status_unlock(void);

#endif
