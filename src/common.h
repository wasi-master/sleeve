/* Sleeve: a music player for jailbroken Kindles. Shared declarations. */
#ifndef SLEEVE_COMMON_H
#define SLEEVE_COMMON_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define SLEEVE_VERSION "0.8.0"

/* Where things live on the device. */
#ifndef MUSIC_DIR
#define MUSIC_DIR   "/mnt/us/music"
#endif
#ifndef DATA_DIR
#define DATA_DIR    "/mnt/us/.sleeve"          /* hidden: the Kindle indexer skips it */
#endif
#define ART_DIR     DATA_DIR "/art"
#ifndef SOCK_PATH
#define SOCK_PATH   "/tmp/sleeve.sock"
#endif
#define QUEUE_FILE  DATA_DIR "/queue.m3u"      /* written by the UI, read by the daemon */
#define STATE_FILE  DATA_DIR "/state"
#define FAV_FILE    DATA_DIR "/favourites.m3u"
#define SPEED_FILE  DATA_DIR "/speeds.tsv"     /* "percent<tab>path", written by the UI */
#define LIB_CACHE   DATA_DIR "/library.tsv"

/* util.c */
double now_ms(void);
void   logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void   log_open(const char *path);
int    mkdir_p(const char *path);
const char *app_dir(void);   /* install dir: parent of bin/ */
void exec_daemon(void);   /* never returns */
uint32_t fnv1a(const char *s);
char  *xstrdup(const char *s);
void  *xmalloc(size_t n);
void  *xcalloc(size_t n, size_t m);
void  *xrealloc(void *p, size_t n);
int    str_casecmp_natural(const char *a, const char *b);
void   str_trim(char *s);
const char *path_base(const char *p);
char  *path_dir(const char *p);                /* malloc'd */
int    read_file(const char *path, char **out, size_t *len);
/* Closes f, written as tmp, and puts it in dst's place. If anything failed to
 * write (the drive is full), dst stays as it was. 0 on success. */
int    commit_file(FILE *f, const char *tmp, const char *dst);
int    run_cmd(const char *cmd, char *out, size_t outlen); /* popen, first line of stdout */
int    run_cmd_all(const char *cmd, char *out, size_t outlen); /* all of stdout */
int    utf8_prev(const char *s, int i);   /* index of the codepoint before byte i */
void   str_fold(const char *in, char *out, size_t cap); /* lowercase, accents dropped */
void   fmt_duration(char *out, size_t n, double seconds);

#define ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

int ui_main(int argc, char **argv);
int daemon_main(int argc, char **argv);
int ui_snapshot(const char *outdir);        /* host build: render every screen to PNG */

#endif
