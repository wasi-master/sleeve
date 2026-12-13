/* How often each song was played, for the automatic playlists. The player
 * appends to PLAYS_FILE; the UI only reads it. */
#ifndef SLEEVE_PLAYS_H
#define SLEEVE_PLAYS_H

#define PLAYS_FILE DATA_DIR "/plays.tsv"   /* "count<tab>last played<tab>path"; a song can have several lines */

typedef struct { char *path; int count; long last; } PlayCount;

int  plays_load(PlayCount **out);   /* one entry a song, sorted by path; free with plays_free */
void plays_free(PlayCount *p, int n);
void plays_compact(void);           /* folds the lines together once the file has grown */
/* Call often with what is playing (NULL when nothing). Counts a song once
 * half of it, or four minutes, has been heard; seeking doesn't add time. */
void plays_tick(const char *path, int playing, double dur);

#endif
