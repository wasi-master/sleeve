#define MA_NO_DEVICE_IO
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_THREADING
#define MINIAUDIO_IMPLEMENTATION
#define STB_VORBIS_HEADER_ONLY
#include "../third_party/stb/stb_vorbis.c"     /* Ogg Vorbis, built into miniaudio */
#include "../third_party/miniaudio/miniaudio.h"
#undef STB_VORBIS_HEADER_ONLY
#include "../third_party/stb/stb_vorbis.c"
#include "../third_party/miniaudio/extras/miniaudio_libopus.c"   /* Opus */
#include "mp4dec.h"                                              /* AAC: m4a, m4b, aac */

#include "common.h"
#include "decode.h"
#include "stream.h"
#include <pthread.h>
#include <strings.h>
#include <unistd.h>

#include <math.h>
#include "mp3index.c"

struct Decoder {
    ma_decoder dec;
    Stream *st;
    char *path;                           /* a file */
    int indexed;                          /* 0 not tried, 1 mi is ready, -1 no use */
    Mp3Index mi;
    ma_dr_mp3_seek_point sp;
};

/* ---------- internet radio: miniaudio reads the stream through a VFS ---------- */

typedef struct { ma_vfs_callbacks cb; Stream *st; long long limit; } StreamVfs;

static ma_result sv_open(ma_vfs *v, const char *p, ma_uint32 mode, ma_vfs_file *f) { *f = ((StreamVfs *)v)->st; return MA_SUCCESS; }
static ma_result sv_close(ma_vfs *v, ma_vfs_file f) { return MA_SUCCESS; }
static ma_result sv_read(ma_vfs *v, ma_vfs_file f, void *dst, size_t n, size_t *got)
{
    Stream *st = f;
    size_t k = 0;
    /* while a decoder is only trying the stream, it may not read on forever
     * looking for a frame it will never find */
    long long limit = ((StreamVfs *)v)->limit;
    if (limit && stream_tell(st) >= limit) { if (got) *got = 0; return MA_AT_END; }
    if (limit && stream_tell(st) + (long long)n > limit) n = (size_t)(limit - stream_tell(st));
    double until = now_ms() + 15000;   /* the decoder can't wait forever: past this the station is gone */
    while (k < n && now_ms() < until) {
        size_t r = stream_read(st, (char *)dst + k, n - k, 500);
        if (!r && stream_dead(st)) break;
        k += r;
    }
    if (got) *got = k;
    return k ? MA_SUCCESS : MA_AT_END;
}
static ma_result sv_seek(ma_vfs *v, ma_vfs_file f, ma_int64 off, ma_seek_origin o)
{
    Stream *st = f;
    /* "where am I" as a seek by 0 means seekable to opusfile, which then
     * wants the end: say no, and it reads the stream as it comes */
    if (o == ma_seek_origin_end || (o == ma_seek_origin_current && off == 0)) return MA_NOT_IMPLEMENTED;
    long long to = o == ma_seek_origin_start ? off : stream_tell(st) + off;
    return stream_seek(st, to) ? MA_BAD_SEEK : MA_SUCCESS;
}
static ma_result sv_tell(ma_vfs *v, ma_vfs_file f, ma_int64 *c) { *c = stream_tell(f); return MA_SUCCESS; }
static ma_result sv_info(ma_vfs *v, ma_vfs_file f, ma_file_info *i) { i->sizeInBytes = 0; return MA_NOT_IMPLEMENTED; }

/* The stream playing now, for the player's status. */
static pthread_mutex_t live_mu = PTHREAD_MUTEX_INITIALIZER;
static Stream *live_;
static char live_err_[200];

void decoder_live_info(DecoderLive *out)
{
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&live_mu);
    if (live_) {
        StreamInfo si;
        stream_info(live_, &si);
        out->live = 1;
        out->buffering = si.buffering;
        snprintf(out->title, sizeof out->title, "%s", si.title);
        snprintf(out->name, sizeof out->name, "%s", si.name);
        snprintf(out->err, sizeof out->err, "%s", si.err);
        out->bitrate = si.bitrate;
        snprintf(out->ctype, sizeof out->ctype, "%s", si.ctype);
    } else snprintf(out->err, sizeof out->err, "%s", live_err_);
    pthread_mutex_unlock(&live_mu);
}

/* Which decoder: what the station says it sends, else a look at the bytes. */
enum { FMT_MP3, FMT_AAC, FMT_OPUS, FMT_VORBIS };
static int stream_format(Stream *st)
{
    StreamInfo si;
    stream_info(st, &si);
    const char *t = si.ctype;
    uint8_t b[4096];
    size_t n = stream_read(st, b, sizeof b, 2000);
    stream_seek(st, 0);
    /* Ogg holds Opus or Vorbis: the first page says which */
    if (n >= 64 && !memcmp(b, "OggS", 4)) return memmem(b, n, "OpusHead", 8) ? FMT_OPUS : FMT_VORBIS;
    if (strstr(t, "aac") || strstr(t, "mp4")) return FMT_AAC;
    if (strstr(t, "opus")) return FMT_OPUS;
    if (strstr(t, "ogg") || strstr(t, "vorbis")) return FMT_VORBIS;
    if (strstr(t, "mpeg") || strstr(t, "mp3")) return FMT_MP3;
    int adts = 0, mp3 = 0;
    for (size_t i = 0; i + 4 < n; i++) {
        if (b[i] == 0xFF && (b[i + 1] & 0xF6) == 0xF0) adts++;
        else if (b[i] == 0xFF && (b[i + 1] & 0xE0) == 0xE0 && (b[i + 1] & 0x06)) mp3++;
    }
    return adts > mp3 ? FMT_AAC : FMT_MP3;
}

static Decoder *open_stream(const char *url, volatile int *cancel, char *err, int cap)
{
    Stream *st = stream_open(url, cancel, err, cap);
    if (!st) {
        pthread_mutex_lock(&live_mu);
        snprintf(live_err_, sizeof live_err_, "%s", err);
        pthread_mutex_unlock(&live_mu);
        return NULL;
    }
    Decoder *d = xcalloc(1, sizeof *d);
    static StreamVfs vfs;
    static ma_decoding_backend_vtable *custom[2];
    vfs.cb = (ma_vfs_callbacks){ sv_open, NULL, sv_close, sv_read, NULL, sv_seek, sv_tell, sv_info };
    vfs.st = st;
    vfs.limit = 0;
    int fmt = stream_format(st);
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, OUT_CH, OUT_RATE);
    /* One decoder only: naming a format stops miniaudio trying the rest, the
     * MP3 one above all, which would read an endless stream looking for a frame.
     * Custom backends can't be named that way; if one fails, miniaudio tries
     * the built-in ones, and the read limit below keeps that short. */
    if (fmt == FMT_MP3) cfg.encodingFormat = ma_encoding_format_mp3;
    else if (fmt == FMT_VORBIS) cfg.encodingFormat = ma_encoding_format_vorbis;
    else {
        custom[0] = fmt == FMT_OPUS ? ma_decoding_backend_libopus : mp4dec_backend;
        cfg.ppCustomBackendVTables = custom;
        cfg.customBackendCount = 1;
    }
    vfs.limit = stream_tell(st) + (384 << 10);
    ma_result r = ma_decoder_init_vfs((ma_vfs *)&vfs, "stream", &cfg, &d->dec);
    vfs.limit = 0;
    if (r != MA_SUCCESS) {
        logmsg("decode: can't read the stream %s (format %d): %s", url, fmt, ma_result_description(r));
        snprintf(err, (size_t)cap, "Sleeve can't play this station's format");
        pthread_mutex_lock(&live_mu);
        snprintf(live_err_, sizeof live_err_, "%s", err);
        pthread_mutex_unlock(&live_mu);
        stream_close(st);
        free(d);
        return NULL;
    }
    d->st = st;
    pthread_mutex_lock(&live_mu);
    live_ = st;
    live_err_[0] = 0;
    pthread_mutex_unlock(&live_mu);
    logmsg("decode: playing stream %s (format %d)", url, fmt);
    return d;
}

int decoder_is_live(Decoder *d) { return d && d->st; }

Decoder *decoder_open_ex(const char *path, volatile int *cancel, char *err, int cap)
{
    if (is_stream_url(path)) return open_stream(path, cancel, err, cap);
    if (err) snprintf(err, (size_t)cap, "Can't play that file");
    return decoder_open(path);
}

Decoder *decoder_open(const char *path)
{
    if (is_stream_url(path)) { char err[200]; return open_stream(path, NULL, err, sizeof err); }
    Decoder *d = xcalloc(1, sizeof *d);
    static ma_decoding_backend_vtable *custom[2];
    custom[0] = ma_decoding_backend_libopus;
    custom[1] = mp4dec_backend;
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_s16, OUT_CH, OUT_RATE);
    cfg.ppCustomBackendVTables = custom;
    cfg.customBackendCount = 2;
    ma_result r = ma_decoder_init_file(path, &cfg, &d->dec);
    if (r != MA_SUCCESS) {
        logmsg("decode: cannot open %s: %s", path, ma_result_description(r));
        free(d);
        return NULL;
    }
    d->path = xstrdup(path);
    return d;
}

long decoder_read(Decoder *d, int16_t *pcm, long frames)
{
    if (d->st && stream_avail(d->st) < 12288 && !stream_dead(d->st)) {
        /* not enough to decode a block without waiting: let the player look up */
        usleep(40000);
        if (stream_avail(d->st) < 12288) return DEC_WAIT;
    }
    ma_uint64 got = 0;
    ma_result r = ma_decoder_read_pcm_frames(&d->dec, pcm, (ma_uint64)frames, &got);
    if (got > 0) return (long)got;
    return (r == MA_SUCCESS || r == MA_AT_END) ? 0 : -1;
}

/* miniaudio's MP3 decoder, when that's what plays the file, with its index ready. */
static ma_dr_mp3 *mp3_indexed(Decoder *d)
{
    if (!d->path || d->dec.pBackendVTable != &g_ma_decoding_backend_vtable_mp3) return NULL;
    ma_dr_mp3 *m = &((ma_mp3 *)d->dec.pBackend)->dr;
    if (!d->indexed) {
        d->indexed = -1;
        if (!mi_get(d->path, m->streamStartOffset, m->streamLength, &d->mi)) {
            if (d->mi.rate == (int)m->sampleRate) d->indexed = 1;
            else { free(d->mi.off); d->mi.off = NULL; }
        }
    }
    return d->indexed == 1 ? m : NULL;
}

/* Points miniaudio at a frame shortly before the one wanted: it decodes and
 * drops the first few, which fills the bit reservoir. */
#define MP3_LEAD 12
static void mp3_aim(Decoder *d, ma_dr_mp3 *m, double seconds)
{
    const Mp3Index *x = &d->mi;
    uint64_t want = (uint64_t)(seconds * x->rate) + m->delayInPCMFrames;
    uint32_t f = (uint32_t)MIN(want / x->spf, (uint64_t)x->nframes - 1);
    ma_dr_mp3_bind_seek_table(m, 0, NULL);
    if (f < 2 * MP3_LEAD) return;         /* near the start: just decode up to it */
    f -= MP3_LEAD;
    uint64_t pos;
    if (x->frame_bytes > 0) {
        int fd = open(d->path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return;
        pos = 0;
        for (int back = 0; back < 8 && !pos && f > 0; back++, f--) if ((pos = mi_cbr_pos(fd, x, f))) break;
        close(fd);
        if (!pos) return;
    } else {
        f -= f % MI_STEP;
        pos = x->base + x->off[f / MI_STEP];
    }
    d->sp.seekPosInBytes = pos;
    d->sp.pcmFrameIndex = (uint64_t)(f + MP3_LEAD) * x->spf;
    d->sp.mp3FramesToDiscard = MP3_LEAD;
    d->sp.pcmFramesToDiscard = 0;
    ma_dr_mp3_bind_seek_table(m, 1, &d->sp);
}

int decoder_seek(Decoder *d, double seconds)
{
    if (d->st) return -1;
    if (seconds < 0) seconds = 0;
    ma_dr_mp3 *m = seconds > 20 ? mp3_indexed(d) : NULL;
    if (m) mp3_aim(d, m, seconds);
    return ma_decoder_seek_to_pcm_frame(&d->dec, (ma_uint64)(seconds * OUT_RATE)) == MA_SUCCESS ? 0 : -1;
}

double decoder_length(Decoder *d)
{
    if (d->st) return 0;   /* live: no end */
    ma_uint64 n = 0;
    if (d->path && d->dec.pBackendVTable == &g_ma_decoding_backend_vtable_mp3) {
        /* no length in the file: the index knows it, without reading it all again */
        ma_dr_mp3 *m = &((ma_mp3 *)d->dec.pBackend)->dr;
        if (m->totalPCMFrameCount == MA_UINT64_MAX && mp3_indexed(d)) return (double)d->mi.nframes * d->mi.spf / d->mi.rate;
    }
    if (ma_decoder_get_length_in_pcm_frames(&d->dec, &n) != MA_SUCCESS) return 0;
    return (double)n / OUT_RATE;
}

void decoder_close(Decoder *d)
{
    if (!d) return;
    if (d->st) {
        pthread_mutex_lock(&live_mu);
        if (live_ == d->st) live_ = NULL;
        pthread_mutex_unlock(&live_mu);
    }
    ma_decoder_uninit(&d->dec);
    stream_close(d->st);
    free(d->mi.off);
    free(d->path);
    free(d);
}

double decode_duration(const char *path)
{
    Decoder *d = decoder_open(path);
    if (!d) return 0;
    double s = decoder_length(d);
    decoder_close(d);
    return s;
}
