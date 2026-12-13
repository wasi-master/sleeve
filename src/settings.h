/* User settings, kept in DATA_DIR/settings.conf as key=value lines.
 * Both processes read it; the UI writes it and tells the daemon. */
#ifndef SLEEVE_SETTINGS_H
#define SLEEVE_SETTINGS_H
#include "eq.h"

/* Library tabs; the numbers are the UI's tab ids, shown Recent first */
enum { TAB_ALBUMS, TAB_ARTISTS, TAB_SONGS, TAB_PLAYLISTS, TAB_FOLDERS, TAB_RECENT, TAB_GENRES, TAB_PODCASTS, TAB_RADIO,
       NTAB_KINDS };
enum { RG_OFF, RG_TRACK, RG_ALBUM };
enum { START_LIBRARY, START_NOW };
/* Headphone buttons, and what one can do. settings.conf has the numbers: add at the end. */
enum { HB_PLAY, HB_PLAY2, HB_NEXT, HB_PREV, HB_N };   /* HB_PLAY2: play pressed twice */
enum { HA_SAME, HA_NONE, HA_TOGGLE, HA_NEXT, HA_PREV, HA_FWD, HA_BACK, HA_LOUDER, HA_QUIETER, HA_SHUFFLE, HA_BOOKMARK,
       HA_SLEEP, HA_N };                               /* HA_SAME: as in music */

typedef struct {
    unsigned tabs;        /* bit per TAB_*, which Library tabs show */
    int start_tab;        /* TAB_* the Library opens on */
    int start_view;       /* START_*: open on Now Playing when music is playing */
    int levelling;        /* RG_* */
    int resume;           /* remember the place in long files and podcast episodes */
    int upload_code;      /* Wi-Fi upload asks for the code on screen */
    int upload_port;
    /* sound: bass and treble in dB, -12..12; balance -10 (left) .. 10 (right) */
    int bass, treble, balance, mono;
    int eq_pre;           /* tenths of a dB taken off before the bands, or EQ_PRE_AUTO: just enough */
    int nband;
    EqBand band[EQ_MAX];
    int crossfade;        /* seconds, 0 = gapless */
    /* display */
    int theme;            /* THEME_* */
    int text_size;        /* an index into text_zoom[] */
    int status_bar;       /* a strip on top with the time, Wi-Fi, Bluetooth, battery, play state and sleep countdown */
    int screen_timeout;   /* minutes until the sleep screen, 0 = never */
    int idle_sleep;       /* the same while nothing plays; the Kindle then suspends */
    int progress_rate;    /* PROGRESS_*: how often Now Playing redraws (battery) */
    /* library and storage */
    int min_len;          /* skip files shorter than this many seconds */
    int cache_gb;         /* server song cache limit */
    int ahead;            /* songs fetched from servers, and episodes downloaded, before their turn */
    int ahead_charging;   /* the same while plugged in, when that is more */
    int lookup;           /* find missing covers on the internet while playing */
    int lookup_lyrics;    /* and missing lyrics */
    /* podcasts */
    int pod_autodl;       /* download the newest episode of each show */
    int pod_delete_played;/* episodes heard to the end leave the Kindle */
    int pod_speed;        /* percent, 100 = as recorded; audiobooks keep theirs in SPEED_FILE */
    int pod_skip_back, pod_skip_fwd;   /* seconds the Now Playing skip buttons jump */
    /* what the buttons on the headphones do: HA_*, in music and in podcasts, books and long files */
    int button[2][HB_N];
    /* Spotify Connect */
    int spotify;          /* show up as a speaker in the Spotify app */
    int spotify_rate;     /* kbit/s: 96, 160 or 320 */
} Settings;

enum { THEME_LIGHT, THEME_DARK };
enum { PROGRESS_SECOND, PROGRESS_10S, PROGRESS_TRACK };
void settings_reset(void);

#define TEXT_SIZES 4
extern const double text_zoom[TEXT_SIZES];
extern Settings cfg;
void settings_load(void);
int  settings_save(void);   /* 0 on success */

#endif
