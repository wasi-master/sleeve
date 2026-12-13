/* Spotify Connect: runs bin/sleeve-connect (connect/, built on librespot) and
 * talks to it. The Kindle then shows up as a speaker in the Spotify app on the
 * same Wi-Fi. The player (daemon.c) decides what to do with the events. */
#ifndef SLEEVE_CONNECT_H
#define SLEEVE_CONNECT_H

#define SPOTIFY_DIR DATA_DIR "/spotify"
#define CONNECT_PORT 4543

enum { CONNECT_OFF, CONNECT_MISSING, CONNECT_NO_WIFI, CONNECT_STARTING, CONNECT_WAITING, CONNECT_ONLINE, CONNECT_OFFLINE };

/* f[0] names the event, f[1..n-1] its fields (see connect/src/main.rs). Also
 * sent here: "gone" when the receiver ended. Called from the connect thread. */
typedef void (*ConnectEvent)(char **f, int n);

/* Starts the supervisor: it runs the receiver while cfg.spotify is on and the
 * Wi-Fi is up, and starts it again when it ends, the address changes, or the
 * Spotify rate or volume levelling changes.
 * volume gives the player's volume in percent. */
void connect_start(ConnectEvent on_event, int (*volume)(void));
void connect_stop(void);
void connect_wake(void);         /* the settings changed: look at them now */
int  connect_state(void);
/* A command line for the receiver; quiet when it isn't running. */
void connect_send(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Samples: waits up to ms for some. Returns bytes read, 0 for none yet. */
long connect_read(void *buf, size_t n, int ms);
void connect_drain(void);   /* drops what is waiting in the pipe */
int  connect_signed_in(void);   /* a Spotify sign-in is stored on the Kindle */
void connect_forget(void);      /* drops it; the receiver restarts */

#endif
