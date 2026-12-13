/* Biquads from the RBJ Audio EQ Cookbook: peaking bands for the equalizer,
 * shelves for bass (below 120 Hz) and treble (above 6 kHz). A preamp equal
 * to the biggest boost keeps loud music from clipping. Flat settings cost
 * nothing: the samples pass straight through. */
#include "common.h"
#include "decode.h"
#include "dsp.h"
#include "settings.h"

#include <math.h>
#include <pthread.h>

typedef struct { float b0, b1, b2, a1, a2, z1[2], z2[2]; } Biquad;

static Biquad bq_[EQ_BANDS + 2];
static int nbq_, active_;
static float pre_, lgain_ = 1, rgain_ = 1;
static int mono_;
static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;

static void set(Biquad *f, double b0, double b1, double b2, double a0, double a1, double a2)
{
    f->b0 = (float)(b0 / a0); f->b1 = (float)(b1 / a0); f->b2 = (float)(b2 / a0);
    f->a1 = (float)(a1 / a0); f->a2 = (float)(a2 / a0);
    f->z1[0] = f->z1[1] = f->z2[0] = f->z2[1] = 0;
}

static void peaking(Biquad *f, double hz, double db, double q)
{
    double A = pow(10, db / 40), w = 2 * M_PI * hz / OUT_RATE, al = sin(w) / (2 * q), c = cos(w);
    set(f, 1 + al * A, -2 * c, 1 - al * A, 1 + al / A, -2 * c, 1 - al / A);
}

static void shelf(Biquad *f, double hz, double db, int high)
{
    double A = pow(10, db / 40), w = 2 * M_PI * hz / OUT_RATE, c = cos(w), s = sin(w);
    double al = s / 2 * sqrt(2), k = 2 * sqrt(A) * al;
    if (!high)
        set(f, A * ((A + 1) - (A - 1) * c + k), 2 * A * ((A - 1) - (A + 1) * c), A * ((A + 1) - (A - 1) * c - k),
            (A + 1) + (A - 1) * c + k, -2 * ((A - 1) + (A + 1) * c), (A + 1) + (A - 1) * c - k);
    else
        set(f, A * ((A + 1) + (A - 1) * c + k), -2 * A * ((A - 1) + (A + 1) * c), A * ((A + 1) + (A - 1) * c - k),
            (A + 1) - (A - 1) * c + k, 2 * ((A - 1) - (A + 1) * c), (A + 1) - (A - 1) * c - k);
}

void dsp_configure(void)
{
    pthread_mutex_lock(&mu_);
    nbq_ = 0;
    int boost = 0;
    if (cfg.bass) { shelf(&bq_[nbq_++], 120, cfg.bass, 0); boost = MAX(boost, cfg.bass); }
    for (int i = 0; i < EQ_BANDS; i++)
        if (cfg.eq[i]) { peaking(&bq_[nbq_++], eq_freqs[i], cfg.eq[i], 1.1); boost = MAX(boost, cfg.eq[i]); }
    if (cfg.treble) { shelf(&bq_[nbq_++], 6000, cfg.treble, 1); boost = MAX(boost, cfg.treble); }
    pre_ = powf(10.0f, -boost / 20.0f);
    float b = cfg.balance / 10.0f;
    lgain_ = b > 0 ? 1 - b : 1;
    rgain_ = b < 0 ? 1 + b : 1;
    mono_ = cfg.mono;
    active_ = nbq_ || cfg.balance || mono_;
    pthread_mutex_unlock(&mu_);
}

void dsp_process(int16_t *pcm, long frames)
{
    if (!active_ || frames <= 0) return;
    pthread_mutex_lock(&mu_);
    for (long i = 0; i < frames; i++) {
        float x[2] = { pcm[2 * i] / 32768.0f, pcm[2 * i + 1] / 32768.0f };
        if (nbq_) {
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
