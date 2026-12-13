/* Filters from the RBJ Audio EQ Cookbook. */
#include "common.h"
#include "decode.h"
#include "eq.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SHELF_Q 0.7071

void eq_coef(EqCoef *f, int kind, double hz, double db, double q, double rate)
{
    double A = pow(10, db / 40), w = 2 * M_PI * hz / rate, c = cos(w), al = sin(w) / (2 * q), k = 2 * sqrt(A) * al;
    double b0, b1, b2, a0, a1, a2;
    if (kind == EQ_LOW) {
        b0 = A * ((A + 1) - (A - 1) * c + k); b1 = 2 * A * ((A - 1) - (A + 1) * c); b2 = A * ((A + 1) - (A - 1) * c - k);
        a0 = (A + 1) + (A - 1) * c + k;       a1 = -2 * ((A - 1) + (A + 1) * c);    a2 = (A + 1) + (A - 1) * c - k;
    } else if (kind == EQ_HIGH) {
        b0 = A * ((A + 1) + (A - 1) * c + k); b1 = -2 * A * ((A - 1) + (A + 1) * c); b2 = A * ((A + 1) + (A - 1) * c - k);
        a0 = (A + 1) - (A - 1) * c + k;       a1 = 2 * ((A - 1) - (A + 1) * c);      a2 = (A + 1) - (A - 1) * c - k;
    } else {
        b0 = 1 + al * A; b1 = -2 * c; b2 = 1 - al * A;
        a0 = 1 + al / A; a1 = -2 * c; a2 = 1 - al / A;
    }
    *f = (EqCoef){ b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

void eq_default(EqBand *b, int *n)
{
    static const int hz[] = { 60, 250, 1000, 4000, 12000 };
    memset(b, 0, sizeof(EqBand) * EQ_MAX);
    *n = (int)ARRAY_LEN(hz);
    for (int i = 0; i < *n; i++) b[i] = (EqBand){ EQ_PEAK, hz[i], 0, 110, 0 };
}

void eq_tidy(EqBand *b, int *n)
{
    *n = CLAMP(*n, 0, EQ_MAX);
    for (int i = 0; i < *n; i++) {
        if (b[i].kind < 0 || b[i].kind >= EQ_KINDS) b[i].kind = EQ_PEAK;
        b[i].hz = CLAMP(b[i].hz, EQ_HZ_MIN, EQ_HZ_MAX);
        b[i].gain = CLAMP(b[i].gain, -EQ_GAIN_MAX, EQ_GAIN_MAX);
        b[i].q = CLAMP(b[i].q, EQ_Q_MIN, EQ_Q_MAX);
        b[i].off = !!b[i].off;
    }
    memset(b + *n, 0, sizeof(EqBand) * (size_t)(EQ_MAX - *n));   /* sounds are compared byte by byte */
}

static double gain_at(int kind, double f0, double db, double q, double hz)
{
    EqCoef c;
    eq_coef(&c, kind, f0, db, q, OUT_RATE);
    double w = 2 * M_PI * hz / OUT_RATE, c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nr = c.b0 + c.b1 * c1 + c.b2 * c2, ni = c.b1 * s1 + c.b2 * s2;
    double dr = 1 + c.a1 * c1 + c.a2 * c2, di = c.a1 * s1 + c.a2 * s2;
    return 10 * log10((nr * nr + ni * ni) / (dr * dr + di * di));
}

double eq_response(const EqBand *b, int n, int bass, int treble, double hz)
{
    double db = 0;
    if (bass) db += gain_at(EQ_LOW, EQ_BASS_HZ, bass, SHELF_Q, hz);
    if (treble) db += gain_at(EQ_HIGH, EQ_TREBLE_HZ, treble, SHELF_Q, hz);
    for (int i = 0; i < n; i++)
        if (b[i].gain && !b[i].off) db += gain_at(b[i].kind, b[i].hz, b[i].gain / 10.0, b[i].q / 100.0, hz);
    return db;
}

double eq_loudest(const EqBand *b, int n, int bass, int treble)
{
    double top = 0;
    for (int i = 0; i <= 150; i++) top = fmax(top, eq_response(b, n, bass, treble, 20 * pow(1000, i / 150.0)));
    /* a narrow bell can peak between those steps */
    for (int i = 0; i < n; i++) if (b[i].gain > 0 && !b[i].off) top = fmax(top, eq_response(b, n, bass, treble, b[i].hz));
    return top;
}

void eq_write(const EqBand *b, int n, char *out, size_t cap)
{
    size_t at = 0;
    out[0] = 0;
    for (int i = 0; i < n && at < cap; i++)
        at += (size_t)snprintf(out + at, cap - at, "%s%c:%d:%d:%d%s", i ? "," : "", "plh"[b[i].kind], b[i].hz, b[i].gain, b[i].q,
                               b[i].off ? ":off" : "");
    if (!n) snprintf(out, cap, "none");
}

int eq_read(const char *s, EqBand *b, int *n)
{
    EqBand v[EQ_MAX] = { { 0 } };
    int k = 0;
    if (!strncmp(s, "none", 4)) { eq_tidy(v, &k); memcpy(b, v, sizeof v); *n = 0; return 0; }
    while (*s && *s != '\n' && *s != '\t' && k < EQ_MAX) {
        char kind, rest[8] = "";
        int len = 0;
        if (sscanf(s, "%c:%d:%d:%d%n:%3[of]%n", &kind, &v[k].hz, &v[k].gain, &v[k].q, &len, rest, &len) < 4) return -1;
        v[k].kind = kind == 'l' ? EQ_LOW : kind == 'h' ? EQ_HIGH : EQ_PEAK;
        v[k++].off = !strcmp(rest, "off");
        s += len;
        if (*s == ',') s++;
        else break;
    }
    if (!k) return -1;
    eq_tidy(v, &k);
    memcpy(b, v, sizeof v);
    *n = k;
    return 0;
}

/* The number after a word, ignoring case: "Fc 105 Hz" gives 105 for "fc". */
static int number_after(const char *line, const char *word, double *out)
{
    size_t wl = strlen(word);
    for (const char *p = line; *p; p++) {
        if (strncasecmp(p, word, wl) || (p > line && !isspace((unsigned char)p[-1])) || !isspace((unsigned char)p[wl])) continue;
        char num[24], *end;
        p += wl;
        while (isspace((unsigned char)*p)) p++;
        snprintf(num, sizeof num, "%s", p);
        for (char *c = num; *c; c++) if (*c == ',') *c = '.';   /* some programs write 0,7 */
        *out = strtod(num, &end);
        return end != num;
    }
    return 0;
}

int eq_import(const char *text, EqBand *b, int *n)
{
    int found = 0, k = 0;
    EqBand v[EQ_MAX] = { { 0 } };
    for (const char *p = text; *p; ) {
        char line[200];
        size_t l = strcspn(p, "\r\n");
        snprintf(line, sizeof line, "%.*s", (int)MIN(l, sizeof line - 1), p);
        p += l;
        while (*p == '\r' || *p == '\n') p++;
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        if (strncasecmp(s, "Filter", 6)) continue;
        char *colon = strchr(s, ':');
        char on[8] = "", type[8] = "";
        if (!colon || sscanf(colon + 1, "%7s %7s", on, type) != 2 || strcasecmp(on, "ON")) continue;
        double hz, db, q = SHELF_Q;
        if (!number_after(colon, "Fc", &hz) || !number_after(colon, "Gain", &db)) continue;
        number_after(colon, "Q", &q);
        int kind = !strncasecmp(type, "PK", 2) || !strcasecmp(type, "PEQ") ? EQ_PEAK : !strncasecmp(type, "LS", 2) ? EQ_LOW
                 : !strncasecmp(type, "HS", 2) ? EQ_HIGH : -1;
        if (kind < 0) continue;   /* passes and notches: not something Sleeve has */
        found++;
        if (k < EQ_MAX) v[k++] = (EqBand){ kind, (int)lround(hz), (int)lround(db * 10), (int)lround(q * 100), 0 };
    }
    if (!k) return 0;
    eq_tidy(v, &k);
    memcpy(b, v, sizeof v);
    *n = k;
    return found;
}
