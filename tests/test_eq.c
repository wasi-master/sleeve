/* The equalizer: its curve against what the filters do to a tone, settings
 * from other programs, and sounds saved by older versions. */
#include "../src/common.h"
#include "../src/decode.h"
#include "../src/dsp.h"
#include "../src/sound.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAILED line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

/* What the player does to a steady tone, in dB. */
static double through(double hz, double level)
{
    static int16_t pcm[OUT_RATE * 2];
    for (int i = 0; i < OUT_RATE; i++) pcm[2 * i] = pcm[2 * i + 1] = (int16_t)lround(level * 32767 * sin(2 * M_PI * hz * i / OUT_RATE));
    dsp_process(pcm, OUT_RATE);
    double in = 0, out = 0;
    for (int i = OUT_RATE / 2; i < OUT_RATE; i++) {
        double s = level * 32767 * sin(2 * M_PI * hz * i / OUT_RATE);
        in += s * s; out += (double)pcm[2 * i] * pcm[2 * i];
    }
    return 10 * log10(out / in);
}

static void write_file(const char *p, const char *s) { mkdir_p(DATA_DIR); FILE *f = fopen(p, "w"); fputs(s, f); fclose(f); }

int main(void)
{
    settings_load();
    CHECK(cfg.nband == 5 && cfg.band[2].hz == 1000 && cfg.eq_pre == EQ_PRE_AUTO, "defaults");

    static const char autoeq[] =
        "Preamp: -6.4 dB\r\nFilter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70\r\nFilter 2: ON PK Fc 1845 Hz Gain -3.4 dB Q 2.02\r\n"
        "Filter 3: OFF PK Fc 60 Hz Gain 3 dB Q 1\r\nFilter 4: ON HSC Fc 10000 Hz Gain -2,5 dB Q 0,7\r\nFilter 5: ON LP Fc 18000 Hz\r\n";
    EqBand b[EQ_MAX], c[EQ_MAX];
    int n = 0, m = 0;
    CHECK(eq_import(autoeq, b, &n) == 3 && n == 3, "AutoEq text gave %d", n);
    CHECK(b[0].kind == EQ_LOW && b[0].hz == 105 && b[0].gain == 55 && b[0].q == 70, "a low shelf");
    CHECK(b[1].kind == EQ_PEAK && b[1].hz == 1845 && b[1].gain == -34 && b[1].q == 202, "a bell");
    CHECK(b[2].kind == EQ_HIGH && b[2].gain == -25 && b[2].q == 70, "decimal commas");
    CHECK(!eq_import("GraphicEQ: 20 -0.5; 21 -0.5", c, &m) && !eq_import("", c, &m) && m == 0, "nothing to load is said so");
    char many[2000] = "";
    for (int i = 1; i <= 14; i++) sprintf(many + strlen(many), "Filter %d: ON PK Fc %d Hz Gain 1 dB Q 1\n", i, i * 100);
    CHECK(eq_import(many, c, &m) == 14 && m == EQ_MAX, "more than fit");

    char w[300];
    b[1].off = 1;
    eq_write(b, n, w, sizeof w);
    CHECK(!eq_read(w, c, &m) && m == n && !memcmp(b, c, sizeof b), "written and read: %s", w);
    CHECK(!eq_read("none", c, &m) && m == 0, "no bands");
    CHECK(eq_read("rubbish", c, &m) && eq_read("", c, &m) && m == 0, "rubbish leaves it alone");
    CHECK(!eq_read("p:5:9999:0", c, &m) && c[0].hz == EQ_HZ_MIN && c[0].gain == EQ_GAIN_MAX && c[0].q == EQ_Q_MIN, "into range");
    for (int i = 0; i < EQ_MAX; i++) c[i] = (EqBand){ EQ_HIGH, 20000, -200, 1000, 1 };
    eq_write(c, EQ_MAX, w, sizeof w);
    CHECK(!eq_read(w, b, &m) && m == EQ_MAX, "the longest fits");

    /* the curve on screen is what the filters do */
    eq_import(autoeq, cfg.band, &cfg.nband);
    cfg.bass = 4; cfg.treble = -3;
    cfg.eq_pre = 0;
    dsp_configure();
    static const double hz[] = { 40, 105, 440, 1000, 1845, 4000, 9000, 15000 };
    for (int i = 0; i < 8; i++) {
        double want = eq_response(cfg.band, cfg.nband, cfg.bass, cfg.treble, hz[i]), got = through(hz[i], 0.1);
        CHECK(fabs(want - got) < 0.1, "at %g Hz the curve says %.2f, the player does %.2f", hz[i], want, got);
    }
    /* the automatic preamp leaves a full-scale tone unclipped wherever it is */
    cfg.eq_pre = EQ_PRE_AUTO;
    dsp_configure();
    for (int i = 0; i < 8; i++) {
        double want = eq_response(cfg.band, cfg.nband, cfg.bass, cfg.treble, hz[i]) - eq_loudest(cfg.band, cfg.nband, cfg.bass, cfg.treble);
        CHECK(fabs(want - through(hz[i], 0.99)) < 0.15, "loud at %g Hz", hz[i]);
    }

    /* settings and sounds from before bands could move */
    write_file(DATA_DIR "/settings.conf", "version=1\ntabs_known=9\ntabs=511\nbass=3\neq0=2\neq4=-5\n");
    settings_load();
    CHECK(cfg.bass == 3 && cfg.nband == 5 && cfg.band[0].gain == 20 && cfg.band[4].gain == -50 && cfg.band[4].hz == 12000, "old settings");
    cfg.band[1] = (EqBand){ EQ_LOW, 333, 45, 200, 0 };
    cfg.eq_pre = -60;
    CHECK(!settings_save(), "saves");
    Settings was = cfg;
    settings_load();
    CHECK(!memcmp(&was, &cfg, sizeof cfg), "settings come back the same");
    write_file(SOUND_FILE, "P\tOld one\t5\t3\t1\t0\t0\t-2\t1\t-3\t1\n");
    char names[MAX_PRESETS][48];
    Sound s[MAX_PRESETS], now;
    CHECK(sound_presets(names, s, MAX_PRESETS) == 1 && s[0].bass == 5 && s[0].band[0].gain == 30 && s[0].band[4].gain == -20 &&
          s[0].treble == 1 && s[0].balance == -3 && s[0].mono == 1 && s[0].pre == EQ_PRE_AUTO, "an old preset");
    sound_now(&now);
    CHECK(!sound_preset_save("New", &now) && sound_presets(names, s, MAX_PRESETS) == 2 && !memcmp(&s[1], &now, sizeof now), "a new preset");
    unlink(SOUND_FILE);   /* the other tests share this folder */
    unlink(DATA_DIR "/settings.conf");
    printf("%s\n", fails ? "FAILED" : "ok    equalizer");
    return fails != 0;
}
