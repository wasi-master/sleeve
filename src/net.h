/* Plain HTTP over the Kindle's libcurl (loaded at run time by remote.c), for
 * podcasts, internet radio, scrobbling and Spotify cover downloads. */
#ifndef SLEEVE_NET_H
#define SLEEVE_NET_H

#include <stddef.h>

/* Wi-Fi. Every request checks net_up itself and fails at once without it. */
int  net_up(void);
int  net_wanted(void);                           /* switched on, connected or not */
void net_turn_on(void);
int  net_wait(int seconds, volatile int *cancel);   /* 1 once it is up; 0 at once when it is switched off */

/* GET, or POST body as ctype (JSON when NULL). *out gets the body (malloc'd,
 * NUL-terminated) when out is set. max caps the body (0: 16 MB). timeout in
 * seconds (0: 60). Returns the HTTP status, or -1 with err filled; a status
 * of 400 or more also fills err. */
long net_get(const char *url, const char *const *headers, const char *body, const char *ctype, char **out,
             size_t *len, size_t max, int timeout, char *err, int cap);
/* Saves url to path (through path.part), picking up where it stopped if the
 * connection breaks. With progress it also waits a minute for Wi-Fi. 0 on success. */
int  net_download(const char *url, const char *path, volatile int *cancel, void (*progress)(long long got, long long total),
                  char *err, int cap);
/* Streams url into on_data until it ends, fails or *cancel is set. on_data
 * returns n to go on, anything else to stop. on_header sees header lines as
 * libcurl's CURLOPT_HEADERFUNCTION does. Returns the HTTP status or -1. */
long net_stream(const char *url, const char *const *headers, size_t (*on_data)(const char *p, size_t n, void *ud),
                size_t (*on_header)(char *p, size_t sz, size_t nm, void *ud), void *ud, volatile int *cancel,
                char *err, int cap);
char *net_escape(const char *s);                 /* percent-encoded, malloc'd */
void  net_md5_hex(const char *msg, char out[33]);

/* Tell a Navidrome (Subsonic) server that one of its songs was played, so its
 * play counts and its own scrobbling see it. Blocking; quiet on failure. */
void remote_server_scrobble(const char *srv_path, long when);

#endif
