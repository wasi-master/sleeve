/* Audio decoding through miniaudio: always S16, stereo, 44.1 kHz. */
#ifndef SLEEVE_DECODE_H
#define SLEEVE_DECODE_H

#include <stdint.h>

#define OUT_RATE 44100
#define OUT_CH   2

typedef struct Decoder Decoder;

Decoder *decoder_open(const char *path);
/* The same, for anything: a file, or an http(s) radio stream, which connects
 * first (stopping early if *cancel is set). err says why it failed. */
Decoder *decoder_open_ex(const char *path, volatile int *cancel, char *err, int cap);
#define DEC_WAIT (-2)   /* decoder_read: a radio is buffering, ask again */
int      decoder_is_live(Decoder *d);

/* The radio station playing (or the last one that failed to). */
typedef struct {
    int live, buffering, bitrate;
    char title[300], name[160], err[200], ctype[64];
} DecoderLive;
void     decoder_live_info(DecoderLive *out);
long     decoder_read(Decoder *d, int16_t *pcm, long frames);  /* 0 at end, <0 on error */
int      decoder_seek(Decoder *d, double seconds);
double   decoder_length(Decoder *d);                           /* seconds, 0 if unknown */
void     decoder_close(Decoder *d);
double   decode_duration(const char *path);

#endif
