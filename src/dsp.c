/* The equalizer's bands, and shelves for bass and treble (eq.c has the maths).
 * A preamp as deep as the curve is high keeps loud music from clipping. Flat
 * settings cost nothing: the samples pass straight through. */
#include "common.h"
#include "decode.h"
#include "dsp.h"
#include "settings.h"

#include <math.h>
#include <pthread.h>
#include <string.h>

typedef struct { float b0, b1, b2, a1, a2, z1[2], z2[2]; } Biquad;

static Biquad bq_[EQ_MAX + 2];
static int nbq_, active_;
static float pre_, lgain_ = 1, rgain_ = 1;
static int mono_;
static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;

/* What a filter remembers of the last samples stays, so moving a band while
 * music plays doesn't click. */
static void set(Biquad *f, int kind, double hz, double db, double q)
{
    EqCoef c;
    eq_coef(&c, kind, hz, db, q, OUT_RATE);
    f->b0 = (float)c.b0; f->b1 = (float)c.b1; f->b2 = (float)c.b2; f->a1 = (float)c.a1; f->a2 = (float)c.a2;
}

void dsp_configure(void)
{
    double pre = cfg.eq_pre == EQ_PRE_AUTO ? -eq_loudest(cfg.band, cfg.nband, cfg.bass, cfg.treble) : cfg.eq_pre / 10.0;
    pthread_mutex_lock(&mu_);
    int was = nbq_;
    nbq_ = 0;
    if (cfg.bass) set(&bq_[nbq_++], EQ_LOW, EQ_BASS_HZ, cfg.bass, 0.7071);
    for (int i = 0; i < cfg.nband; i++)
        if (cfg.band[i].gain && !cfg.band[i].off)
            set(&bq_[nbq_++], cfg.band[i].kind, cfg.band[i].hz, cfg.band[i].gain / 10.0, cfg.band[i].q / 100.0);
    if (cfg.treble) set(&bq_[nbq_++], EQ_HIGH, EQ_TREBLE_HZ, cfg.treble, 0.7071);
    if (nbq_ != was)
        for (int i = 0; i < nbq_; i++) memset(bq_[i].z1, 0, sizeof bq_[i].z1), memset(bq_[i].z2, 0, sizeof bq_[i].z2);
    pre_ = powf(10.0f, (float)pre / 20.0f);
    float b = cfg.balance / 10.0f;
    lgain_ = b > 0 ? 1 - b : 1;
    rgain_ = b < 0 ? 1 + b : 1;
    mono_ = cfg.mono;
    active_ = nbq_ || pre_ != 1 || cfg.balance || mono_;
    pthread_mutex_unlock(&mu_);
}

void dsp_process(int16_t *pcm, long frames)
{
    if (!active_ || frames <= 0) return;
    pthread_mutex_lock(&mu_);
    for (long i = 0; i < frames; i++) {
        float x[2] = { pcm[2 * i] / 32768.0f, pcm[2 * i + 1] / 32768.0f };
        if (nbq_ || pre_ != 1) {
            for (int c = 0; c < 2; c++) {
                float v = x[c] * pre_;
                for (int k = 0; k < nbq_; k++) {   /* transposed direct form II */
                    Biquad *f = &bq_[k];
                    float y = f->b0 * v + f->z1[c];
                    f->z1[c] = f->b1 * v - f->a1 * y + f->z2[c];
                    f->z2[c] = f->b2 * v - f->a2 * y;
                    v = y;
                }
                x[c] = v;
            }
        }
        if (mono_) x[0] = x[1] = (x[0] + x[1]) * 0.5f;
        x[0] *= lgain_;
        x[1] *= rgain_;
        for (int c = 0; c < 2; c++) {
            float v = x[c] * 32768.0f;
            pcm[2 * i + c] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
    }
    pthread_mutex_unlock(&mu_);
}
