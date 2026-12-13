/* Where each frame of an MP3 starts, so a seek can go straight there; included
 * by decode.c. miniaudio alone decodes everything before the place it seeks to,
 * which took the Kindle half a minute two hours into a podcast.
 *
 * Constant bitrate: the offset is arithmetic, once a few probes across the file
 * agree with it. Anything else (variable bitrate, adverts spliced in) has its
 * frame headers read from start to end, once; the result is kept for the last
 * few files, as every seek opens the file again. */
#include <fcntl.h>
#include <sys/stat.h>

#define MI_STEP 32                        /* a table entry for every 32nd frame */

typedef struct {
    uint64_t base, end;                   /* first frame, end of the audio */
    int spf, rate, bitrate;               /* samples a frame, Hz, bits/s of the first frame */
    uint32_t nframes;
    double frame_bytes;                   /* constant bitrate: average size; 0 when off[] is used */
    uint32_t *off;                        /* bytes from base */
    uint32_t key;                         /* version, layer and sample rate: the same in every frame */
} Mp3Index;

/* Length in bytes of the Layer III frame whose header is at h, 0 if it isn't one. */
static int mi_frame(const uint8_t *h, Mp3Index *x)
{
    static const short br1[16] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0 };
    static const short br2[16] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0 };
    static const int sr[3] = { 44100, 48000, 32000 };
    if (h[0] != 0xFF || (h[1] & 0xE6) != 0xE2) return 0;
    int ver = h[1] >> 3 & 3, bi = h[2] >> 4, si = h[2] >> 2 & 3;   /* 3 = MPEG-1, 2 = MPEG-2, 0 = 2.5 */
    if (ver == 1 || si == 3 || bi == 0 || bi == 15) return 0;
    int rate = sr[si] >> (ver == 3 ? 0 : ver == 2 ? 1 : 2), spf = ver == 3 ? 1152 : 576;
    int br = (ver == 3 ? br1 : br2)[bi] * 1000;
    if (x) { x->rate = rate; x->spf = spf; x->bitrate = br; x->key = (h[1] & 0xFE) << 8 | (h[2] & 0x0C); }
    return spf / 8 * br / rate + (h[2] >> 1 & 1);
}

static int mi_same(const Mp3Index *x, const uint8_t *h)
{
    return h[0] == 0xFF && (uint32_t)((h[1] & 0xFE) << 8 | (h[2] & 0x0C)) == x->key;
}

/* A frame of this file at pos, followed by another one (or the end)? */
static int mi_at(int fd, const Mp3Index *x, uint64_t pos)
{
    uint8_t h[4];
    if (pread(fd, h, 4, (off_t)pos) != 4 || !mi_same(x, h)) return 0;
    int len = mi_frame(h, NULL);
    if (!len) return 0;
    if (pos + len + 4 > x->end) return len;
    return pread(fd, h, 4, (off_t)(pos + len)) == 4 && mi_same(x, h) && mi_frame(h, NULL) ? len : 0;
}

/* Frame n of a constant bitrate file; padding can put it a byte or two off. */
static uint64_t mi_cbr_pos(int fd, const Mp3Index *x, uint32_t n)
{
    uint64_t at = x->base + (uint64_t)(n * x->frame_bytes);
    for (int d = 0; d <= 2; d++) {
        Mp3Index y;
        uint8_t h[4];
        for (int s = 0; s < (d ? 2 : 1); s++) {
            uint64_t p = s ? at - d : at + d;
            if (p >= x->base && mi_at(fd, x, p) && pread(fd, h, 4, (off_t)p) == 4 && mi_frame(h, &y) && y.bitrate == x->bitrate)
                return p;
        }
    }
    return 0;
}

/* Reads every frame header. */
static int mi_walk(int fd, Mp3Index *x)
{
    enum { BUF = 256 << 10 };
    uint8_t *b = xmalloc(BUF);
    uint64_t pos = x->base, at = 0;       /* b holds have bytes from at */
    size_t have = 0;
    uint32_t cap = 0;
    while (pos + 4 <= x->end) {
        if (pos < at || pos + 4 > at + have) {
            ssize_t r = pread(fd, b, BUF, (off_t)pos);
            if (r < 4) break;
            at = pos;
            have = (size_t)r;
        }
        const uint8_t *h = b + (pos - at);
        int len = mi_same(x, h) ? mi_frame(h, NULL) : 0;
        if (!len) {                       /* a tag or damage in the middle: find the next pair of frames */
            do pos++; while (pos + 4 <= at + have && b[pos - at] != 0xFF);
            while (pos + 4 <= x->end && pos + 4 <= at + have && !mi_at(fd, x, pos))
                do pos++; while (pos + 4 <= at + have && b[pos - at] != 0xFF);
            continue;
        }
        if (x->nframes % MI_STEP == 0) {
            uint32_t k = x->nframes / MI_STEP;
            if (k == cap) { cap = cap ? cap * 2 : 1024; x->off = xrealloc(x->off, cap * sizeof *x->off); }
            x->off[k] = (uint32_t)(pos - x->base);
        }
        x->nframes++;
        pos += len;
    }
    free(b);
    return x->nframes ? 0 : -1;
}

static int mi_build(int fd, uint64_t start, uint64_t end, Mp3Index *x)
{
    memset(x, 0, sizeof *x);
    if (end <= start || end - start > UINT32_MAX) return -1;
    x->end = end;
    uint8_t h[4];
    for (uint64_t p = start; ; p++) {     /* usually right at start */
        if (p + 4 > end || p > start + 65536 || pread(fd, h, 4, (off_t)p) != 4) return -1;
        if (mi_frame(h, x) && mi_at(fd, x, p)) { x->base = p; break; }
    }
    x->frame_bytes = x->spf / 8.0 * x->bitrate / x->rate;
    x->nframes = (uint32_t)ceil((end - x->base) / x->frame_bytes - 0.01);
    int ok = x->nframes > 64;
    for (int k = 1; ok && k <= 24; k++) ok = mi_cbr_pos(fd, x, (uint32_t)((uint64_t)x->nframes * k / 25)) != 0;
    if (ok) return 0;
    x->frame_bytes = 0;
    x->nframes = 0;
    return mi_walk(fd, x);
}

/* The index of a file, from the last few or made now. Copies; free off. */
static int mi_get(const char *path, uint64_t start, uint64_t end, Mp3Index *out)
{
    static struct { char *path; long long size; long mtime; Mp3Index x; } kept[4];
    static int next;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return -1;
    if (fstat(fd, &st)) { close(fd); return -1; }
    if (end > (uint64_t)st.st_size) end = (uint64_t)st.st_size;
    pthread_mutex_lock(&mu);
    int at = -1, rc = 0;
    for (int i = 0; i < (int)ARRAY_LEN(kept); i++)
        if (kept[i].path && !strcmp(kept[i].path, path) && kept[i].size == st.st_size && kept[i].mtime == (long)st.st_mtime) at = i;
    if (at < 0) {
        Mp3Index x;
        double t0 = now_ms();
        rc = mi_build(fd, start, end, &x);
        if (now_ms() - t0 > 500) logmsg("decode: indexed %s in %.1f s (%u frames, %s)", path_base(path), (now_ms() - t0) / 1000,
                                        x.nframes, x.frame_bytes > 0 ? "constant bitrate" : "by reading them");
        if (rc) free(x.off);
        else {
            at = next;
            next = (next + 1) % (int)ARRAY_LEN(kept);
            free(kept[at].path);
            free(kept[at].x.off);
            kept[at].path = xstrdup(path);
            kept[at].size = st.st_size;
            kept[at].mtime = (long)st.st_mtime;
            kept[at].x = x;
        }
    }
    if (!rc) {
        *out = kept[at].x;
        if (out->off) {
            size_t n = (out->nframes + MI_STEP - 1) / MI_STEP * sizeof *out->off;
            out->off = xmalloc(n);
            memcpy(out->off, kept[at].x.off, n);
        }
    }
    pthread_mutex_unlock(&mu);
    close(fd);
    return rc;
}
