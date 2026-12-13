/* sleeve ui: the screens. Immediate-mode drawing: every change redraws the
 * whole frame into the canvas, and gfx_present() sends only the pixels that
 * changed to the e-ink panel. */
#include "common.h"
#include "art.h"
#include "backup.h"
#include "gfx.h"
#include "input.h"
#include "library.h"
#include "lookup.h"
#include "net.h"
#include "qr.h"
#include "plays.h"
#include "sound.h"
#include "settings.h"
#include "upload.h"
#include "remote.h"
#include "podcast.h"
#include "radio.h"
#include "scrobble.h"
#include "connect.h"
#include "stream.h"
#include "phone.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/statvfs.h>

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif

/* ===================================================================== */
/* Type scale                                                              */
/* ===================================================================== */

static const Style T_HERO     = { F_DISPLAY, 120, -0.02, 0 };
static const Style T_H1       = { F_DISPLAY, 96, -0.01, 0 };
static const Style T_H1_IT    = { F_DISPLAY_IT, 100, -0.01, 0 };
static const Style T_H1_IT_SM = { F_DISPLAY_IT, 80, -0.01, 0 };
static const Style T_TITLE    = { F_DISPLAY, 84, -0.01, 0 };
static const Style T_TITLE_SM = { F_DISPLAY, 66, -0.01, 0 };
static const Style T_POSTER   = { F_DISPLAY_IT, 92, 0, 0 };
static const Style T_OVERLINE = { F_INTER_MED, 26, 0.14, 0 };
static const Style T_CONTEXT  = { F_INTER_SEMI, 34, 0, 0 };
static const Style T_TAB      = { F_INTER, 36, 0, 0 };
static const Style T_TAB_ON   = { F_INTER_SEMI, 36, 0, 0 };
static const Style T_ROW      = { F_INTER, 36, 0, 0 };
static const Style T_ROW_ON   = { F_INTER_SEMI, 36, 0, 0 };
static const Style T_ROW_B    = { F_INTER_SEMI, 38, 0, 0 };
static const Style T_ROW_SUB  = { F_INTER, 28, 0, 0 };
static const Style T_NUM      = { F_DISPLAY_IT, 36, 0, 0 };
static const Style T_TIME     = { F_INTER, 30, 0, 1 };
static const Style T_SUB      = { F_INTER, 38, 0, 0 };
static const Style T_META     = { F_INTER, 30, 0, 0 };
static const Style T_SMALL    = { F_INTER, 28, 0, 0 };
static const Style T_BTN      = { F_INTER_SEMI, 32, 0, 0 };
static const Style T_PILL     = { F_INTER_MED, 32, 0, 0 };
static const Style T_GRID_T   = { F_INTER_SEMI, 32, 0, 0 };
static const Style T_GRID_S   = { F_INTER, 28, 0, 0 };
static const Style T_MINI_T   = { F_INTER_SEMI, 34, 0, 0 };
static const Style T_MINI_S   = { F_INTER, 28, 0, 0 };
static const Style T_BODY     = { F_INTER, 36, 0, 0 };
static const Style T_BACK     = { F_INTER_MED, 32, 0, 0 };

/* Pages give sizes in page units; art.c makes covers for the panel. */
#define art_album(l, a, size) art_album(l, a, gfx_px(size))
#define art_drawn(k, t, a, size, lab) art_drawn(k, t, a, gfx_px(size), lab)
#define art_image(f, t, sub, size) art_image(f, t, sub, gfx_px(size))

#define PADX 76
#define CW (W - 2 * PADX)
#define MINI_H 176
#define PAGER_Y (H - MINI_H - 24 - 96)

/* ===================================================================== */
/* Daemon client                                                           */
/* ===================================================================== */

typedef struct {
    int ok, st, cur, n, vol, shuf, rep, qv, sleep, fetch;
    int speed;                      /* percent of the recorded speed */
    double pos, dur;
    char bt[128], path[1024], ferr[200], fnote[200];   /* fnote: a helper getting the song ready */
    int live;                       /* a radio station: 1 playing, 2 connecting or buffering */
    char ltitle[300], lname[160];   /* what the station says is on, and its own name */
    int spot;                       /* CONNECT_*: how the Spotify receiver is doing */
    char title[256], artist[256], suser[96], salbum[256], scover[160];   /* what Spotify plays here */
    int snd;                        /* changes when the player puts another sound on */
    char sdev[128];                 /* the headphones whose own sound is on */
} Status;
enum { ST_STOPPED, ST_PLAYING, ST_PAUSED };

static Status S;
static double seek_hold_pos_, seek_hold_until_;
static char seek_hold_path_[sizeof S.path];
static int drag_y_;   /* y of the finger, for vertical sliders */
static int ipc_fd = -1;

#ifdef SLEEVE_WEB   /* the browser demo: web/player.c, at the end of this file */
static int web_player(const char *cmd, char *out, size_t cap);
static int ipc(const char *cmd, char *reply, size_t cap) { return web_player(cmd, reply, cap); }
static void player_quit(void) { char r[64]; ipc("QUIT", r, sizeof r); }
#else
static void spawn_daemon(void)
{
    pid_t p = fork();
    if (p == 0) {
        setsid();
        if (fork() == 0) {
            for (int fd = 3; fd < 64; fd++) close(fd);
            exec_daemon();
        }
        _exit(0);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

static int ipc_connect(void)
{
    for (int attempt = 0; attempt < 40; attempt++) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
        if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) { ipc_fd = s; return 0; }
        close(s);
        if (attempt == 0) spawn_daemon();
        usleep(100000);
    }
    logmsg("cannot reach the daemon");
    return -1;
}

static int ipc(const char *cmd, char *reply, size_t cap)
{
    for (int tries = 0; tries < 2; tries++) {
        if (ipc_fd < 0 && ipc_connect()) return -1;
        char line[1200];
        int n = snprintf(line, sizeof line, "%s\n", cmd);
        if (write(ipc_fd, line, n) == n) {
            size_t got = 0;
            struct pollfd pf = { ipc_fd, POLLIN, 0 };
            while (got + 1 < cap && poll(&pf, 1, 3000) > 0) {
                ssize_t r = read(ipc_fd, reply + got, 1);
                if (r <= 0) break;
                if (reply[got] == '\n') { reply[got] = 0; return 0; }
                got++;
            }
        }
        close(ipc_fd);
        ipc_fd = -1;
    }
    return -1;
}

#endif

static void ipcf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ipcf(const char *fmt, ...)
{
    char cmd[1100], reply[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    ipc(cmd, reply, sizeof reply);
}

#ifndef SLEEVE_WEB
/* Stops the player and waits until it has saved its files and gone. One that
 * isn't running is not started for this. */
static void player_quit(void)
{
    if (ipc_fd < 0) {
        int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
        if (connect(s, (struct sockaddr *)&a, sizeof a)) { close(s); return; }
        ipc_fd = s;
    }
    if (write(ipc_fd, "QUIT\n", 5) == 5) {
        char b[64];
        struct pollfd pf = { ipc_fd, POLLIN, 0 };
        while (poll(&pf, 1, 4000) > 0 && read(ipc_fd, b, sizeof b) > 0) {}   /* closed when it exits */
    }
    close(ipc_fd);
    ipc_fd = -1;
}
#endif

static void status_refresh(void)
{
    char r[4096];
    Status s = { .fetch = -1, .speed = 100 };
    if (ipc("STATUS", r, sizeof r) == 0 && !strncmp(r, "OK", 2)) {
        s.ok = 1;
        char *save, *tok = strtok_r(r + 2, "\t", &save);
        while (tok) {
            char *eq = strchr(tok, '=');
            if (eq) {
                *eq = 0;
                const char *k = tok, *v = eq + 1;
                if (!strcmp(k, "st")) s.st = atoi(v);
                else if (!strcmp(k, "cur")) s.cur = atoi(v);
                else if (!strcmp(k, "n")) s.n = atoi(v);
                else if (!strcmp(k, "pos")) s.pos = atof(v);
                else if (!strcmp(k, "dur")) s.dur = atof(v);
                else if (!strcmp(k, "vol")) s.vol = atoi(v);
                else if (!strcmp(k, "shuf")) s.shuf = atoi(v);
                else if (!strcmp(k, "rep")) s.rep = atoi(v);
                else if (!strcmp(k, "qv")) s.qv = atoi(v);
                else if (!strcmp(k, "sleep")) s.sleep = atoi(v);
                else if (!strcmp(k, "speed")) s.speed = atoi(v);
                else if (!strcmp(k, "bt")) snprintf(s.bt, sizeof s.bt, "%s", v);
                else if (!strcmp(k, "fetch")) s.fetch = atoi(v);
                else if (!strcmp(k, "ferr")) snprintf(s.ferr, sizeof s.ferr, "%s", v);
                else if (!strcmp(k, "fnote")) snprintf(s.fnote, sizeof s.fnote, "%s", v);
                else if (!strcmp(k, "path")) snprintf(s.path, sizeof s.path, "%s", v);
                else if (!strcmp(k, "live")) s.live = atoi(v);
                else if (!strcmp(k, "ltitle")) snprintf(s.ltitle, sizeof s.ltitle, "%s", v);
                else if (!strcmp(k, "lname")) snprintf(s.lname, sizeof s.lname, "%s", v);
                else if (!strcmp(k, "spot")) s.spot = atoi(v);
                else if (!strcmp(k, "snd")) s.snd = atoi(v);
                else if (!strcmp(k, "sdev")) snprintf(s.sdev, sizeof s.sdev, "%s", v);
                else if (!strcmp(k, "title")) snprintf(s.title, sizeof s.title, "%s", v);
                else if (!strcmp(k, "artist")) snprintf(s.artist, sizeof s.artist, "%s", v);
                else if (!strcmp(k, "suser")) snprintf(s.suser, sizeof s.suser, "%s", v);
                else if (!strcmp(k, "salbum")) snprintf(s.salbum, sizeof s.salbum, "%s", v);
                else if (!strcmp(k, "scover")) snprintf(s.scover, sizeof s.scover, "%s", v);
            }
            tok = strtok_r(NULL, "\t", &save);
        }
    }
    S = s;
    /* after a seek, keep showing where it was sent until the player gets there */
    if (seek_hold_until_ > 0) {
        if (now_ms() > seek_hold_until_ || strcmp(S.path, seek_hold_path_) || fabs(S.pos - seek_hold_pos_) < 2.5)
            seek_hold_until_ = 0;
        else S.pos = seek_hold_pos_;
    }
}

/* ===================================================================== */
/* App state                                                               */
/* ===================================================================== */

static int wifi_ok_ = 1;        /* as of the last tick */
enum View { V_LIBRARY, V_ALBUM, V_ARTIST, V_PLAYLIST, V_GENRE, V_NOW, V_QUEUE, V_EMPTY, V_FOLDER, V_KEYBOARD, V_SEARCH, V_SETTINGS, V_UPLOAD, V_SERVERS, V_SRV_ADD, V_PANEL, V_INFO, V_PODCAST, V_POD_FIND, V_RAD_FIND, V_MARKS, V_EQ, V_TAGS };
typedef struct { int v, id, page; } Frame;

static Library *lib;
static Frame stack_[16];
static int depth_;
#define NTABS NTAB_KINDS
static int tab_, tab_page[NTABS];
static const int tab_order[NTABS] = { TAB_RECENT, TAB_ALBUMS, TAB_ARTISTS, TAB_SONGS, TAB_GENRES, TAB_PLAYLISTS, TAB_FOLDERS,
                                      TAB_PODCASTS, TAB_RADIO };
static const char *tab_names[NTABS] = { "Albums", "Artists", "Songs", "Playlists", "Folders", "Recent", "Genres", "Podcasts", "Radio" };
static int sleeping_, volpanel_;
static double volpanel_at;
static int exit_code_;
static int quit_, restart_;   /* restart_: start over once everything is closed */
static char ctx_kind[32] = "QUEUE", ctx_name[256] = "";

/* play order from the daemon, for the queue screen */
static int *order_;
static char **order_path_;   /* the same entries as paths: episodes and stations aren't in the library */
static int norder_, order_qv = -1;

#define TOP (stack_[depth_ - 1])

/* ---------- folders: the music folder as a tree, built from track paths ---------- */
typedef struct {
    char *path, *name;
    int parent;
    int *subs, nsubs;
    int *tracks, ntracks;   /* directly inside, in path order */
    int total;              /* tracks anywhere below */
} Folder;
static Folder *folders_;
static int nfolders_;

static int folder_of(const char *dir)
{
    for (int i = nfolders_ - 1; i >= 0; i--) if (!strcmp(folders_[i].path, dir)) return i;
    return -1;
}

static int folder_add(const char *dir)
{
    int f = folder_of(dir);
    if (f >= 0) return f;
    int parent = -1;
    if (strcmp(dir, MUSIC_DIR)) {
        char *up = path_dir(dir);
        parent = folder_add(up);
        free(up);
    }
    folders_ = xrealloc(folders_, sizeof(Folder) * (nfolders_ + 1));
    Folder *fd = &folders_[nfolders_];
    memset(fd, 0, sizeof *fd);
    fd->path = xstrdup(dir);
    fd->name = xstrdup(parent < 0 ? "Music" : path_base(dir));
    fd->parent = parent;
    if (parent >= 0) {
        Folder *p = &folders_[parent];
        p->subs = xrealloc(p->subs, sizeof(int) * (p->nsubs + 1));
        p->subs[p->nsubs++] = nfolders_;
    }
    return nfolders_++;
}

static void folders_free(void)
{
    for (int i = 0; i < nfolders_; i++) {
        free(folders_[i].path); free(folders_[i].name); free(folders_[i].subs); free(folders_[i].tracks);
    }
    free(folders_);
    folders_ = NULL;
    nfolders_ = 0;
}

static void folders_build(void)
{
    folders_free();
    folder_add(MUSIC_DIR);
    size_t ml = strlen(MUSIC_DIR);
    for (int t = 0; t < lib->ntracks; t++) {
        const char *p = lib->tracks[t].path;
        if (strncmp(p, MUSIC_DIR, ml) || p[ml] != '/') continue;
        char *dir = path_dir(p);
        int f = folder_add(dir);
        free(dir);
        Folder *fd = &folders_[f];
        fd->tracks = xrealloc(fd->tracks, sizeof(int) * (fd->ntracks + 1));
        fd->tracks[fd->ntracks++] = t;
        for (int a = f; a >= 0; a = folders_[a].parent) folders_[a].total++;
    }
    /* subfolders by name, ignoring case and a leading "The" */
    for (int i = 0; i < nfolders_; i++) {
        Folder *fd = &folders_[i];
        for (int a = 1; a < fd->nsubs; a++)
            for (int b = a; b > 0 && str_casecmp_natural(folders_[fd->subs[b - 1]].name, folders_[fd->subs[b]].name) > 0; b--) {
                int t = fd->subs[b]; fd->subs[b] = fd->subs[b - 1]; fd->subs[b - 1] = t;
            }
    }
}

/* every track under a folder, in path order (tracks are sorted by path) */
static int *folder_all(int f, int *n)
{
    const char *dir = folders_[f].path;
    size_t dl = strlen(dir);
    int *v = xmalloc(sizeof(int) * (folders_[f].total + 1));
    *n = 0;
    for (int t = 0; t < lib->ntracks; t++)
        if (!strncmp(lib->tracks[t].path, dir, dl) && lib->tracks[t].path[dl] == '/') v[(*n)++] = t;
    return v;
}

/* ---------- where long files were left (written by the daemon) ---------- */
typedef struct { char *path; double pos; } Resume;
static Resume *resume_;
static int nresume_;
static long resume_mtime = -1;

static void resume_reload(void)
{
    struct stat st;
    long m = stat(DATA_DIR "/resume.tsv", &st) ? 0 : (long)st.st_mtime;
    if (m == resume_mtime) return;
    resume_mtime = m;
    for (int i = 0; i < nresume_; i++) free(resume_[i].path);
    free(resume_);
    resume_ = NULL;
    nresume_ = 0;
    char *d;
    if (read_file(DATA_DIR "/resume.tsv", &d, NULL)) return;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        char *tab = strchr(line, '\t');
        if (tab) {
            resume_ = xrealloc(resume_, sizeof(Resume) * (nresume_ + 1));
            resume_[nresume_++] = (Resume){ xstrdup(tab + 1), atof(line) };
        }
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
}

static double resume_at(int track)
{
    for (int i = 0; i < nresume_; i++) if (!strcmp(resume_[i].path, lib->tracks[track].path)) return resume_[i].pos;
    return 0;
}


/* ---------- Recent: what was played lately, from the daemon's history ---------- */
typedef struct { int track; double pos; } RecentBook;
static RecentBook recent_books_[3];
static int nrecent_books_;
static int recent_albums_[6], nrecent_albums_;
static long recent_mtime = -1;

static void recent_reload(void)
{
    struct stat st;
    long m = stat(DATA_DIR "/history.tsv", &st) ? 0 : (long)st.st_mtime;
    resume_reload();
    if (m == recent_mtime && recent_mtime != -1) return;
    recent_mtime = m;
    nrecent_books_ = nrecent_albums_ = 0;
    char *d = NULL;
    size_t n = 0;
    int *seen_t = xcalloc(lib->ntracks + 1, sizeof(int)), *seen_a = xcalloc(lib->nalbums_all + 1, sizeof(int));
    if (!read_file(DATA_DIR "/history.tsv", &d, &n)) {
        /* walk newest first */
        char *end = d + n;
        while (end > d) {
            char *ls = end - 1;
            while (ls > d && ls[-1] != '\n') ls--;
            size_t ll = end - ls;
            char line[1200];
            if (ll >= sizeof line) ll = sizeof line - 1;
            memcpy(line, ls, ll); line[ll] = 0;
            char *nl = strchr(line, '\n'); if (nl) *nl = 0;
            end = ls;
            char *tab = strchr(line, '\t');
            if (!tab) continue;
            int t = library_find(lib, tab + 1);
            if (t < 0 || seen_t[t]) continue;
            seen_t[t] = 1;
            double pos = resume_at(t);
            if (lib->tracks[t].dur > 0 && pos >= lib->tracks[t].dur - 5) pos = 0;
            if (pos > 0 && nrecent_books_ < 3) recent_books_[nrecent_books_++] = (RecentBook){ t, pos };
            else if (pos <= 0) {
                int a = lib->tracks[t].alb;
                if (!seen_a[a] && a < lib->nalbums && nrecent_albums_ < 6) { seen_a[a] = 1; recent_albums_[nrecent_albums_++] = a; }
            }
            if (nrecent_books_ == 3 && nrecent_albums_ == 6) break;
        }
        free(d);
    }
    /* long files partway through but not in the history any more */
    for (int i = 0; i < nresume_ && nrecent_books_ < 3; i++) {
        int t = library_find(lib, resume_[i].path);
        if (t >= 0 && !seen_t[t] && resume_[i].pos > 0 && (lib->tracks[t].dur <= 0 || resume_[i].pos < lib->tracks[t].dur - 5)) { seen_t[t] = 1; recent_books_[nrecent_books_++] = (RecentBook){ t, resume_[i].pos }; }
    }
    free(seen_t); free(seen_a);
}

/* ---------- toast: a short note at the bottom ---------- */
static char toast_[200];
static double toast_until;

static void toast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(toast_, sizeof toast_, fmt, ap);
    va_end(ap);
    toast_until = now_ms() + 2500;
}

/* ---------- sheet: a menu that slides over the bottom of the screen ---------- */
enum SheetKind { SH_NONE, SH_ITEM, SH_PLAYLISTS, SH_SLEEP, SH_CONFIRM_DELETE, SH_CHOICE, SH_BT, SH_HOME };
enum SheetAct {
    SA_PLAY_NEXT = 1, SA_ADD_QUEUE, SA_ADD_PLAYLIST, SA_TO_PLAYLIST, SA_NEW_PLAYLIST, SA_GOTO_ALBUM,
    SA_GOTO_ARTIST, SA_PL_REMOVE, SA_PL_UP, SA_PL_DOWN, SA_Q_NEXT, SA_Q_REMOVE, SA_DELETE_PL,
    SA_DELETE_YES, SA_SLEEP, SA_MORE, SA_OPEN_FOLDER, SA_FILE_INFO, SA_KEEP_OFFLINE, SA_KEEP_PL, SA_UNKEEP_PL, SA_RADIO, SA_CHOICE,
    SA_BT_DEV, SA_BT_NEW, SA_BT_SCAN, SA_BT_POWER, SA_HOME_LIB, SA_HOME_KINDLE, SA_QUIT_ALL,
    SA_LYR_FIND, SA_LYR_FORGET, SA_ART_FIND, SA_ART_FORGET, SA_MARK_RENAME, SA_MARK_DELETE, SA_EDIT_TAGS,
    SA_POD_NEXT, SA_POD_QUEUE, SA_POD_GET, SA_POD_RMDL, SA_POD_PLAYED, SA_POD_ALLPLAYED, SA_POD_UNSUB, SA_POD_SHOW, SA_RAD_REMOVE,
};
typedef struct { char label[96]; int act, arg, on; } SheetItem;
static struct {
    int kind, page;
    char title[256], sub[256];
    SheetItem items[12];
    int n;
    int *tracks, ntracks;      /* what the menu is about */
    int view, view_id, pos;    /* where it was opened: for playlist/queue edits */
    int album, artist, playlist, folder;
    int choice;                /* SH_CHOICE: which setting (SetId) or sort (CH_SORT + tab) */
} sheet_;

static void sheet_close(void)
{
    sheet_.kind = SH_NONE;
    free(sheet_.tracks);
    sheet_.tracks = NULL;
    sheet_.ntracks = 0;
}

static void sheet_item(const char *label, int act, int arg, int on)
{
    if (sheet_.n >= (int)ARRAY_LEN(sheet_.items)) return;
    SheetItem *it = &sheet_.items[sheet_.n++];
    snprintf(it->label, sizeof it->label, "%s", label);
    it->act = act; it->arg = arg; it->on = on;
}

/* ---------- on-screen keyboard (naming things) ---------- */
enum { KB_PLAYLIST, KB_MARK, KB_MARK_RENAME, KB_PRESET, KB_SERVER,
       KB_EQ_HZ, KB_EQ_GAIN, KB_EQ_Q,
       KB_TAG };   /* what V_KEYBOARD names: its frame id */
static int marks_count(void);
static int sound_changed(void);
static int preset_now(char *name, size_t cap);
static void open_preset_choice(void);
static enum Present preset_pick(int v);
static void sound_own_toggle(void);
static void find_all_covers(void);
static void fmt_hz(char *out, size_t cap, int hz, int unit);
static void fmt_gain(char *out, size_t cap, int tenths);
static void open_eq_load(void);
static enum Present eq_load_pick(int v);
static char kb_text[TF_CAP];
static int kb_shift = 1;
static int kb_sym;                   /* the symbols layer */
static char kb_alt_[64];             /* the accents offered, one after another; empty when none */
static int *kb_tracks, kb_ntracks;   /* songs to put in the new playlist */

static void push(int v, int id)
{
    kb_sym = kb_alt_[0] = 0;
    kb_shift = v == V_KEYBOARD;
    if (depth_ < (int)ARRAY_LEN(stack_)) stack_[depth_++] = (Frame){ v, id, 0 };
}
static int upload_dirty_;
static int sleep_soft_;   /* asleep from the screen timer: a tap wakes it */
static double last_touch_;   /* for the screen sleep timer */
static int lib_dirty_;     /* files or server songs changed: reload at the library's top */
static void reload_library(void);
static void open_upload(void);
static int lib_reload_if_dirty(void);
static void open_servers(void);
static void open_panel(void);
static double draw_small_pill(cairo_t *cr, double xr, double y, const char *label, int filled, int act, int arg);
static void sheet_open(int kind, const char *title, const char *sub);
static void open_sort_choice(int tab);
static enum Present sort_set(int tab, int v);
static enum Present bt_sheet_act(int act, int arg);
static void open_bt_sheet(void);
#define CH_SORT 1000
#define CH_BOOK_SPEED 900
#define CH_TAG_FILL 800
#define CH_TAG_COVER 801
#define CH_TAG_LEAVE 802
static int tags_leaving(void);
static enum Present tag_choice(int id, int v);
static int artist_of_album(int a);
static void draw_tag_suggest(cairo_t *cr, double y);
static void tag_kb_sub(char *out, size_t cap);
static int lib_gen_;   /* bumped whenever lib is loaded again */
static void open_sleep_sheet(void);
static enum Present keep_offline(int album);
static int hlp_step_;
static void leave_upload(void)
{
    upload_stop();
    if (upload_take_changed()) upload_dirty_ = 1;
    if (upload_dirty_) { upload_dirty_ = 0; lib_dirty_ = 1; }
}
static void pop(void)
{
    if (depth_ > 1) {
        if (TOP.v == V_TAGS && tags_leaving()) return;
        if (TOP.v == V_UPLOAD) leave_upload();
        if (TOP.v == V_SRV_ADD) browse_cancel();   /* no waiting for a code nobody sees */
        if (TOP.v == V_SRV_ADD && hlp_step_ == 4) { local_helper_share(0); hlp_step_ = 0; }
        depth_--;
        lib_reload_if_dirty();
    }
}

static int cur_track(void) { return S.path[0] ? library_find(lib, S.path) : -1; }

static void save_context(void)
{
    FILE *f = fopen(DATA_DIR "/context", "w");
    if (f) { fprintf(f, "%s\n%s\n", ctx_kind, ctx_name); fclose(f); }
}
static void load_context(void)
{
    char *d;
    if (read_file(DATA_DIR "/context", &d, NULL)) return;
    char *nl = strchr(d, '\n');
    if (nl) {
        *nl = 0;
        snprintf(ctx_kind, sizeof ctx_kind, "%s", d);
        char *n2 = strchr(nl + 1, '\n');
        if (n2) *n2 = 0;
        snprintf(ctx_name, sizeof ctx_name, "%s", nl + 1);
    }
    free(d);
}

static void play_list(const int *tracks, int n, int start, int shuffle, const char *kind, const char *name)
{
    if (n <= 0) return;
    FILE *f = fopen(QUEUE_FILE, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", lib->tracks[tracks[i]].path);
    fclose(f);
    if (shuffle && start < 0) start = rand() % n;
    ipcf("LOAD %d %d %s", MAX(start, 0), shuffle, QUEUE_FILE);
    snprintf(ctx_kind, sizeof ctx_kind, "%s", kind);
    snprintf(ctx_name, sizeof ctx_name, "%s", name);
    save_context();
    status_refresh();
    push(V_NOW, 0);
}

static void load_order(void)
{
    char r[128];
    if (ipc("QUEUE", r, sizeof r)) return;
    for (int i = 0; order_path_ && i < norder_; i++) free(order_path_[i]);
    free(order_path_);
    order_path_ = NULL;
    free(order_);
    order_ = NULL;
    norder_ = 0;
    char *d;
    if (read_file(DATA_DIR "/playorder.m3u", &d, NULL)) return;
    int cap = 0;
    char *save, *line = strtok_r(d, "\n", &save);
    while (line) {
        if (norder_ == cap) { cap = cap ? cap * 2 : 64; order_ = xrealloc(order_, sizeof(int) * cap);
                              order_path_ = xrealloc(order_path_, sizeof(char *) * cap); }
        order_path_[norder_] = xstrdup(line);
        order_[norder_++] = library_find(lib, line);
        line = strtok_r(NULL, "\n", &save);
    }
    free(d);
    order_qv = S.qv;
}

/* ===================================================================== */
/* Hit regions                                                             */
/* ===================================================================== */

enum Act {
    A_NONE, A_TAB, A_OPEN_ALBUM, A_OPEN_ARTIST, A_OPEN_PLAYLIST, A_PLAY_SONG, A_SHUFFLE_SONGS,
    A_PLAY_IN_VIEW, A_PLAY_VIEW, A_SHUFFLE_VIEW, A_PAGE_PREV, A_PAGE_NEXT, A_BACK, A_CLOSE, A_NOW,
    A_TOGGLE, A_NEXT, A_PREV, A_SHUFFLE, A_REPEAT, A_SEEK, A_FAV, A_VOLPANEL, A_VOL_DOWN,
    A_VOL_UP, A_VOL_SET, A_QUEUE, A_JUMP, A_PLAYING_FROM, A_NOW_MENU, A_BT, A_RESCAN,
    A_OPEN_FOLDER, A_PLAY_FOLDER_TRACK, A_SLEEPMENU, A_SHEET, A_SHEET_CLOSE, A_KEY, A_KB_ALT, A_KB_CARET, A_KB_DONE, A_KB_CANCEL,
    A_SEARCH, A_SEARCH_FIELD, A_SEARCH_CLEAR, A_PLAY_SEARCH, A_NET_SEARCH, A_RESUME_BOOK, A_SETTINGS, A_SET, A_LYRICS, A_LYRICS_PAGE, A_UPLOAD, A_SET_DEC, A_SET_INC, A_SET_EQV, A_SET_BALV, A_SORT, A_OPEN_GENRE, A_OPEN_PANEL, A_PN_FL, A_PN_AMBER, A_PN_VOL, A_PN_WIFI, A_PN_BT, A_PN_BT_OPEN, A_PN_BT_POWER, A_PN_DARK, A_PN_SLEEP,
    A_PN_SETTINGS, A_PN_BACK, A_PN_CLOSE, A_PN_SCAN, A_PN_PAIR,
    A_SRV_SYNC, A_SRV_ONOFF, A_SRV_MORE, A_SRV_ADD, A_SRV_TYPE, A_SRV_FIELD, A_SRV_SIGNIN,
    A_SRV_PLEX, A_SRV_SHOW, A_SRV_WIFI, A_HLP_OPEN, A_HLP_PICK, A_HLP_SCAN, A_HLP_TYPE, A_HLP_NEXT, A_HLP_LOCAL, A_HLP_PHONE, A_HLP_DIGIT, A_KEEP_OFFLINE,
    /* podcasts and radio (ui_listen.c) */
    A_POD_FIND, A_RAD_FIND, A_POD_OPEN, A_POD_OPEN_HIT, A_POD_SUB, A_POD_EP, A_POD_DL, A_POD_REFRESH, A_POD_MORE, A_RAD_PLAY,
    A_RAD_HIT, A_RAD_SAVE, A_RAD_CHIP, A_FIND_FIELD, A_FIND_CLEAR, A_SKIP_BACK, A_SKIP_FWD, A_LIVE_FAV, A_SPEED,
    A_MARKS, A_MARK, A_MARK_ADD, A_MARK_SCOPE,   /* bookmarks (ui_marks.c) */
    A_EQ, A_EQ_DOT,   /* the equalizer (ui_eq.c) */
    A_TAG, A_TAG_PICK, A_TAG_OPEN,   /* the tag editor (ui_tags.c) */
};
typedef struct { Rect r; int act, arg, fb; } Hit;
static Hit hits[200];
static int nhits;

/* ui_listen.c: podcasts and radio */
enum { NK_TRACK, NK_POD, NK_RADIO, NK_SPOT };   /* NK_SPOT: the Spotify app plays here */
static int now_kind(void);
static void now_text(char *title, size_t tc, char *sub, size_t sc);
static void item_text(const char *path, char *title, size_t tc, char *sub, size_t sc, double *dur);
static cairo_surface_t *now_cover(int size);
static int now_station_saved(void);
static void ic_skip_secs(cairo_t *cr, Icon ic, int secs, int fwd);
static int listen_count(int tab);
static int listen_saved(void);
static void draw_podcasts_tab(cairo_t *cr, int page, int per);
static void draw_radio_tab(cairo_t *cr, int page, int per);
static void podcasts_shown(void);
static void open_show(const char *key);

static void hit(double x, double y, double w, double h, int act, int arg, int fb)
{
    if (nhits < (int)ARRAY_LEN(hits))
        hits[nhits++] = (Hit){ { (int)x, (int)y, (int)ceil(w), (int)ceil(h) }, act, arg, fb };
}
static Hit *hit_at(int x, int y)
{
    for (int i = nhits - 1; i >= 0; i--) {
        Rect r = hits[i].r;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return &hits[i];
    }
    return NULL;
}

/* ===================================================================== */
/* Shared pieces                                                           */
/* ===================================================================== */

static int pages_for(int n, int per) { return n <= 0 ? 1 : (n + per - 1) / per; }

static void draw_pager(cairo_t *cr, int page, int pages)
{
    if (pages <= 1) return;
    double cx = W / 2.0, cy = PAGER_Y + 48;
    if (W < 1200 && TOP.v == V_LIBRARY) cx = W - PADX - 47 - 200;   /* clear of the sort menu */
    char t[48];
    snprintf(t, sizeof t, "Page %d of %d", page + 1, pages);
    gray(cr, 0x44);
    text(cr, &T_META, cx, cy + 11, CENTER, 0, t);
    for (int side = 0; side < 2; side++) {
        double bx = side ? cx + 200 : cx - 200;
        int enabled = side ? page < pages - 1 : page > 0;
        gray(cr, enabled ? 0 : 0xbb);
        cairo_set_line_width(cr, 2);
        cairo_arc(cr, bx, cy, 47, 0, 2 * M_PI);
        cairo_stroke(cr);
        gray(cr, enabled ? 0 : 0x88);
        if (side) ic_chevron_right(cr, (Icon){ bx, cy, 44 });
        else ic_chevron_left(cr, (Icon){ bx, cy, 44 });
        if (enabled) hit(bx - 56, cy - 56, 112, 112, side ? A_PAGE_NEXT : A_PAGE_PREV, 0, 1);
    }
}

static void draw_mini(cairo_t *cr)
{
    if (!S.ok || !S.path[0]) return;
    int t = cur_track();
    double y0 = H - MINI_H;
    gray(cr, 0); cairo_rectangle(cr, 0, y0, W, MINI_H); cairo_fill(cr);
    /* progress sits inside the black band so the white fill never meets the page */
    gray(cr, 0x55); cairo_rectangle(cr, 0, y0 + 4, W, 6); cairo_fill(cr);
    double pct = S.dur > 0 ? CLAMP(S.pos / S.dur, 0, 1) : 0;
    pct = floor(pct * 50) / 50; /* step in 2% so the bar isn't redrawn every second */
    gray(cr, 0xff); cairo_rectangle(cr, 0, y0 + 4, W * pct, 6); cairo_fill(cr);

    double cy = y0 + 6 + (MINI_H - 6) / 2.0;
    cairo_surface_t *cov = t >= 0 ? art_album(lib, lib->tracks[t].alb, 112) : now_cover(112);
    char ntitle[300] = "", nsub[400] = "";
    if (t < 0) now_text(ntitle, sizeof ntitle, nsub, sizeof nsub);
    gfx_paint(cr, cov, PADX, cy - 56);
    gray(cr, 0xff); cairo_set_line_width(cr, 2);
    cairo_rectangle(cr, PADX + 1, cy - 55, 110, 110); cairo_stroke(cr);

    double bx_next = W - 48 - 56, bx_play = bx_next - 112 - 32;
    double tx = PADX + 112 + 32, tw = bx_play - 56 - 24 - tx;
    gray(cr, 0xff);
    text(cr, &T_MINI_T, tx, cy - 6, LEFT, tw, t >= 0 ? track_title(&lib->tracks[t]) : ntitle);
    gray(cr, 0xbb);
    if (t >= 0) {
        char sub[600];
        snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(&lib->tracks[t]), lib->albums[lib->tracks[t].alb].title);
        text(cr, &T_MINI_S, tx, cy + 38, LEFT, tw, sub);
    } else if (nsub[0]) text(cr, &T_MINI_S, tx, cy + 38, LEFT, tw, nsub);
    gray(cr, 0xff);
    if (S.st == ST_PLAYING) ic_pause(cr, (Icon){ bx_play, cy, 64 });
    else ic_play(cr, (Icon){ bx_play, cy, 64 });
    ic_skip(cr, (Icon){ bx_next, cy, 60 }, 1);
    hit(0, y0, bx_play - 56 - 8, MINI_H, A_NOW, 0, 0);
    hit(bx_play - 56, y0 + 6, 112, MINI_H - 6, A_TOGGLE, 0, 1);
    hit(bx_next - 56, y0 + 6, 112, MINI_H - 6, A_NEXT, 0, 1);
}

static void draw_back(cairo_t *cr, const char *label)
{
    double y = 24, h = 112;
    gray(cr, 0);
    ic_chevron_left(cr, (Icon){ 48 + 26, y + h / 2, 52 });
    double w = text(cr, &T_BACK, 48 + 56, y + h / 2 + 11, LEFT, 0, label);
    hit(24, y, 56 + w + 48, h, A_BACK, 0, 1);
}

static void cover_at(cairo_t *cr, cairo_surface_t *s, double x, double y, double size, double border)
{
    gfx_paint(cr, s, x, y);
    gray(cr, 0);
    cairo_set_line_width(cr, border);
    cairo_rectangle(cr, x + border / 2, y + border / 2, size - border, size - border);
    cairo_stroke(cr);
}

/* A grid of album covers, 3 across: two rows of them, or one where bigger text
 * leaves no room for a second. */
static int grid_rows(double top) { return (PAGER_Y + 30 - top) / 2 - 140 >= (CW - 64) / 3 * 0.75 ? 2 : 1; }
static int grid_per(double top) { return 3 * grid_rows(top); }
static void draw_album_grid(cairo_t *cr, const int *albums, int n, double top, int page)
{
    int rows = grid_rows(top), per = 3 * rows, cs = (CW - 2 * 32) / 3;
    cs = MIN(cs, (int)((PAGER_Y + 30 - top) / rows - 140));
    if (cs < 120) return;
    double step = (CW - cs) / 2.0;
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= n) break;
        Album *al = &lib->albums[albums ? albums[i] : i];
        double x = PADX + (k % 3) * step, y = top + (k / 3) * (cs + 140), tw = step - 32;
        cover_at(cr, art_album(lib, albums ? albums[i] : i, cs), x, y, cs, 2);
        if (al->remote) {   /* on a server: a small cloud in the corner */
            gray(cr, 0xff);
            cairo_new_sub_path(cr);
            cairo_arc(cr, x + cs - 40, y + cs - 40, 30, 0, 2 * M_PI);
            cairo_fill_preserve(cr);
            gray(cr, 0);
            cairo_set_line_width(cr, 2);
            cairo_stroke(cr);
            ic_cloud(cr, (Icon){ x + cs - 40, y + cs - 40, 40 });
        }
        if (k % 3 == 2) tw = cs + 20;
        gray(cr, 0);
        text(cr, &T_GRID_T, x, y + cs + 18 + 30, LEFT, tw, al->title);
        gray(cr, 0x55);
        text(cr, &T_GRID_S, x, y + cs + 18 + 30 + 40, LEFT, tw, al->artist);
        hit(x, y, cs, cs + 96, A_OPEN_ALBUM, albums ? albums[i] : i, 0);
    }
}

/* The picture at the start of a list row; the text moves over by ROW_IN. */
#define ROW_IN 76
static void row_glyph(cairo_t *cr, IconFn ic, double y, double h)
{
    gray(cr, 0);
    ic(cr, (Icon){ PADX + 26, y + h / 2, 46 });
}

static void row_divider(cairo_t *cr, double y)
{
    gray(cr, 0xdd);
    cairo_rectangle(cr, PADX, y - 2, CW, 2);
    cairo_fill(cr);
}

#include "ui_library.c"

#include "ui_now.c"

#include "ui_folder.c"

#include "ui_sheet.c"

#include "ui_update.c"
#include "ui_settings.c"

#include "ui_info.c"

#include "ui_media.c"

#include "ui_search.c"

/* ===================================================================== */
/* Empty library, scanning, sleep                                          */
/* ===================================================================== */

static void draw_empty(cairo_t *cr)
{
    int cs = CLAMP(H - 1140, 120, 520), dy = cs - 520;   /* the rest needs 1140 */
    cairo_surface_t *s = art_drawn(7, "Your music goes here", "Sleeve", cs, 1);
    cover_at(cr, s, (W - cs) / 2.0, 180, cs, 3);
    gray(cr, 0);
    text(cr, &T_H1, W / 2.0, 860 + dy, CENTER, CW, "Nothing to play yet");
    gray(cr, 0x44);
    int l = text_wrap(cr, &T_BODY, W / 2.0, 950 + dy, CW - 80, 52, 4, CENTER,
                      "Send some over Wi-Fi, or copy files to the music folder over USB.");
    double y = 950 + dy + l * 52 + 60;
    ic_close(cr, (Icon){ W - PADX - 40, 108, 56 });
    hit(W - PADX - 96, 52, 112, 112, A_CLOSE, 0, 1);
    double w1 = 40 + 40 + 14 + text_w(&T_BTN, "Look again") + 40, w2 = 80 + text_w(&T_BTN, "Upload over Wi-Fi");
    double x = (W - w1 - 20 - w2) / 2;
    gray(cr, 0);
    pill(cr, x, y, w1, 96, 1);
    gray(cr, 0xff);
    ic_refresh(cr, (Icon){ x + 40 + 20, y + 48, 40 });
    text(cr, &T_BTN, x + 40 + 40 + 14, y + 59, LEFT, 0, "Look again");
    hit(x, y, w1, 96, A_RESCAN, 0, 1);
    gray(cr, 0);
    pill(cr, x + w1 + 20, y, w2, 96, 0);
    text(cr, &T_BTN, x + w1 + 20 + w2 / 2, y + 59, CENTER, 0, "Upload over Wi-Fi");
    hit(x + w1 + 20, y, w2, 96, A_UPLOAD, 0, 1);
    /* nothing of your own needed for these */
    y += 96 + 64;
    gray(cr, 0x44);
    text(cr, &T_BODY, W / 2.0, y + 10, CENTER, CW, "Or listen to something now:");
    y += 50;
    double w3 = 80 + text_w(&T_BTN, "Internet radio"), w4 = 80 + text_w(&T_BTN, "Podcasts");
    x = (W - w3 - 20 - w4) / 2;
    gray(cr, 0);
    pill(cr, x, y, w3, 96, 0);
    text(cr, &T_BTN, x + w3 / 2, y + 59, CENTER, 0, "Internet radio");
    hit(x, y, w3, 96, A_TAB, TAB_RADIO, 1);
    pill(cr, x + w3 + 20, y, w4, 96, 0);
    text(cr, &T_BTN, x + w3 + 20 + w4 / 2, y + 59, CENTER, 0, "Podcasts");
    hit(x + w3 + 20, y, w4, 96, A_TAB, TAB_PODCASTS, 1);
}

static double scan_last;
static void scan_progress(int found, void *ud)
{
    (void)ud;
    if (now_ms() - scan_last < 700) return;
    scan_last = now_ms();
    cairo_t *cr = gfx_cr();
    gray(cr, 0xff); cairo_paint(cr);
    gray(cr, 0);
    text(cr, &T_HERO, W / 2.0, H / 2.0 - 40, CENTER, 0, "Sleeve");
    char t[64];
    snprintf(t, sizeof t, "Reading your library \xe2\x80\xa6 %d songs", found);
    gray(cr, 0x44);
    text(cr, &T_SUB, W / 2.0, H / 2.0 + 50, CENTER, 0, t);
    gfx_present(P_UPDATE);
}

static void draw_sleep(cairo_t *cr)
{
    double m = 48;
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    cairo_rectangle(cr, m + 1.5, m + 1.5, W - 2 * m - 3, H - 2 * m - 3);
    cairo_stroke(cr);
    int t = cur_track();
    Track *tk = t >= 0 ? &lib->tracks[t] : NULL;
    double cs = 880, cx = (W - cs) / 2, top = m + 72;
    Style over = { F_INTER_MED, 26, 0.3, 0 };
    gray(cr, 0);
    if (!S.path[0]) {
        text(cr, &over, W / 2.0, top + 26, CENTER, 0, "SLEEVE");
        cover_at(cr, art_drawn(7, "Sleeve", "Music for Kindle", (int)cs, 1), cx, top + 56, cs, 3);
    } else {
        text(cr, &over, W / 2.0, top + 26, CENTER, 0, S.st == ST_PLAYING ? "NOW PLAYING" : "PAUSED");
        cairo_surface_t *cov = tk ? art_album(lib, tk->alb, (int)cs) : now_cover((int)cs);
        cover_at(cr, cov, cx, top + 56, cs, 3);
        gray(cr, 0);
        double y = top + 56 + cs + 120;
        char ntitle[300] = "", nsub[400] = "";
        if (!tk) now_text(ntitle, sizeof ntitle, nsub, sizeof nsub);
        int lines = text_wrap(cr, &T_POSTER, W / 2.0, y, W - 2 * m - 176, 96, 2, CENTER, tk ? track_title(tk) : ntitle);
        y += (lines - 1) * 96 + 64;
        if (!tk && nsub[0]) {
            gray(cr, 0x44);
            text(cr, &T_SUB, W / 2.0, y, CENTER, W - 2 * m - 176, nsub);
        }
        if (tk) {
            char sub[600];
            snprintf(sub, sizeof sub, "%s \xc2\xb7 Track %d of %d", track_artist(tk), S.cur + 1, S.n);
            gray(cr, 0x44);
            text(cr, &T_SUB, W / 2.0, y, CENTER, W - 2 * m - 176, sub);
        }
        double pct = S.dur > 0 ? CLAMP(S.pos / S.dur, 0, 1) : 0;
        gray(cr, 0xbb); cairo_rectangle(cr, (W - 560) / 2.0, y + 44, 560, 6); cairo_fill(cr);
        gray(cr, 0); cairo_rectangle(cr, (W - 560) / 2.0, y + 44, 560 * pct, 6); cairo_fill(cr);
    }
    gray(cr, 0x55);
    text(cr, &T_SMALL, W / 2.0, H - m - 64, CENTER, 0, sleep_soft_ && S.st == ST_PLAYING ? "Tap anywhere to wake" : "Press the power button to wake");
}

#include "ui_listen.c"

/* ===================================================================== */
/* Frame                                                                   */
/* ===================================================================== */


/* ===================================================================== */
/* Status bar: an opt-in strip on top, like a phone's                     */
/* ===================================================================== */

#define SB_H 60
static int sb_batt_ = -1, sb_charging_, sb_wifi_;
static long sb_read_min_ = -1;

static int read_sys_int(const char *path)
{
    char b[32] = "";
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int ok = fgets(b, sizeof b, f) != NULL;
    fclose(f);
    return ok ? atoi(b) : -1;
}

/* Cheap reads from sysfs, once a minute, not the slow lipc services. */
static void sb_read(void)
{
    long m = (long)(time(NULL) / 60);
    if (m == sb_read_min_) return;
    sb_read_min_ = m;
#if defined(SLEEVE_HOST) || defined(SLEEVE_WEB)
    sb_batt_ = 82; sb_charging_ = 1; sb_wifi_ = 1;
#else
    sb_batt_ = read_sys_int("/sys/class/power_supply/bd71827_bat/capacity");
    char st[32] = "", op[16] = "";
    FILE *f = fopen("/sys/class/power_supply/bd71827_bat/status", "r");
    if (f) { if (!fgets(st, sizeof st, f)) st[0] = 0; fclose(f); }
    sb_charging_ = !strncmp(st, "Charging", 8) || !strncmp(st, "Full", 4);
    f = fopen("/sys/class/net/wlan0/operstate", "r");
    if (f) { if (!fgets(op, sizeof op, f)) op[0] = 0; fclose(f); }
    sb_wifi_ = !strncmp(op, "up", 2);
#endif
}

static void draw_status_bar(cairo_t *cr)
{
    static const Style T_SB = { F_INTER_SEMI, 28, 0, 0 };
    sb_read();
    double cy = SB_H / 2.0, base = cy + 10;
    gray(cr, 0xff); cairo_rectangle(cr, 0, 0, W, SB_H); cairo_fill(cr);
    gray(cr, 0xcc); cairo_rectangle(cr, 0, SB_H - 2, W, 2); cairo_fill(cr);
    gray(cr, 0);

    /* left: the time, then what Sleeve is doing */
    char t[16];
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(t, sizeof t, "%l:%M", &tm);
    double x = PADX - 6 + text(cr, &T_SB, PADX - 6 + (t[0] == ' ' ? -text_w(&T_SB, " ") : 0), base, LEFT, 0, t[0] == ' ' ? t + 1 : t) + 22;
    if (S.ok && S.st == ST_PLAYING) { ic_play(cr, (Icon){ x + 12, cy, 26 }); x += 40; }
    else if (S.ok && S.st == ST_PAUSED) { ic_pause(cr, (Icon){ x + 12, cy, 26 }); x += 40; }
    if (S.ok && S.sleep > 0) {
        char sl[16];
        snprintf(sl, sizeof sl, "%d min", (S.sleep + 59) / 60);
        ic_clock(cr, (Icon){ x + 13, cy, 28 });
        text(cr, &T_SB, x + 34, base, LEFT, 0, sl);
    }

    /* right: battery, then Bluetooth and Wi-Fi */
    double xr = W - PADX + 6;
    if (sb_batt_ >= 0) {
        double bw = 46, bh = 24, bx = xr - bw - 5, by = cy - bh / 2;
        cairo_set_line_width(cr, 2.5);
        cairo_rectangle(cr, bx, by, bw, bh); cairo_stroke(cr);
        cairo_rectangle(cr, bx + bw + 1, cy - 5, 4, 10); cairo_fill(cr);
        cairo_rectangle(cr, bx + 4, by + 4, (bw - 8) * CLAMP(sb_batt_, 0, 100) / 100.0, bh - 8); cairo_fill(cr);
        if (sb_charging_) {   /* a bolt cut out of the fill */
            gray(cr, 0xff);
            cairo_move_to(cr, bx + bw / 2 + 3, by + 1); cairo_line_to(cr, bx + bw / 2 - 7, cy + 2);
            cairo_line_to(cr, bx + bw / 2, cy + 1); cairo_line_to(cr, bx + bw / 2 - 3, by + bh - 1);
            cairo_line_to(cr, bx + bw / 2 + 7, cy - 2); cairo_line_to(cr, bx + bw / 2, cy - 1); cairo_close_path(cr);
            cairo_fill_preserve(cr);
            gray(cr, 0); cairo_set_line_width(cr, 1.5); cairo_stroke(cr);
        }
        char b[16];
        snprintf(b, sizeof b, "%d%%", sb_batt_);
        xr = bx - 12 - text(cr, &T_SB, bx - 12, base, RIGHT, 0, b) - 24;
    }
    if (S.ok && S.bt[0]) { ic_bluetooth(cr, (Icon){ xr - 14, cy, 30 }); xr -= 46; }
    if (sb_wifi_) ic_wifi(cr, (Icon){ xr - 16, cy, 32 });
    hit(0, -SB_H, W, SB_H, A_OPEN_PANEL, 0, 0);   /* in the shifted frame the strip sits above 0 */
}

static int sb_on(void) { return cfg.status_bar && TOP.v != V_PANEL; }
/* hits live in page coordinates; the screen has the strip on top of them */
static Rect on_screen(Rect r) { if (sb_on()) r.y += SB_H; return gfx_rect_px(r); }

/* The quick panel is the Kindle's own, with everything on one page. */
static double page_zoom(void) { return TOP.v == V_PANEL ? 1 : text_zoom[cfg.text_size]; }

static void render(void)
{
    kb_drawn_ = 0;
    cairo_t *cr = gfx_cr();
    nhits = 0;
    gray(cr, 0xff);
    cairo_paint(cr);
    gfx_set_zoom(page_zoom());
    if (sleeping_) {   /* a picture more than a page: always at its own size */
        gfx_set_zoom(1);
        draw_sleep(cr);
        return;
    }
    int sb = sb_on();
    if (sb) {   /* every screen lays out in a shorter page below the strip */
        H -= SB_H;
        cairo_save(cr);
        cairo_translate(cr, 0, SB_H);
    }
    draw_view(cr);
    if (sheet_.kind != SH_NONE) draw_sheet(cr);
    if (toast_[0] && now_ms() < toast_until) draw_toast(cr);
    if (sb) {
        cairo_restore(cr);
        H += SB_H;
        cairo_save(cr);
        draw_status_bar(cr);
        cairo_restore(cr);
    }
}

#include "ui_marks.c"
#include "ui_sound.c"
#include "ui_eq.c"
#include "ui_found.c"
#include "ui_tags.c"

static void draw_view(cairo_t *cr)
{
    switch (TOP.v) {
    case V_LIBRARY: draw_library(cr); break;
    case V_ALBUM: case V_PLAYLIST: case V_GENRE: draw_tracklist(cr); break;
    case V_ARTIST: draw_artist(cr); break;
    case V_NOW: draw_now(cr); break;
    case V_QUEUE: draw_queue(cr); break;
    case V_EMPTY: draw_empty(cr); break;
    case V_FOLDER: draw_folder(cr); break;
    case V_KEYBOARD: draw_keyboard(cr); break;
    case V_EQ: draw_eq(cr); break;
    case V_TAGS: draw_tags(cr); break;
    case V_SEARCH: draw_search(cr); break;
    case V_SETTINGS: draw_settings(cr); break;
    case V_UPLOAD: draw_upload(cr); break;
    case V_SERVERS: draw_servers(cr); break;
    case V_SRV_ADD: draw_srv_add(cr); break;
    case V_PANEL: draw_panel(cr); break;
    case V_INFO: draw_info(cr); break;
    case V_PODCAST: draw_show(cr); break;
    case V_POD_FIND: draw_pod_find(cr); break;
    case V_RAD_FIND: draw_rad_find(cr); break;
    case V_MARKS: draw_marks(cr); break;
    }
}

static void show(enum Present p)
{
    double t0 = now_ms();
    render();
    input_rollover(kb_drawn_ && sheet_.kind == SH_NONE);
    double t1 = now_ms();
    gfx_present(p);
    if (now_ms() - t0 > 150) logmsg("frame: render %.0f ms, present %.0f ms", t1 - t0, now_ms() - t1);
}

/* What on screen depends on the player status; redraw only when it changes. */
static int lazy(void);
static void status_signature(char *sig, size_t n)
{
    int calm = lazy();   /* nobody has touched it for a while: the time moves on every half minute */
    int v = sleeping_ ? -1 : TOP.v;
    if (v == V_NOW)
        snprintf(sig, n, "%d|%s|%d|%d|%d|%d|%d|%s|%d|%d|%s|%s|%d|%.200s|%d", v, S.path, S.st,
                 calm && cfg.progress_rate != PROGRESS_TRACK ? (int)S.pos / 30 : cfg.progress_rate == PROGRESS_SECOND ? (int)S.pos : cfg.progress_rate == PROGRESS_10S ? (int)S.pos / 10 : 0,
                 (int)S.dur, S.shuf, S.rep, S.bt,
                 volpanel_ ? S.vol : -1, S.speed * 100 + S.fetch / 10, S.ferr, S.fnote, S.live, S.ltitle,
                 now_kind() == NK_RADIO ? now_station_saved() : now_kind() == NK_SPOT ? S.scover[0] + (int)strlen(S.lname) : 0);
    else if (v == V_QUEUE)
        snprintf(sig, n, "%d|%s|%d|%d|%d|%d|%d", v, S.path, S.st, S.cur, S.qv, S.shuf, S.rep);
    else if (v == -1)
        snprintf(sig, n, "%d|%s|%d|%s", v, S.path, S.st, S.scover);
    else if (v == V_PANEL) {
        char p[600];
        panel_sig(p, sizeof p);
        snprintf(sig, n, "%d|%s|%s|%d", v, p, S.path, S.st);
    }
    else if (v == V_SERVERS || v == V_SRV_ADD || (v >= 0 && on_server_page())) {
        Browse *b;
        browse_lock(&b);
        int g = b->gen, busy = b->busy;
        browse_unlock();
        SyncStatus ss;
        sync_status(&ss);
        DownloadStatus d;
        download_status(&d);
        uint32_t hh = (uint32_t)(wifi_ok_ ? 0 : 1 + net_wanted()) * 7919u ^ fnv1a(ss.note) ^ fnv1a(d.note) ^ fnv1a(hlp_code_) ^ (uint32_t)hlp_step_;
        for (int i = 0; v != V_SRV_ADD && i < nsrv_; i++) {
            if (srv_[i].type != SRV_HELPER) continue;
            HelperStatus hs;
            helper_status(&srv_[i], &hs);
            char k[700];
            snprintf(k, sizeof k, "%d|%d|%d|%d|%d|%s|%s|%s|%s", hs.ok, hs.songs, hs.ready, hs.waiting, hs.syncing,
                     hs.sync_text, hs.current, hs.stage, hs.err);
            hh = hh * 31 + fnv1a(k);
        }
        snprintf(sig, n, "%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%s|%s|%u", v, g, busy, ss.running, ss.phase, ss.done / 50, ss.finished,
                 d.queued, d.track, d.total > 0 ? (int)(d.bytes * 10 / d.total) : 0, d.failed, TOP.id, S.path, ss.err, hh);
    }
    else if (v == V_UPLOAD) {
        UploadStatus u;
        upload_status(&u);
        snprintf(sig, n, "%d|%d|%d|%d|%s|%d|%d", v, u.running, u.clients, u.files_done, u.current,
                 u.cur_total ? (int)(u.cur_done * 20 / u.cur_total) : 0, u.bad_codes >= 10);
    }
    else
        snprintf(sig, n, "%d|%s|%d|%d|%u|%.100s|%d|%d|%s", v, S.path, S.st, S.dur <= 0 ? 0 : calm && S.dur < 1500 ? (int)S.pos / 30 : (int)(S.pos / S.dur * 50),
                 listen_sig() ^ (v == V_SETTINGS ? fnv1a(S.bt) ^ fnv1a(S.sdev) * 31 ^ (uint32_t)S.snd : 0),
                 S.ltitle, S.scover[0] != 0, v == V_SETTINGS ? S.spot : 0, v == V_SETTINGS ? S.suser : "");
}

#include "ui_from.c"
#include "ui_actions.c"

/* ===================================================================== */
/* Sleep (power button)                                                    */
/* ===================================================================== */

static char fl_saved[16] = "";

#include "ui_power.c"

/* soft: the screen-sleep timer. It leaves the light at its faintest, so the
 * Kindle can still be found in a dark room, and any tap wakes it. The power
 * button (soft 0) turns the light off. */
static void go_to_sleep(int soft)
{
    sleeping_ = 1;
    slept_at_ = now_ms();
    sleep_soft_ = soft;
    tell_screen();
    volpanel_ = 0;
    run_cmd("lipc-get-prop com.lab126.powerd flIntensity 2>/dev/null", fl_saved, sizeof fl_saved);
    run_cmd(soft && atoi(fl_saved) > 0 ? "lipc-set-prop com.lab126.powerd flIntensity 1 2>/dev/null"
                                        : "lipc-set-prop com.lab126.powerd flIntensity 0 2>/dev/null", NULL, 0);
    status_refresh();
    render();
    gfx_present(P_FLASH);
}

static double redraw_at_;   /* after a suspend the Kindle may still draw something of its own */

static void wake_up(void)
{
    sleeping_ = 0;
    tell_screen();
    status_refresh();
    render();
    gfx_present(P_FLASH);
    if (suspended_) redraw_at_ = now_ms() + 2500;
    power_hold();
    if (fl_saved[0]) {
        char cmd[96];
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.powerd flIntensity %d 2>/dev/null", atoi(fl_saved));
        run_cmd(cmd, NULL, 0);
    }
}

/* ===================================================================== */

static void on_signal(int sig) { (void)sig; quit_ = 1; }

#if defined(__arm__) && !defined(SLEEVE_HOST)
#include <ucontext.h>
/* A crash leaves the program counter and caller in ui.log, so it can be found
 * again with nm on an unstripped build. */
static void on_crash(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = ctx;
    logmsg("crash: signal %d at pc %08lx lr %08lx addr %p", sig, (unsigned long)uc->uc_mcontext.arm_pc,
           (unsigned long)uc->uc_mcontext.arm_lr, si->si_addr);
    extern char __executable_start[], etext[];
    unsigned long *sp = (unsigned long *)uc->uc_mcontext.arm_sp;
    for (int i = 0, k = 0; i < 2048 && k < 16; i++)
        if (sp[i] > (unsigned long)__executable_start && sp[i] < (unsigned long)etext) { logmsg("crash:  stack %08lx", sp[i]); k++; }
    FILE *m = fopen("/proc/self/maps", "r");
    char line[300];
    while (m && fgets(line, sizeof line, m))
        if (strstr(line, "r-xp")) logmsg("crash: map %s", line);
    if (m) fclose(m);
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

/* Swipe up from the bottom: back to the library, or out to the Kindle. */
/* The Kindle home screen is the default: it goes ahead after a short count
 * unless another choice is tapped or the dialog is closed. */
#define HOME_COUNT_MS 3000
static double home_at_;
static int home_shown_;

static void build_home_sheet(int secs)
{
    sheet_open(SH_HOME, "Go to", "Leaving Sleeve keeps the music playing; Quit stops it");
    if (depth_ > 1) sheet_item("Library", SA_HOME_LIB, 0, 0);
    char l[64];
    snprintf(l, sizeof l, "Kindle home screen \xc2\xb7 %d", secs);
    sheet_item(l, SA_HOME_KINDLE, 0, 1);
    sheet_item("Quit Sleeve and stop the music", SA_QUIT_ALL, 0, 0);
}

static void open_home_sheet(void)
{
    home_at_ = now_ms() + HOME_COUNT_MS;
    home_shown_ = HOME_COUNT_MS / 1000;
    build_home_sheet(home_shown_);
}

/* Ticks the count down; 1 when the screen needs redrawing. */
static int home_tick(void)
{
    if (sheet_.kind != SH_HOME) return 0;
    double left = home_at_ - now_ms();
    if (left <= 0) { sheet_close(); quit_ = 1; return 1; }
    int secs = (int)ceil(left / 1000);
    if (secs == home_shown_) return 0;
    home_shown_ = secs;
    build_home_sheet(secs);
    return 1;
}

/* What the main loop remembers between two turns. The browser demo has no
 * loop of its own to run: the page calls ui_turn() when the time it asked for
 * is up, or something was touched. */
static struct {
    char sig[1400], nsig[1400];
    int dragging, swallow_up;
    Hit drag_hit;
    double drag_shown;
    int down, dx0, dy0, long_fired, long_checked, moved_far;
    double down_at;
    Hit pressed;
    int have_pressed;
    double next_tick;
    Hit key;          /* the keyboard key under the finger */
    double repeat_at; /* delete held down: when it deletes again */
    int repeats;
} M_;

/* 0 when the screen is up. */
static int ui_open(void)
{
    signal(SIGTERM, on_signal);
#if defined(__arm__) && !defined(SLEEVE_HOST)
    {
        struct sigaction sa = { 0 };
        sa.sa_sigaction = on_crash;
        sa.sa_flags = SA_SIGINFO;
        sigaction(SIGSEGV, &sa, NULL);
        sigaction(SIGBUS, &sa, NULL);
    }
#endif
    signal(SIGINT, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGPIPE, SIG_IGN);
    srand((unsigned)time(NULL));
    mkdir_p(DATA_DIR);
    mkdir_p(MUSIC_DIR);
    log_open(DATA_DIR "/ui.log");
    logmsg("sleeve %s starting", SLEEVE_VERSION);

    char fonts[600];
    snprintf(fonts, sizeof fonts, "%s/fonts", app_dir());
    if (screen_open() || fonts_load(fonts)) return 1;
    if (input_open(W, H)) logmsg("no touchscreen found");

    settings_load();
    apply_display();
    tab_ = cfg.start_tab;
    scan_progress(0, NULL);
    lib_gen_++;
    lib = library_load(scan_progress, NULL);
    folders_build();
    load_context();
    push(lib->ntracks || listen_saved() ? V_LIBRARY : V_EMPTY, 0);
    if (TOP.v == V_LIBRARY && tab_ == TAB_PODCASTS) podcasts_shown();
    status_refresh();
    if (S.st == ST_PLAYING && lib->ntracks && cfg.start_view == START_NOW) push(V_NOW, 0);
    update_greet();
    show(P_FLASH);
    servers_autosync();

    last_touch_ = now_ms();
    memset(&M_, 0, sizeof M_);
    status_signature(M_.sig, sizeof M_.sig);
    M_.next_tick = now_ms() + 1000;
    return 0;
}

/* Milliseconds until a turn is due even if nothing happens. */
static int ui_wait(void)
{
    int timeout = (int)MAX(0, M_.next_tick - now_ms());
    if (M_.down && !M_.long_checked && !M_.moved_far) timeout = MIN(timeout, 50);
    if (M_.repeat_at > 0 && M_.down) timeout = MIN(timeout, (int)MAX(0, M_.repeat_at - now_ms()));
    if (toast_[0]) timeout = MIN(timeout, (int)MAX(0, toast_until - now_ms()) + 10);
    return timeout;
}

/* One look around: touches, then whatever is due. news: the player said
 * something changed; opened: the Kindle woke by its cover. */
static void ui_turn(int news, int opened)
{
    if (news) { watch_read(); M_.next_tick = MIN(M_.next_tick, now_ms()); }

    InputEvent ev[32];
    int n = input_read(ev, 32);
    if (opened && sleeping_ && n == 0) {   /* woken by its cover, not by our button */
        char b[128];
        if (read(wait_fd_, b, sizeof b) > 0) { last_touch_ = now_ms(); wake_up(); status_signature(M_.sig, sizeof M_.sig); }
        else wait_stop();
    }
    if (n > 0) {
        if (lazy()) M_.next_tick = now_ms();
        last_touch_ = now_ms();
    }
    enum Present pending = -1;
    for (int i = 0; i < n; i++) {
        InputEvent *e = &ev[i];
        if (e->type == IN_POWER) {
            if (sleeping_) wake_up(); else go_to_sleep(0);
            M_.next_tick = now_ms();
            M_.down = 0; M_.have_pressed = 0;
            continue;
        }
        if (sleeping_ && sleep_soft_ && e->type == IN_DOWN) { wake_up(); M_.next_tick = now_ms(); M_.down = 0; M_.have_pressed = 0; M_.swallow_up = 1; continue; }
        if (sleeping_) continue;
        e->x = (int)gfx_unpx(e->x);
        e->y = (int)gfx_unpx(e->y);
        if (M_.swallow_up) { if (e->type == IN_UP) M_.swallow_up = 0; continue; }   /* the tap that woke it does nothing else */
        if (sb_on()) e->y -= SB_H;   /* touches line up with the shifted page */
        if (e->type == IN_DOWN) {
            M_.down = 1; M_.dx0 = e->x; M_.dy0 = e->y; M_.down_at = now_ms();
            M_.long_fired = M_.long_checked = M_.moved_far = 0;
            Hit *h = hit_at(e->x, e->y);
            M_.key = h && h->act == A_KEY ? *h : (Hit){ 0 };
            M_.repeat_at = 0;
            M_.repeats = 0;
            M_.have_pressed = 0;
            M_.dragging = h && sheet_.kind == SH_NONE && is_draggable(h);
            if (M_.dragging) { M_.drag_hit = *h; M_.long_checked = 1; }
            if (h && h->fb && h->r.w * h->r.h < 1300 * 200) {
                M_.pressed = *h;
                M_.have_pressed = 1;
                screen_feedback(on_screen(h->r));
            }
        } else if (e->type == IN_MOVE && M_.down) {
            if (abs(e->x - M_.dx0) > 40 || abs(e->y - M_.dy0) > 40) M_.moved_far = 1;
            if (M_.dragging && now_ms() - M_.drag_shown > 120) {   /* e-ink can't keep up with every move */
                enum Present p = drag_preview(&M_.drag_hit, e->x, e->y);
                if (p != (enum Present)-1) { show(p); status_signature(M_.sig, sizeof M_.sig); M_.drag_shown = now_ms(); }
            }
        } else if (e->type == IN_UP && M_.down && M_.dragging) {
            M_.down = 0;
            M_.dragging = 0;
            drag_y_ = e->y;
            enum Present p = act(&M_.drag_hit, e->x);
            pending = p != (enum Present)-1 ? p : P_UPDATE;
        } else if (e->type == IN_UP && M_.down) {
            M_.down = 0;
            int ddx = e->x - M_.dx0, ddy = e->y - M_.dy0;
            (void)M_.down_at;
            enum Present p = -1;
            M_.repeat_at = 0;
            if (M_.long_fired) {
                /* the press already opened its menu; lifting on an accent picks it */
                Hit *h = kb_alt_[0] ? hit_at(e->x, e->y) : NULL;
                if (h && h->act == A_KB_ALT) p = act(h, e->x);
            } else if (M_.key.act == A_KEY && abs(ddx) < 130 && abs(ddy) < 130) {
                p = act(&M_.key, e->x);   /* a quick tap may slide: the key it landed on counts */
            } else if (sheet_.kind != SH_NONE || TOP.v == V_KEYBOARD) {
                if (sheet_.kind != SH_NONE && ddy > 200 && ddy > 2 * abs(ddx)) { sheet_close(); p = P_UPDATE; }
                else if (abs(ddx) < 40 && abs(ddy) < 40) { Hit *h = hit_at(M_.dx0, M_.dy0); if (h) p = act(h, e->x); }
            } else if (TOP.v == V_PANEL && TOP.id == 0 && ddy < -150 && -ddy > 2 * abs(ddx)) {
                while (TOP.v == V_PANEL) depth_--;
                p = P_NAV;   /* swipe up: the panel goes away */
            } else if (M_.dy0 < 100 && ddy > 150 && ddy > 2 * abs(ddx) && TOP.v != V_PANEL) {
                open_panel(); p = P_NAV;   /* swipe down from the top edge: the quick panel */
            } else if (depth_ > 1 && ((M_.dx0 < 70 && ddx > 140) || (M_.dx0 > W - 70 && ddx < -140)) && abs(ddx) > 2 * abs(ddy)) {
                volpanel_ = 0; pop(); p = P_NAV;   /* swipe in from either side edge: back */
            } else if (M_.dy0 > H - (sb_on() ? SB_H : 0) - 90 && ddy < -150 && -ddy > 2 * abs(ddx)) {
                open_home_sheet(); p = P_UPDATE;   /* swipe up from the bottom edge: where to? */
            } else if (abs(ddx) > 140 && abs(ddx) > 2 * abs(ddy)) {
                /* horizontal swipe: page through lists, change track on Now Playing */
                if (TOP.v == V_NOW) { ipcf(ddx < 0 ? "NEXT" : "PREV"); status_refresh(); p = P_UPDATE; }
                else { page_turn(ddx < 0 ? 1 : -1); p = P_NAV; }
            } else if (ddy > 200 && ddy > 2 * abs(ddx) && (TOP.v == V_NOW || TOP.v == V_QUEUE)) {
                pop(); p = P_NAV;
            } else if (abs(ddx) < 40 && abs(ddy) < 40) {
                Hit *h = hit_at(M_.dx0, M_.dy0);
                if (h) p = act(h, e->x);
            }
            if (kb_alt_[0] && !M_.long_fired && p == (enum Present)-1) { kb_alt_[0] = 0; p = P_FAST; }   /* a tap beside the accents */
            if (M_.have_pressed) screen_mark_dirty(on_screen(M_.pressed.r));
            M_.have_pressed = 0;
            if (p == (enum Present)-1 && pending == (enum Present)-1) p = P_UPDATE; /* undo feedback */
            if (p != (enum Present)-1) pending = p;
        }
    }
    if (quit_) return;
    if (M_.down && !M_.long_checked && !M_.moved_far && !sleeping_ && sheet_.kind == SH_NONE && (TOP.v != V_KEYBOARD || M_.key.act == A_KEY) &&
        now_ms() - M_.down_at > (M_.key.act == A_KEY ? 420 : 550)) {
        M_.long_checked = 1;
        Hit *h = M_.key.act == A_KEY ? &M_.key : hit_at(M_.dx0, M_.dy0);
        if (M_.key.act == A_KEY && M_.key.arg == KC_DEL) {
            M_.long_fired = 1;
            M_.repeat_at = now_ms();
        } else if (M_.key.act == A_KEY ? kb_hold(h) : h && long_press(h)) {
            M_.long_fired = 1;
            if (M_.have_pressed) screen_mark_dirty(on_screen(M_.pressed.r));
            M_.have_pressed = 0;
            pending = M_.key.act == A_KEY ? P_FAST : P_UPDATE;
        }
    }
    if (M_.repeat_at > 0 && M_.down && now_ms() >= M_.repeat_at) {   /* letters first, then whole words */
        if (kb_delete(++M_.repeats > 12)) { kb_changed(); pending = P_FAST; }
        M_.repeat_at = now_ms() + (M_.repeats > 12 ? 320 : 110);
    }
    if (toast_[0] && now_ms() >= toast_until) {
        toast_[0] = 0;
        if (pending == (enum Present)-1) pending = P_UPDATE;
    }
    if (pending != (enum Present)-1) {
        show(pending);
        status_signature(M_.sig, sizeof M_.sig);
    }

    if (volpanel_ && now_ms() - volpanel_at > 6000) {
        volpanel_ = 0;
        show(P_UPDATE);
        status_signature(M_.sig, sizeof M_.sig);
    }
    if (now_ms() >= M_.next_tick) {
        status_refresh();
        power_tick();
        sound_follow();
        if (TOP.v == V_PANEL && !sleeping_ && now_ms() - pn_refreshed_ > 2500) panel_refresh();
        if (!sleeping_ && bt_sheet_tick()) { show(P_UPDATE); status_signature(M_.sig, sizeof M_.sig); }
        if (!sleeping_ && home_tick()) { show(P_UPDATE); status_signature(M_.sig, sizeof M_.sig); }
        if (!sleeping_ && sb_on()) {   /* the strip's clock: one quiet redraw a minute */
            static long shown_min = -1;
            long m = (long)(time(NULL) / 60);
            if (shown_min >= 0 && m != shown_min) { show(P_UPDATE); status_signature(M_.sig, sizeof M_.sig); }
            shown_min = m;
        }
        int up = net_up(), force = srv_poll();
        if (up != wifi_ok_) {
            wifi_ok_ = up;
            sb_read_min_ = -1;
            if (up) servers_autosync();
            if (TOP.v == V_SEARCH || TOP.v == V_ALBUM || TOP.v == V_PLAYLIST || TOP.v == V_SERVERS || sb_on()) force = 1;
        }
        if (!sleeping_ && online_poll()) force = 1;
        if (!sleeping_ && listen_poll()) force = 1;
        if (TOP.v == V_UPLOAD && backup_arrived()) force = 1;
        if (!sleeping_ && lookup_poll()) force = 1;
        if (!sleeping_ && tags_poll()) force = 1;
        if (!sleeping_ && lib_reload_if_dirty()) force = 1;
        status_signature(M_.nsig, sizeof M_.nsig);
        if (force || strcmp(M_.nsig, M_.sig)) {
            show(sleeping_ ? P_NAV : P_UPDATE);
            strcpy(M_.sig, M_.nsig);
        }
        int fast = !sleeping_ && ((TOP.v == V_NOW && (S.fetch >= 0 || (S.st == ST_PLAYING && cfg.progress_rate == PROGRESS_SECOND))) ||
                                 TOP.v == V_UPLOAD || TOP.v == V_SERVERS || TOP.v == V_SRV_ADD || on_server_page() || TOP.v == V_PANEL || online_busy() ||
                                 listen_busy() || lookup_waiting() || tags_busy() || (TOP.v == V_NOW && S.live == 2));
        if (redraw_at_ && !sleeping_ && now_ms() >= redraw_at_) {
            redraw_at_ = 0;
            if (atoi(fl_saved) > 0) {
                char cmd[96];
                snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.powerd flIntensity %d 2>/dev/null", atoi(fl_saved));
                run_cmd(cmd, NULL, 0);
            }
            show(P_FLASH);
        }
        /* the sleep screen by itself, after a while untouched */
        if (sleep_in() <= 0) {
            if (S.st != ST_PLAYING && power_busy() && TOP.v != V_UPLOAD) last_touch_ = now_ms();   /* a download first; look again later */
            else {
                if (TOP.v == V_UPLOAD) pop();
                go_to_sleep(1);
                status_signature(M_.sig, sizeof M_.sig);
            }
        }
        if (suspend_in() <= 0) {
            if (power_busy()) slept_at_ = now_ms() + 20000;
            else power_release();
        }
        M_.next_tick = now_ms() + next_look(fast);
        if (redraw_at_) M_.next_tick = MIN(M_.next_tick, redraw_at_ + 10);
    }
}

int ui_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (ui_open()) return 1;
    while (!quit_) {
        struct pollfd fds[6];
        int nf = input_pollfds(fds, 4), iw = -1, ie = -1;
        if (watch_fd_ >= 0) { iw = nf; fds[nf++] = (struct pollfd){ watch_fd_, POLLIN, 0 }; }
        if (wait_fd_ >= 0) { ie = nf; fds[nf++] = (struct pollfd){ wait_fd_, POLLIN, 0 }; }
        int got = poll(fds, nf, ui_wait());
        ui_turn(got > 0 && iw >= 0 && fds[iw].revents, got > 0 && ie >= 0 && fds[ie].revents);
    }

    logmsg("ui closing");
    tags_stop();
    upload_stop();
    lookup_stop();
    download_stop();
    local_helper_share(0);
    local_helper_stop();   /* started again when a song needs it */
    if (sleeping_ && (fl_saved[0] || suspended_)) wake_up();
    wait_stop();
    if (watch_fd_ >= 0) close(watch_fd_);
    input_close();
    screen_close();
    if (ipc_fd >= 0) close(ipc_fd);
#ifndef SLEEVE_HOST
    if (restart_) {
        logmsg("starting over");
        for (int fd = 3; fd < 64; fd++) close(fd);
        execl("/proc/self/exe", "sleeve-ui", "ui", (char *)NULL);
    }
#endif
    return exit_code_;
}

#include "ui_snapshot.c"
#ifdef SLEEVE_WEB
#include "../web/player.c"
#endif
