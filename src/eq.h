/* The equalizer's bands: what they are, how they're written down, and what
 * they do to the sound. No state: the settings hold the bands (settings.h),
 * the player filters with them (dsp.c) and the screen draws their curve. */
#ifndef SLEEVE_EQ_H
#define SLEEVE_EQ_H
#include <stddef.h>

#define EQ_MAX 10                 /* bands; AutoEq's headphone settings have ten */
#define EQ_GAIN_MAX 200           /* tenths of a dB */
#define EQ_HZ_MIN 20
#define EQ_HZ_MAX 20000
#define EQ_Q_MIN 10               /* hundredths */
#define EQ_Q_MAX 1000
#define EQ_PRE_AUTO 999
#define EQ_BASS_HZ 120            /* the Bass and Treble faders are shelves here */
#define EQ_TREBLE_HZ 6000

enum { EQ_PEAK, EQ_LOW, EQ_HIGH, EQ_KINDS };   /* a bell, a low shelf, a high shelf */
typedef struct { int kind, hz, gain, q, off; } EqBand;   /* gain in tenths of a dB, q in hundredths */

typedef struct { double b0, b1, b2, a1, a2; } EqCoef;

void   eq_coef(EqCoef *c, int kind, double hz, double db, double q, double rate);
void   eq_default(EqBand *b, int *n);        /* five flat bands, 60 Hz to 12 kHz */
void   eq_tidy(EqBand *b, int *n);           /* into range, unused places zeroed */
/* The whole sound at one frequency, in dB: bass and treble (dB) and the bands. */
double eq_response(const EqBand *b, int n, int bass, int treble, double hz);
double eq_loudest(const EqBand *b, int n, int bass, int treble);   /* its highest point, 0 at least */

void   eq_write(const EqBand *b, int n, char *out, size_t cap);    /* "p:60:30:110,h:8000:-20:71" */
int    eq_read(const char *s, EqBand *b, int *n);                  /* 0 on success */
/* Settings shared as text, as AutoEq and Equalizer APO write them. Returns how
 * many filters it had, of which the first EQ_MAX are kept; 0 if none. */
int    eq_import(const char *text, EqBand *b, int *n);

#endif
