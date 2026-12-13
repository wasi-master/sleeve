/* Scrobbling: songs you play go to ListenBrainz and Last.fm, and Subsonic
 * server songs back to their server (Navidrome and friends). Plays wait in
 * DATA_DIR/scrobble/ while the Kindle is offline and go out when it's back.
 * Podcasts, radio and Spotify plays are left out. */
#ifndef SLEEVE_SCROBBLE_H
#define SLEEVE_SCROBBLE_H

#define SCROBBLE_DIR DATA_DIR "/scrobble"

typedef struct {
    char lb_token[64], lb_user[96];
    char lfm_key[40], lfm_secret[40], lfm_sk[64], lfm_user[96];
    int off;                 /* paused: nothing is sent or kept */
} ScrobbleCfg;

void scrobble_cfg_load(ScrobbleCfg *c);
void scrobble_cfg_save(const ScrobbleCfg *c);
int  scrobble_lfm_has_key(const ScrobbleCfg *c);   /* an API key, built in or entered */

/* Blocking set-up calls, for the phone page. */
int  scrobble_lb_connect(const char *token, char *user, int ucap, char *err, int cap);
int  scrobble_lfm_start(const char *key, const char *secret, char *auth_url, int ucap, char *err, int cap);
int  scrobble_lfm_finish(char *user, int ucap, char *err, int cap);
void scrobble_disconnect(int lastfm);

/* The player calls these. tick holds no locks of its own: call it about once
 * a second with what is playing (NULL when nothing). */
void scrobble_start(void);   /* the sender thread */
void scrobble_tick(const char *path, int playing, double dur);

typedef struct { int queued_lb, queued_lfm, sent; char err_lb[160], err_lfm[160]; long last_sent; } ScrobbleStatus;
void scrobble_status(ScrobbleStatus *out);

#endif
