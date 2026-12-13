#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static FILE *logf_;

double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

void log_open(const char *path)
{
    logf_ = fopen(path, "a");
    if (logf_) setvbuf(logf_, NULL, _IOLBF, 0);
}

void logmsg(const char *fmt, ...)
{
    FILE *f = logf_ ? logf_ : stderr;
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    fprintf(f, "%02d:%02d:%02d [%d] ", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)getpid());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
}

int mkdir_p(const char *path)
{
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) && errno != EEXIST) return -1;
    return 0;
}

const char *app_dir(void)
{
    static char dir[PATH_MAX];
    if (dir[0]) return dir;
    const char *env = getenv("SLEEVE_APP_DIR");   /* set for a daemon running from its copy */
    if (env && *env) { snprintf(dir, sizeof dir, "%s", env); return dir; }
    ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
    if (n <= 0) { strcpy(dir, "/mnt/us/extensions/sleeve"); return dir; }
    dir[n] = 0;
    for (int i = 0; i < 2; i++) {          /* strip "/sleeve" then "/bin" */
        char *s = strrchr(dir, '/');
        if (s && s != dir) *s = 0;
    }
    return dir;
}

uint32_t fnv1a(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++) { h ^= (uint8_t)*s; h *= 16777619u; }
    return h;
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) { logmsg("out of memory (%zu)", n); abort(); }
    return p;
}
void *xcalloc(size_t n, size_t m)
{
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p) { logmsg("out of memory"); abort(); }
    return p;
}
void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) { logmsg("out of memory"); abort(); }
    return p;
}
char *xstrdup(const char *s)
{
    size_t n = strlen(s ? s : "") + 1;
    char *d = xmalloc(n);
    memcpy(d, s ? s : "", n);
    return d;
}

/* Case-insensitive, digit runs compared as numbers, leading "The " ignored. */
int str_casecmp_natural(const char *a, const char *b)
{
    if (!strncasecmp(a, "the ", 4)) a += 4;
    if (!strncasecmp(b, "the ", 4)) b += 4;
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

void str_trim(char *s)
{
    size_t n = strlen(s);
    while (n && (unsigned char)s[n - 1] <= ' ') s[--n] = 0;
    size_t i = 0;
    while (s[i] && (unsigned char)s[i] <= ' ') i++;
    if (i) memmove(s, s + i, n - i + 1);
}

const char *path_base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

char *path_dir(const char *p)
{
    char *d = xstrdup(p);
    char *s = strrchr(d, '/');
    if (s) *s = 0;
    return d;
}

int read_file(const char *path, char **out, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return -1; }
    char *buf = xmalloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    *out = buf;
    if (len) *len = got;
    return 0;
}

int commit_file(FILE *f, const char *tmp, const char *dst)
{
    /* onto the drive before it takes the old one's place, or a flat battery could leave an empty file */
    int bad = fflush(f) || ferror(f) || (fsync(fileno(f)) && errno != EINVAL && errno != ENOSYS);
    if (fclose(f)) bad = 1;
    if (!bad && !rename(tmp, dst)) return 0;
    logmsg("couldn't write %s", dst);
    unlink(tmp);
    return -1;
}

int run_cmd(const char *cmd, char *out, size_t outlen)
{
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    if (out && outlen) {
        out[0] = 0;
        if (fgets(out, (int)outlen, p)) str_trim(out);
    }
    char sink[256];
    while (fgets(sink, sizeof sink, p)) {}
    return pclose(p);
}

/* Like run_cmd, but keeps every line of the output (up to outlen). */
int run_cmd_all(const char *cmd, char *out, size_t outlen)
{
    FILE *p = popen(cmd, "r");
    if (!p) return -1;
    size_t n = fread(out, 1, outlen - 1, p);
    out[n] = 0;
    char sink[256];
    while (fread(sink, 1, sizeof sink, p) > 0) {}
    return pclose(p);
}

int utf8_prev(const char *s, int i)
{
    if (i <= 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

void fmt_duration(char *out, size_t n, double seconds)
{
    int t = (int)(seconds + 0.5);
    if (t < 0) t = 0;
    if (t >= 3600) snprintf(out, n, "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else snprintf(out, n, "%d:%02d", t / 60, t % 60);
}

/* Lowercase and drop accents (é -> e, ß -> ss, ø -> o) for matching. Other
 * characters pass through unchanged, so CJK and the like still match. */
void str_fold(const char *in, char *out, size_t cap)
{
    /* U+00C0..U+017F mapped to ASCII; 0 keeps the original bytes */
    static const char *lat1 = "aaaaaaaceeeeiiiidnooooo*ouuuuyts"   /* C0-DF */
                              "aaaaaaaceeeeiiiidnooooo/ouuuuyty";  /* E0-FF */
    static const char *latA = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiijjjjkkklllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p && o + 3 < cap) {
        unsigned c = *p;
        if (c < 0x80) { out[o++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); p++; continue; }
        if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            unsigned cp = (c & 0x1F) << 6 | (p[1] & 0x3F);
            char m = 0;
            if (cp == 0xDF) { out[o++] = 's'; out[o++] = 's'; p += 2; continue; }
            if (cp == 0xC6 || cp == 0xE6) { out[o++] = 'a'; out[o++] = 'e'; p += 2; continue; }
            if (cp == 0x152 || cp == 0x153) { out[o++] = 'o'; out[o++] = 'e'; p += 2; continue; }
            if (cp >= 0xC0 && cp <= 0xFF) m = lat1[cp - 0xC0];
            else if (cp >= 0x100 && cp <= 0x17F && cp - 0x100 < strlen(latA)) m = latA[cp - 0x100];
            if (m && m != '*' && m != '/') { out[o++] = m; p += 2; continue; }
        }
        out[o++] = (char)*p++;   /* any other byte as is */
    }
    out[o] = 0;
}

/* Starts "sleeve daemon" from a copy of this binary in /var/tmp (RAM). The
 * Kindle's /mnt/us is a FUSE filesystem: replacing bin/sleeve there while the
 * daemon runs from it kills the daemon with SIGBUS, which stops the music. */
void exec_daemon(void)
{
    char self[512];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) _exit(127);
    self[n] = 0;
    const char *app = app_dir();
    char lib[600];
    snprintf(lib, sizeof lib, "%s/lib", app);
    setenv("SLEEVE_APP_DIR", app, 1);
    setenv("LD_LIBRARY_PATH", lib, 1);
#ifndef SLEEVE_HOST
    const char *dst = "/var/tmp/sleeve-daemon", *tmp = "/var/tmp/sleeve-daemon.new";
    int in = open(self, O_RDONLY), out = in >= 0 ? open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755) : -1;
    int ok = out >= 0;
    char buf[65536];
    ssize_t r;
    while (ok && (r = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)r) == r;
    if (in >= 0) close(in);
    if (out >= 0 && close(out)) ok = 0;
    if (ok && !rename(tmp, dst)) execl(dst, "sleeve", "daemon", (char *)NULL);
    unlink(tmp);
#endif
    execl(self, "sleeve", "daemon", (char *)NULL);   /* no room in RAM: run from here */
    _exit(127);
}
