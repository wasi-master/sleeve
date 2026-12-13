/* Waveform-similarity overlap-add: 20 ms pieces of the recording are laid
 * over each other closer together (or further apart) than they were. Each
 * piece may slide up to 12 ms to where it lines up best with what it follows,
 * which keeps voices free of warble. One stream at a time, audio thread only. */
#include "common.h"
#include "decode.h"
#include "stretch.h"

#include <math.h>
#include <string.h>

#define HOP  882                          /* 20 ms: crossfade, and output per step */
#define SEEK 530                          /* 12 ms either way: a whole period down to 83 Hz */
#define CAP  (STRETCH_IN + 16384)

static int16_t buf_[CAP * 2];
static long n_;                           /* frames in buf_ */
static long tail_;                        /* where the last piece would carry on */
static double ana_;                       /* where the next piece should come from */
static double rate_ = 1;
static float win_[HOP];

void stretch_reset(double rate)
{
    rate_ = CLAMP(rate, 0.5, 3.0);
    n_ = tail_ = 0;
    ana_ = 0;
    if (win_[HOP - 1] == 0)
        for (int i = 0; i < HOP; i++) win_[i] = 0.5f - 0.5f * cosf((float)M_PI * (i + 0.5f) / HOP);
}

double stretch_rate(double rate)
{
    rate_ = CLAMP(rate, 0.5, 3.0);
    return (double)(n_ - tail_);
}

/* How alike the pieces at a and b are, looking at every step-th frame. */
static float alike(long a, long b, int step)
{
    float xy = 0, yy = 1;
    for (int i = 0; i < HOP; i += step) {
        float x = (float)(buf_[2 * (a + i)] + buf_[2 * (a + i) + 1]);
        float y = (float)(buf_[2 * (b + i)] + buf_[2 * (b + i) + 1]);
        xy += x * y;
        yy += y * y;
    }
    return xy / sqrtf(yy);
}

static long best_start(long want)
{
    long lo = MAX(0, want - SEEK), hi = want + SEEK, best = want;
    float top = alike(tail_, want, 6);
    for (long s = lo; s <= hi; s += 6) {
        float v = alike(tail_, s, 6);
        if (v > top) { top = v; best = s; }
    }
    long mid = best;
    top = alike(tail_, mid, 2);
    for (long s = MAX(lo, mid - 5); s <= MIN(hi, mid + 5); s++) {
        float v = alike(tail_, s, 2);
        if (v > top) { top = v; best = s; }
    }
    return best;
}

long stretch_run(const int16_t *in, long n, int16_t *out)
{
    long made = 0;
    n = MIN(n, CAP - n_);
    memcpy(buf_ + 2 * n_, in, (size_t)n * 4);
    n_ += n;
    for (;;) {
        long want = (long)ana_;
        if (MAX(want + SEEK, tail_) + HOP > n_ || made + HOP > STRETCH_OUT) break;
        long s = best_start(want);
        for (long i = 0; i < HOP; i++)
            for (int c = 0; c < 2; c++)
                out[2 * (made + i) + c] = (int16_t)lrintf(buf_[2 * (tail_ + i) + c] * (1 - win_[i]) +
                                                          buf_[2 * (s + i) + c] * win_[i]);
        made += HOP;
        tail_ = s + HOP;
        ana_ += HOP * rate_;
    }
    /* drop what no later piece can reach */
    long gone = MIN(MIN(tail_, (long)ana_ - SEEK), n_);
    if (gone > 0) {
        memmove(buf_, buf_ + 2 * gone, (size_t)(n_ - gone) * 4);
        n_ -= gone;
        tail_ -= gone;
        ana_ -= gone;
    }
    return made;
}

long stretch_flush(int16_t *out)
{
    long m = CLAMP(n_ - tail_, 0, STRETCH_OUT);
    memcpy(out, buf_ + 2 * tail_, (size_t)m * 4);
    n_ = tail_ = 0;
    ana_ = 0;
    return m;
}
