/*
 * pcmdec: decode an audio file to raw S16LE, 44.1 kHz, stereo on stdout.
 *
 * Spike for the Kindle audio path. Pipe the output into GStreamer:
 *   ./pcmdec song.mp3 | gst-launch-1.0 fdsrc fd=0 \
 *     ! audio/x-raw,format=S16LE,layout=interleaved,rate=44100,channels=2 \
 *     ! queue ! mixersink
 */
#define MA_NO_DEVICE_IO
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MINIAUDIO_IMPLEMENTATION
#include "../../third_party/miniaudio/miniaudio.h"

#include <stdio.h>
#include <stdlib.h>

#define FRAMES_PER_CHUNK 4096

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <file> [start_seconds]\n", argv[0]);
        return 2;
    }

    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, 2, 44100);
    ma_decoder dec;
    ma_result r = ma_decoder_init_file(argv[1], &cfg, &dec);
    if (r != MA_SUCCESS) {
        fprintf(stderr, "pcmdec: cannot open %s: %s\n", argv[1], ma_result_description(r));
        return 1;
    }

    if (argc > 2) {
        ma_uint64 start = (ma_uint64)(atof(argv[2]) * 44100.0);
        ma_decoder_seek_to_pcm_frame(&dec, start);
    }

    ma_uint64 total = 0;
    ma_decoder_get_length_in_pcm_frames(&dec, &total);
    fprintf(stderr, "pcmdec: %s, %.1f s\n", argv[1], (double)total / 44100.0);

    static ma_int16 buf[FRAMES_PER_CHUNK * 2];
    for (;;) {
        ma_uint64 got = 0;
        r = ma_decoder_read_pcm_frames(&dec, buf, FRAMES_PER_CHUNK, &got);
        if (got > 0 && fwrite(buf, sizeof(ma_int16) * 2, (size_t)got, stdout) != got)
            break; /* reader went away */
        if (r != MA_SUCCESS || got < FRAMES_PER_CHUNK)
            break;
    }

    fflush(stdout);
    ma_decoder_uninit(&dec);
    return 0;
}
