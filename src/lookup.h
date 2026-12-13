/* Covers and lyrics from the internet for music that has none: covers from
 * Apple's catalogue, lyrics from LRCLIB. What is found goes in FOUND_DIR; the
 * music folder is never written to. Only artist, album, title and length are
 * sent. Looking happens on a thread of its own, one thing at a time. */
#ifndef SLEEVE_LOOKUP_H
#define SLEEVE_LOOKUP_H

#include <stdint.h>

#define FOUND_DIR DATA_DIR "/found"

enum { LOOK_COVER, LOOK_LYRICS };
enum { LOOK_FOUND, LOOK_NONE, LOOK_FAILED };
typedef struct {
    int kind, result, asked;   /* asked: someone tapped for it, so say how it went */
    uint32_t key;              /* the album's, for covers */
    char path[1024];           /* the song's, for lyrics */
    char name[200], err[200];
} LookDone;

void lookup_cover(uint32_t key, const char *artist, const char *album, int asked);
void lookup_lyrics(const char *path, const char *artist, const char *title, const char *album, double dur, int asked);
int  lookup_next(LookDone *out);      /* 1 and the next finished one */
int  lookup_waiting(void);            /* how many are still to do */
int  lookup_resting(void);            /* the network failed lately: don't ask on your own */
void lookup_stop(void);

void lookup_cover_path(uint32_t key, char *out, int cap);
void lookup_lyrics_path(const char *path, char *out, int cap);
int  lookup_missed(const char *file);   /* looked for within the last month, and not there */

/* 0 no match, 1 the same but for an edition or a featured artist, 2 the same. */
int  lookup_match(const char *a, const char *b);

#endif
