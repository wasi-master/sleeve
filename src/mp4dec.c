/* AAC in MP4 (.m4a, .m4b) and raw ADTS (.aac) as a miniaudio decoding
 * backend: minimp4 demuxes (random access, so seeking is instant even in long
 * audiobooks), libfaad3 from FAAC 3 decodes to interleaved s16. */
#define MINIMP4_IMPLEMENTATION
#include "../third_party/minimp4/minimp4.h"
#include "../third_party/miniaudio/miniaudio.h"
#include <faad3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "mp4dec.h"

typedef struct {
    ma_data_source_base ds;
    FILE *f;
    MP4D_demux_t mp4;
    int track;                 /* -1 for raw ADTS */
    int opened;                /* MP4D_open succeeded */
    unsigned nsamp, next;      /* MP4: sample count, next sample to decode */
    unsigned timescale;
    faad_decoder *h;
    faad_stream_info info;
    int16_t *out; uint32_t out_cap;
    ma_uint32 rate, ch;          /* ch is always 2 */
    int16_t *pcm; unsigned pcm_frames, pcm_pos;   /* current decoded block */
    ma_uint64 cursor, length, skip;
    uint8_t *pkt; size_t pkt_cap;
    /* ADTS */
    uint8_t *adts; size_t adts_len, adts_pos;
    /* ADTS read as it arrives (internet radio): adts is a window refilled from onRead */
    ma_read_proc on_read; void *rud;
    int streaming, eof;
} Mp4;

#define WIN (64 << 10)

/* Keep at least 8 KB ahead in the window, and stand on a frame header. */
static void stream_fill(Mp4 *m)
{
    if (m->adts_len - m->adts_pos < 8192 && !m->eof) {
        memmove(m->adts, m->adts + m->adts_pos, m->adts_len - m->adts_pos);
        m->adts_len -= m->adts_pos;
        m->adts_pos = 0;
        while (m->adts_len < WIN / 2 && !m->eof) {
            size_t got = 0;
            m->on_read(m->rud, m->adts + m->adts_len, WIN - m->adts_len, &got);
            if (!got) m->eof = 1;
            m->adts_len += got;
        }
    }
    /* a radio joins mid-frame and drops bytes now and then: find the next header
     * whose length leads to another header */
    while (m->adts_pos + 9 <= m->adts_len) {
        const uint8_t *a = m->adts + m->adts_pos;
        if (a[0] == 0xFF && (a[1] & 0xF6) == 0xF0) {
            size_t fl = (size_t)(a[3] & 3) << 11 | (size_t)a[4] << 3 | a[5] >> 5;
            if (fl >= 7 && (m->adts_pos + fl + 2 > m->adts_len ||
                            (a[fl] == 0xFF && (a[fl + 1] & 0xF6) == 0xF0))) return;
        }
        m->adts_pos++;
    }
}

static int rd(int64_t off, void *buf, size_t n, void *tok)
{
    FILE *f = tok;
    if (fseeko(f, off, SEEK_SET)) return 1;
    return fread(buf, 1, n, f) != n;
}

static int fill_block(Mp4 *m)   /* decode one more AAC frame; 0 at end */
{
    for (int tries = 0; tries < 64; tries++) {
        const uint8_t *in; uint32_t in_n;
        if (m->track >= 0) {
            if (m->next >= m->nsamp) return 0;
            unsigned bytes = 0, dts, pts, dur;
            MP4D_file_offset_t off = MP4D_frame_offset(&m->mp4, m->track, m->next++, &bytes, &dts, &pts, &dur, NULL);
            if (!bytes) continue;
            if (bytes > m->pkt_cap) { m->pkt_cap = bytes * 2; m->pkt = realloc(m->pkt, m->pkt_cap); }
            if (rd(off, m->pkt, bytes, m->f)) return 0;
            in = m->pkt; in_n = bytes;
        } else {
            if (m->streaming) stream_fill(m);
            if (m->adts_pos + 7 > m->adts_len) return 0;
            in = m->adts + m->adts_pos; in_n = (uint32_t)(m->adts_len - m->adts_pos);
        }
        uint32_t used = 0, wrote = 0, flags = 0;
        faad_status st = faad_decode_frame(m->h, in, in_n, &used, m->out, m->out_cap, &wrote, &flags);
        if (m->track < 0) {
            if (!used) return 0;
            m->adts_pos += used;
        }
        if (flags & FAAD_FRAME_FORMAT_CHANGED) {
            m->info.struct_size = sizeof m->info;
            faad_decoder_get_info(m->h, &m->info);
        }
        if (st != FAAD_OK || !wrote || !m->info.channels) continue;
        unsigned ich = m->info.channels;
        unsigned frames = wrote / (ich * sizeof(int16_t));
        int16_t *s = m->out;
        if (ich == 1)        /* mono: widen in place, back to front */
            for (unsigned i = frames; i-- > 0;) s[2 * i] = s[2 * i + 1] = s[i];
        else if (ich > 2)    /* the stereo downmix should prevent this; keep the front pair */
            for (unsigned i = 0; i < frames; i++) { s[2 * i] = s[i * ich]; s[2 * i + 1] = s[i * ich + 1]; }
        m->pcm = m->out;
        m->pcm_frames = frames;
        m->pcm_pos = 0;
        return 1;
    }
    return 0;
}

static ma_result ds_read(ma_data_source *ds, void *out, ma_uint64 want, ma_uint64 *got)
{
    Mp4 *m = (Mp4 *)ds;
    int16_t *o = out;
    ma_uint64 n = 0;
    while (n < want) {
        if (m->pcm_pos >= m->pcm_frames && !fill_block(m)) break;
        unsigned avail = m->pcm_frames - m->pcm_pos;
        if (m->skip) {
            unsigned s = m->skip < avail ? (unsigned)m->skip : avail;
            m->pcm_pos += s; m->skip -= s;
            continue;
        }
        unsigned take = (want - n) < avail ? (unsigned)(want - n) : avail;
        memcpy(o + n * m->ch, m->pcm + m->pcm_pos * m->ch, take * m->ch * sizeof(int16_t));
        m->pcm_pos += take; n += take;
    }
    m->cursor += n;
    if (got) *got = n;
    return n ? MA_SUCCESS : MA_AT_END;
}

static ma_result ds_seek(ma_data_source *ds, ma_uint64 frame)
{
    Mp4 *m = (Mp4 *)ds;
    if (m->streaming) return frame == m->cursor ? MA_SUCCESS : MA_NOT_IMPLEMENTED;   /* live: no going back */
    if (m->track < 0) {   /* ADTS: restart and skip forward */
        m->adts_pos = 0;
        faad_decoder_flush(m->h);
        m->pcm_frames = m->pcm_pos = 0;
        m->skip = frame; m->cursor = frame;
        return MA_SUCCESS;
    }
    double target = (double)frame / m->rate * m->timescale;
    unsigned lo = 0, hi = m->nsamp;
    while (hi - lo > 1) {        /* last sample with dts <= target */
        unsigned mid = (lo + hi) / 2, b, dts, pts, dur;
        MP4D_frame_offset(&m->mp4, m->track, mid, &b, &dts, &pts, &dur, NULL);
        if (dts <= target) lo = mid; else hi = mid;
    }
    unsigned start = lo ? lo - 1 : 0, b, dts, pts, dur;   /* one frame of pre-roll */
    MP4D_frame_offset(&m->mp4, m->track, start, &b, &dts, &pts, &dur, NULL);
    faad_decoder_flush(m->h);
    m->next = start;
    m->pcm_frames = m->pcm_pos = 0;
    double from = (double)dts / m->timescale * m->rate;
    m->skip = frame > from ? (ma_uint64)(frame - from) : 0;
    m->cursor = frame;
    return MA_SUCCESS;
}

static ma_result ds_format(ma_data_source *ds, ma_format *fmt, ma_uint32 *ch, ma_uint32 *rate, ma_channel *map, size_t cap)
{
    Mp4 *m = (Mp4 *)ds;
    if (fmt) *fmt = ma_format_s16;
    if (ch) *ch = m->ch;
    if (rate) *rate = m->rate;
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_default, map, cap, m->ch);
    return MA_SUCCESS;
}

static ma_result ds_cursor(ma_data_source *ds, ma_uint64 *c) { *c = ((Mp4 *)ds)->cursor; return MA_SUCCESS; }
static ma_result ds_length(ma_data_source *ds, ma_uint64 *l) { *l = ((Mp4 *)ds)->length; return *l ? MA_SUCCESS : MA_NOT_IMPLEMENTED; }

static ma_data_source_vtable vt = { ds_read, ds_seek, ds_format, ds_cursor, ds_length, NULL, 0 };

static void mp4_free(Mp4 *m)
{
    if (m->h) faad_decoder_close(&m->h);
    if (m->opened) MP4D_close(&m->mp4);
    if (m->f) fclose(m->f);
    free(m->pkt); free(m->adts); free(m->out);
    free(m);
}

static int is_mp4(FILE *f)
{
    uint8_t h[12];
    return fseek(f, 0, SEEK_SET) == 0 && fread(h, 1, 12, f) == 12 && !memcmp(h + 4, "ftyp", 4);
}

static ma_result init_file(void *ud, const char *path, const ma_decoding_backend_config *bcfg,
                           const ma_allocation_callbacks *ac, ma_data_source **out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return MA_DOES_NOT_EXIST;
    const char *dot = strrchr(path, '.');
    int adts = dot && !strcasecmp(dot, ".aac");
    if (!adts && !is_mp4(f)) { fclose(f); return MA_INVALID_FILE; }

    Mp4 *m = calloc(1, sizeof *m);
    m->f = f; m->track = -1;
    faad_config cfg;
    faad_config_init(&cfg, sizeof cfg);
    cfg.output_format = FAAD_OUTPUT_16BIT;
    cfg.downmix_mode = FAAD_DOWNMIX_STEREO;

    if (!adts) {
        fseeko(f, 0, SEEK_END);
        int64_t size = ftello(f);
        if (!MP4D_open(&m->mp4, rd, f, size)) goto fail;
        m->opened = 1;
        for (unsigned i = 0; i < m->mp4.track_count; i++) {
            MP4D_track_t *t = &m->mp4.track[i];
            if (t->handler_type == MP4D_HANDLER_TYPE_SOUN && t->object_type_indication == MP4_OBJECT_TYPE_AUDIO_ISO_IEC_14496_3
                && t->dsi && t->dsi_bytes) { m->track = (int)i; break; }
        }
        if (m->track < 0) goto fail;   /* no AAC track (ALAC etc.) */
        MP4D_track_t *t = &m->mp4.track[m->track];
        m->nsamp = t->sample_count;
        m->timescale = t->timescale ? t->timescale : 1;
        cfg.stream_format = FAAD_STREAM_RAW;
        if (faad_decoder_open(&cfg, t->dsi, t->dsi_bytes, &m->h) != FAAD_OK) goto fail;
    } else {
        fseeko(f, 0, SEEK_END);
        long n = ftell(f);
        if (n <= 0 || n > 512L << 20) goto fail;
        m->adts = malloc((size_t)n); m->adts_len = (size_t)n;
        fseek(f, 0, SEEK_SET);
        if (fread(m->adts, 1, (size_t)n, f) != (size_t)n) goto fail;
        cfg.stream_format = FAAD_STREAM_ADTS;
        if (faad_decoder_open(&cfg, NULL, 0, &m->h) != FAAD_OK) goto fail;
    }
    m->info.struct_size = sizeof m->info;
    if (faad_decoder_get_info(m->h, &m->info) != FAAD_OK || !m->info.max_output_bytes) goto fail;
    m->out_cap = m->info.max_output_bytes;
    m->out = malloc(m->out_cap * 2);   /* room to widen mono to stereo */
    m->ch = 2;                         /* always hand miniaudio stereo */
    if (!fill_block(m)) goto fail;     /* the first frame settles the real rate (HE-AAC doubles it) */
    m->rate = m->info.sample_rate;
    if (!m->rate) goto fail;

    if (m->track >= 0) {
        MP4D_track_t *t = &m->mp4.track[m->track];
        uint64_t d = (uint64_t)t->duration_hi << 32 | t->duration_lo;
        m->length = (ma_uint64)((double)d / m->timescale * m->rate);
        if (!m->length && m->nsamp) {   /* no duration box: use the last timestamp */
            unsigned b, dts, pts, dur;
            MP4D_frame_offset(&m->mp4, m->track, m->nsamp - 1, &b, &dts, &pts, &dur, NULL);
            m->length = (ma_uint64)((double)(dts + dur) / m->timescale * m->rate);
        }
    } else {   /* ADTS: count frames by walking the headers */
        size_t p = 0, frames = 0;
        while (p + 7 <= m->adts_len && m->adts[p] == 0xFF && (m->adts[p + 1] & 0xF6) == 0xF0) {
            size_t fl = (size_t)(m->adts[p + 3] & 3) << 11 | (size_t)m->adts[p + 4] << 3 | m->adts[p + 5] >> 5;
            if (fl < 7) break;
            frames += (m->adts[p + 6] & 3) + 1;
            p += fl;
        }
        m->length = (ma_uint64)frames * (m->info.frame_samples ? m->info.frame_samples : 1024);
    }

    ma_data_source_config dc = ma_data_source_config_init();
    dc.vtable = &vt;
    if (ma_data_source_init(&dc, &m->ds) != MA_SUCCESS) goto fail;
    *out = &m->ds;
    return MA_SUCCESS;
fail:
    mp4_free(m);
    return MA_INVALID_FILE;
}

/* ADTS from a stream (internet radio), read through miniaudio's callbacks. */
static ma_result init_cb(void *ud, ma_read_proc on_read, ma_seek_proc on_seek, ma_tell_proc on_tell, void *rud,
                         const ma_decoding_backend_config *bcfg, const ma_allocation_callbacks *ac, ma_data_source **out)
{
    Mp4 *m = calloc(1, sizeof *m);
    m->track = -1;
    m->streaming = 1;
    m->on_read = on_read;
    m->rud = rud;
    m->adts = malloc(WIN);
    stream_fill(m);
    if (m->adts_pos + 7 > m->adts_len || m->adts_pos > 16384) goto fail;   /* no ADTS headers near the start */
    faad_config cfg;
    faad_config_init(&cfg, sizeof cfg);
    cfg.output_format = FAAD_OUTPUT_16BIT;
    cfg.downmix_mode = FAAD_DOWNMIX_STEREO;
    cfg.stream_format = FAAD_STREAM_ADTS;
    if (faad_decoder_open(&cfg, NULL, 0, &m->h) != FAAD_OK) goto fail;
    m->info.struct_size = sizeof m->info;
    if (faad_decoder_get_info(m->h, &m->info) != FAAD_OK || !m->info.max_output_bytes) goto fail;
    m->out_cap = m->info.max_output_bytes;
    m->out = malloc(m->out_cap * 2);
    m->ch = 2;
    if (!fill_block(m)) goto fail;
    m->rate = m->info.sample_rate;
    if (!m->rate) goto fail;
    ma_data_source_config dc = ma_data_source_config_init();
    dc.vtable = &vt;
    if (ma_data_source_init(&dc, &m->ds) != MA_SUCCESS) goto fail;
    *out = &m->ds;
    return MA_SUCCESS;
fail:
    mp4_free(m);
    return MA_INVALID_FILE;
}

static void uninit(void *ud, ma_data_source *ds, const ma_allocation_callbacks *ac)
{
    Mp4 *m = (Mp4 *)ds;
    ma_data_source_uninit(&m->ds);
    mp4_free(m);
}

static ma_decoding_backend_vtable backend = { init_cb, init_file, NULL, NULL, uninit };
ma_decoding_backend_vtable *mp4dec_backend = &backend;
