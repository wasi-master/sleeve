#include "common.h"
#include "plays.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static int cmp_path(const void *a, const void *b)
{
    return strcmp(((const PlayCount *)a)->path, ((const PlayCount *)b)->path);
}

int plays_load(PlayCount **out)
{
    char *d;
    *out = NULL;
    if (read_file(PLAYS_FILE, &d, NULL)) return 0;
    PlayCount *v = NULL;
    int n = 0, cap = 0;
    char *save;
    for (char *line = strtok_r(d, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        int count = atoi(line);
        if (!t2 || !t2[1] || count <= 0) continue;   /* a line cut short by a power loss */
        if (n == cap) { cap = cap ? cap * 2 : 128; v = xrealloc(v, sizeof *v * cap); }
        v[n++] = (PlayCount){ xstrdup(t2 + 1), count, atol(t1 + 1) };
    }
    free(d);
    if (n) qsort(v, n, sizeof *v, cmp_path);
    int w = 0;
    for (int i = 0; i < n; i++) {
        if (w && !strcmp(v[w - 1].path, v[i].path)) {
            v[w - 1].count += v[i].count;
            v[w - 1].last = MAX(v[w - 1].last, v[i].last);
            free(v[i].path);
        } else v[w++] = v[i];
    }
    *out = v;
    return w;
}

void plays_free(PlayCount *p, int n)
{
    for (int i = 0; i < n; i++) free(p[i].path);
    free(p);
}

void plays_compact(void)
{
    struct stat st;
    if (stat(PLAYS_FILE, &st) || st.st_size < 128 << 10) return;
    PlayCount *p;
    int n = plays_load(&p);
    FILE *f = n ? fopen(PLAYS_FILE ".tmp", "w") : NULL;
    if (f) {
        for (int i = 0; i < n; i++) fprintf(f, "%d\t%ld\t%s\n", p[i].count, p[i].last, p[i].path);
        commit_file(f, PLAYS_FILE ".tmp", PLAYS_FILE);
    }
    plays_free(p, n);
}

void plays_tick(const char *path, int playing, double dur)
{
    static char cur[1024];
    static double heard, last_ms;
    static int done;
    double t = now_ms(), dt = (t - last_ms) / 1000;
    last_ms = t;
    if (!path || strcmp(path, cur)) {
        snprintf(cur, sizeof cur, "%s", path ? path : "");
        heard = 0;
        done = 0;
        dt = 0;
    }
    /* songs only: episodes have their own played marks, and stations have no end */
    if (!path || !playing || done || dur < 10 || !strncmp(path, "pod:", 4) || !strncmp(path, "http", 4)) return;
    if (dt > 0 && dt < 5) heard += dt;   /* a longer gap is a suspend, not listening */
    if (heard < MIN(dur / 2, 240)) return;
    done = 1;
    FILE *f = fopen(PLAYS_FILE, "a");
    if (!f) return;
    fprintf(f, "1\t%ld\t%s\n", (long)time(NULL), path);
    if (fclose(f)) logmsg("couldn't write %s", PLAYS_FILE);
}
