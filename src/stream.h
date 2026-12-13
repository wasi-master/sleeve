/* Internet radio: an HTTP audio stream read into a buffer by its own thread.
 * Follows .pls, .m3u/.m3u8, .asx and .xspf playlists (by extension, content
 * type or sniffed body), takes Shoutcast/Icecast song titles out of the
 * audio, and reconnects when the station drops the line. */
#ifndef SLEEVE_STREAM_H
#define SLEEVE_STREAM_H

#include <stddef.h>

typedef struct Stream Stream;

int     is_stream_url(const char *path);   /* http:// or https:// */
/* Connects and waits until the first audio arrives. NULL with err filled
 * when that fails or *cancel is set. */
Stream *stream_open(const char *url, volatile int *cancel, char *err, int cap);
void    stream_close(Stream *s);
/* Up to n bytes; waits at most wait_ms for some. 0: nothing yet, or the end. */
size_t  stream_read(Stream *s, void *buf, size_t n, int wait_ms);
size_t  stream_avail(Stream *s);           /* bytes buffered ahead of the reader */
int     stream_dead(Stream *s);            /* stopped for good: nothing more will come */
long long stream_tell(Stream *s);
int     stream_seek(Stream *s, long long pos);   /* only inside what is still buffered; 0 on success */

typedef struct {
    char title[300];      /* the song now, as the station says ("Artist - Title"), or "" */
    char name[160];       /* the station's own name (icy-name) */
    char ctype[64];       /* content type: audio/mpeg, audio/aac, application/ogg... */
    int bitrate;          /* kbit/s, 0 if not said */
    int buffering;        /* waiting for audio */
    char err[200];        /* why it stopped */
} StreamInfo;
void    stream_info(Stream *s, StreamInfo *out);

#endif
