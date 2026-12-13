#include "common.h"
#include "settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SETTINGS_FILE DATA_DIR "/settings.conf"
#define SETTINGS_VERSION 1

Settings cfg;
const double text_zoom[TEXT_SIZES] = { 1, 1.15, 1.3, 1.4 };

static void defaults(void)
{
    cfg.tabs = ((1u << NTAB_KINDS) - 1) & ~(1u << TAB_GENRES);   /* nine tabs don't fit: Genres starts off */
    cfg.start_tab = TAB_RECENT;
    cfg.start_view = START_NOW;
    cfg.levelling = RG_OFF;
    cfg.resume = 1;
    cfg.upload_code = 1;
    cfg.upload_port = 8080;
    cfg.bass = cfg.treble = cfg.balance = cfg.mono = cfg.crossfade = 0;
    cfg.eq_pre = EQ_PRE_AUTO;
    eq_default(cfg.band, &cfg.nband);
    cfg.theme = THEME_LIGHT;
    cfg.text_size = 0;
    cfg.status_bar = 0;
    cfg.screen_timeout = 0;
    cfg.idle_sleep = 5;
    static const int button[HB_N] = { HA_TOGGLE, HA_NONE, HA_NEXT, HA_PREV };
    memcpy(cfg.button[0], button, sizeof button);
    memset(cfg.button[1], 0, sizeof cfg.button[1]);   /* HA_SAME */
    cfg.progress_rate = PROGRESS_SECOND;
    cfg.min_len = 0;
    cfg.cache_gb = 2;
    cfg.lookup = cfg.lookup_lyrics = 0;   /* sends what you play to Apple and LRCLIB: off until asked for */
    cfg.pod_autodl = 1;
    cfg.pod_delete_played = 1;
    cfg.pod_speed = 100;
    cfg.pod_skip_back = 15;
    cfg.ahead = cfg.ahead_charging = 2;
    cfg.pod_skip_fwd = 30;
    cfg.spotify = 0;   /* anyone on the Wi-Fi could play to the Kindle: off until asked for */
    cfg.spotify_rate = 160;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void settings_load(void)
{
    defaults();
    FILE *f = fopen(SETTINGS_FILE, "r");
    if (!f) return;
    char line[512];
    int old_eq[5] = { 0 }, had_bands = 0;   /* before 0.7 the five bands were whole dB at fixed places */
    int version = 0, tabs_known = 7;   /* files from before Podcasts and Radio knew seven tabs */
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        int v = atoi(eq + 1);
        if (!strcmp(line, "version")) version = v;
        else if (!strcmp(line, "tabs")) {   /* no tabs at all is a broken file (0.3 wrote one): keep the default */
            unsigned m = (unsigned)v & ((1u << NTAB_KINDS) - 1);
            if (m) cfg.tabs = m;
        }
        else if (!strcmp(line, "start_tab")) cfg.start_tab = v;
        else if (!strcmp(line, "start_view")) cfg.start_view = v;
        else if (!strcmp(line, "levelling")) cfg.levelling = v;
        else if (!strcmp(line, "resume")) cfg.resume = v;
        else if (!strcmp(line, "upload_code")) cfg.upload_code = v;
        else if (!strcmp(line, "upload_port") && v > 0 && v < 65536) cfg.upload_port = v;
        else if (!strcmp(line, "bass")) cfg.bass = clampi(v, -12, 12);
        else if (!strcmp(line, "treble")) cfg.treble = clampi(v, -12, 12);
        else if (!strncmp(line, "eq", 2) && line[2] >= '0' && line[2] < '5' && !line[3]) old_eq[line[2] - '0'] = clampi(v, -12, 12);
        else if (!strcmp(line, "eq_bands")) had_bands = !eq_read(eq + 1, cfg.band, &cfg.nband);
        else if (!strcmp(line, "eq_pre")) cfg.eq_pre = v == EQ_PRE_AUTO ? v : clampi(v, -EQ_GAIN_MAX, 0);
        else if (!strcmp(line, "balance")) cfg.balance = clampi(v, -10, 10);
        else if (!strcmp(line, "mono")) cfg.mono = !!v;
        else if (!strcmp(line, "crossfade")) cfg.crossfade = clampi(v, 0, 12);
        else if (!strcmp(line, "theme")) cfg.theme = clampi(v, THEME_LIGHT, THEME_DARK);
        else if (!strcmp(line, "text_large")) cfg.text_size = !!v;   /* on or off, before 0.7 */
        else if (!strcmp(line, "text_size")) cfg.text_size = clampi(v, 0, TEXT_SIZES - 1);
        else if (!strcmp(line, "status_bar")) cfg.status_bar = !!v;
        else if (!strcmp(line, "screen_timeout")) cfg.screen_timeout = clampi(v, 0, 60);
        else if (!strcmp(line, "buttons")) {
            char *p = eq + 1;
            for (int i = 0; i < 2 * HB_N && *p >= '0' && *p <= '9'; i++) {
                int a = (int)strtol(p, &p, 10);
                if (a < HA_N && (a != HA_SAME || i >= HB_N)) cfg.button[i / HB_N][i % HB_N] = a;
                if (*p == ',') p++;
            }
        }
        else if (!strcmp(line, "idle_sleep")) cfg.idle_sleep = clampi(v, 0, 60);
        else if (!strcmp(line, "progress_rate")) cfg.progress_rate = clampi(v, PROGRESS_SECOND, PROGRESS_TRACK);
        else if (!strcmp(line, "min_len")) cfg.min_len = clampi(v, 0, 600);
        else if (!strcmp(line, "cache_gb")) cfg.cache_gb = clampi(v, 1, 64);
        else if (!strcmp(line, "ahead")) cfg.ahead = clampi(v, 0, 50);
        else if (!strcmp(line, "ahead_charging")) cfg.ahead_charging = clampi(v, 0, 50);
        else if (!strcmp(line, "lookup")) cfg.lookup = cfg.lookup_lyrics = !!v;   /* one setting for both before 0.8.1 */
        else if (!strcmp(line, "lookup_lyrics")) cfg.lookup_lyrics = !!v;
        else if (!strcmp(line, "tabs_known")) tabs_known = v;
        else if (!strcmp(line, "pod_autodl")) cfg.pod_autodl = !!v;
        else if (!strcmp(line, "pod_delete_played")) cfg.pod_delete_played = !!v;
        else if (!strcmp(line, "pod_speed")) cfg.pod_speed = clampi(v, 50, 300);
        else if (!strcmp(line, "pod_skip_back")) cfg.pod_skip_back = clampi(v, 5, 120);
        else if (!strcmp(line, "pod_skip_fwd")) cfg.pod_skip_fwd = clampi(v, 5, 120);
        else if (!strcmp(line, "spotify")) cfg.spotify = !!v;
        else if (!strcmp(line, "spotify_rate")) cfg.spotify_rate = v <= 96 ? 96 : v <= 160 ? 160 : 320;
    }
    fclose(f);
    if (!had_bands) for (int i = 0; i < 5; i++) cfg.band[i].gain = old_eq[i] * 10;
    /* Files without a version came from builds that saved settings they had
     * never loaded (all zeros: no tabs, no upload code). Start over from the
     * defaults instead of trusting them. */
    if (version < SETTINGS_VERSION) defaults();
    /* tabs added since the file was written start on */
    for (int t = tabs_known; t < NTAB_KINDS; t++) cfg.tabs |= 1u << t;
    if (!cfg.tabs) cfg.tabs = 1u << TAB_ALBUMS;
    if (cfg.start_tab < 0 || cfg.start_tab >= NTAB_KINDS || !(cfg.tabs & (1u << cfg.start_tab))) {
        for (int t = 0; t < NTAB_KINDS; t++) if (cfg.tabs & (1u << t)) { cfg.start_tab = t; break; }
    }
    if (cfg.levelling < RG_OFF || cfg.levelling > RG_ALBUM) cfg.levelling = RG_OFF;
}

int settings_save(void)
{
    mkdir_p(DATA_DIR);
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s.tmp", SETTINGS_FILE);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "version=%d\ntabs_known=%d\n", SETTINGS_VERSION, NTAB_KINDS);
    fprintf(f, "tabs=%u\nstart_tab=%d\nstart_view=%d\nlevelling=%d\nresume=%d\nupload_code=%d\nupload_port=%d\n",
            cfg.tabs, cfg.start_tab, cfg.start_view, cfg.levelling, cfg.resume, cfg.upload_code, cfg.upload_port);
    fprintf(f, "bass=%d\ntreble=%d\nbalance=%d\nmono=%d\ncrossfade=%d\n", cfg.bass, cfg.treble, cfg.balance, cfg.mono,
            cfg.crossfade);
    char bands[300];
    eq_write(cfg.band, cfg.nband, bands, sizeof bands);
    fprintf(f, "eq_bands=%s\neq_pre=%d\n", bands, cfg.eq_pre);
    fprintf(f, "status_bar=%d\nidle_sleep=%d\n", cfg.status_bar, cfg.idle_sleep);
    fprintf(f, "theme=%d\ntext_large=%d\ntext_size=%d\nscreen_timeout=%d\nprogress_rate=%d\nmin_len=%d\ncache_gb=%d\nlookup=%d\nlookup_lyrics=%d\n", cfg.theme,
            cfg.text_size > 0, cfg.text_size, cfg.screen_timeout, cfg.progress_rate, cfg.min_len, cfg.cache_gb, cfg.lookup, cfg.lookup_lyrics);
    fprintf(f, "pod_autodl=%d\npod_delete_played=%d\npod_skip_back=%d\npod_skip_fwd=%d\npod_speed=%d\n", cfg.pod_autodl,
            cfg.pod_delete_played, cfg.pod_skip_back, cfg.pod_skip_fwd, cfg.pod_speed);
    fprintf(f, "ahead=%d\nahead_charging=%d\n", cfg.ahead, cfg.ahead_charging);
    fprintf(f, "buttons=");
    for (int i = 0; i < 2 * HB_N; i++) fprintf(f, "%d%s", cfg.button[i / HB_N][i % HB_N], i < 2 * HB_N - 1 ? "," : "\n");
    fprintf(f, "spotify=%d\nspotify_rate=%d\n", cfg.spotify, cfg.spotify_rate);
    return commit_file(f, tmp, SETTINGS_FILE);
}

void settings_reset(void)
{
    unlink(SETTINGS_FILE);
    settings_load();
}
