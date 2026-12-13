/* SOUND_FILE, one sound a line: kind, name, then bass, five gains, treble,
 * balance, mono, preamp and the bands (eq_write), separated by tabs. Kinds: P a
 * preset, D a pair of headphones, A the sound shared by every other pair. The
 * five gains are all that versions before 0.7 had, and all they read. */
#include "common.h"
#include "sound.h"

#include <stdlib.h>
#include <string.h>

void sound_now(Sound *s)
{
    memset(s, 0, sizeof *s);
    s->bass = cfg.bass;
    s->treble = cfg.treble;
    s->balance = cfg.balance;
    s->mono = cfg.mono;
    s->pre = cfg.eq_pre;
    s->nband = cfg.nband;
    memcpy(s->band, cfg.band, sizeof s->band);
}

void sound_simple(Sound *s, int bass, const int eq[5], int treble)
{
    memset(s, 0, sizeof *s);
    s->bass = bass;
    s->treble = treble;
    s->pre = EQ_PRE_AUTO;
    eq_default(s->band, &s->nband);
    for (int i = 0; i < 5; i++) s->band[i].gain = CLAMP(eq[i], -12, 12) * 10;
}

int sound_use(const Sound *s)
{
    Sound was;
    sound_now(&was);
    cfg.bass = s->bass;
    cfg.treble = s->treble;
    cfg.balance = s->balance;
    cfg.mono = s->mono;
    cfg.eq_pre = s->pre;
    cfg.nband = s->nband;
    memcpy(cfg.band, s->band, sizeof cfg.band);
    return memcmp(&was, s, sizeof was) != 0;
}

int sound_same_tone(const Sound *a, const Sound *b)
{
    return a->bass == b->bass && a->treble == b->treble && a->pre == b->pre && a->nband == b->nband &&
           !memcmp(a->band, b->band, sizeof a->band);
}

/* Names go in a tab-separated line. */
static void clean_name(const char *in, char *out, size_t cap)
{
    snprintf(out, cap, "%s", in);
    size_t n = strlen(out);
    if (n == cap - 1) out[utf8_prev(out, (int)n)] = 0;   /* not half a character */
    for (char *c = out; *c; c++) if ((unsigned char)*c < ' ') *c = ' ';
    str_trim(out);
}

/* 0 when line holds a sound; name points into it. */
static int parse(char *line, char *kind, char **name, Sound *s)
{
    char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
    int v[9];
    if (!t2 || t1 != line + 1) return -1;
    char *p = t2;
    for (size_t i = 0; i < ARRAY_LEN(v); i++) {
        if (!p || *p != '\t') return -1;
        v[i] = atoi(++p);
        p = strchr(p, '\t');
    }
    *t2 = 0;
    *kind = line[0];
    *name = t1 + 1;
    sound_simple(s, CLAMP(v[0], -12, 12), v + 1, CLAMP(v[6], -12, 12));
    s->balance = CLAMP(v[7], -10, 10);
    s->mono = !!v[8];
    if (p) {   /* the preamp and the bands, since 0.7 */
        int pre = atoi(++p);
        s->pre = pre == EQ_PRE_AUTO ? pre : CLAMP(pre, -EQ_GAIN_MAX, 0);
        if ((p = strchr(p, '\t'))) eq_read(p + 1, s->band, &s->nband);
    }
    return 0;
}

static int find(char kind, const char *name, Sound *out)
{
    char *d, *save, k, *nm, want[48];
    Sound s;
    int hit = 0;
    clean_name(name, want, sizeof want);
    if (read_file(SOUND_FILE, &d, NULL)) return 0;
    for (char *line = strtok_r(d, "\n", &save); line && !hit; line = strtok_r(NULL, "\n", &save))
        if (!parse(line, &k, &nm, &s) && k == kind && !strcmp(nm, want)) { *out = s; hit = 1; }
    free(d);
    return hit;
}

static void put(FILE *f, char kind, const char *name, const Sound *s)
{
    static const int hz[5] = { 60, 250, 1000, 4000, 12000 };
    char bands[300];
    fprintf(f, "%c\t%s\t%d", kind, name, s->bass);
    for (int i = 0; i < 5; i++) fprintf(f, "\t%d", i < s->nband && s->band[i].hz == hz[i] ? CLAMP(s->band[i].gain / 10, -12, 12) : 0);
    eq_write(s->band, s->nband, bands, sizeof bands);
    fprintf(f, "\t%d\t%d\t%d\t%d\t%s\n", s->treble, s->balance, s->mono, s->pre, bands);
}

/* Rewrites the file with that entry set, or left out when s is NULL. */
static int store(char kind, const char *name, const Sound *s)
{
    char *d = NULL, *save, k, *nm, want[48];
    Sound x;
    clean_name(name, want, sizeof want);
    if (read_file(SOUND_FILE, &d, NULL)) d = NULL;
    mkdir_p(DATA_DIR);
    FILE *f = fopen(SOUND_FILE ".tmp", "w");
    if (!f) { free(d); return -1; }
    int done = 0;
    for (char *line = d ? strtok_r(d, "\n", &save) : NULL; line; line = strtok_r(NULL, "\n", &save)) {
        if (parse(line, &k, &nm, &x)) continue;
        if (k != kind || strcmp(nm, want)) put(f, k, nm, &x);
        else if (s && !done) { put(f, kind, want, s); done = 1; }   /* keeps its place in the list */
    }
    if (s && !done) put(f, kind, want, s);
    free(d);
    return commit_file(f, SOUND_FILE ".tmp", SOUND_FILE);
}

int sound_presets(char names[][48], Sound *s, int max)
{
    char *d, *save, k, *nm;
    Sound x;
    int n = 0;
    if (read_file(SOUND_FILE, &d, NULL)) return 0;
    for (char *line = strtok_r(d, "\n", &save); line && n < max; line = strtok_r(NULL, "\n", &save)) {
        if (parse(line, &k, &nm, &x) || k != 'P') continue;
        snprintf(names[n], 48, "%s", nm);
        s[n++] = x;
    }
    free(d);
    return n;
}

int sound_preset_save(const char *name, const Sound *s)
{
    char names[MAX_PRESETS][48];
    Sound v[MAX_PRESETS], old;
    if (!find('P', name, &old) && sound_presets(names, v, MAX_PRESETS) >= MAX_PRESETS) return -1;
    return store('P', name, s);
}

int sound_preset_delete(const char *name) { return store('P', name, NULL); }
int sound_device(const char *name, Sound *s) { return name[0] && find('D', name, s); }
int sound_device_set(const char *name, const Sound *s) { return store('D', name, s); }
int sound_shared(Sound *s) { return find('A', "", s); }
int sound_shared_set(const Sound *s) { return store('A', "", s); }
