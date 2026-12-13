/* sleeve ui: the screens. Immediate-mode drawing: every change redraws the
 * whole frame into the canvas, and gfx_present() sends only the pixels that
 * changed to the e-ink panel. */
#include "common.h"
#include "art.h"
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
enum View { V_LIBRARY, V_ALBUM, V_ARTIST, V_PLAYLIST, V_GENRE, V_NOW, V_QUEUE, V_EMPTY, V_FOLDER, V_KEYBOARD, V_SEARCH, V_SETTINGS, V_UPLOAD, V_SERVERS, V_SRV_ADD, V_PANEL, V_INFO, V_PODCAST, V_POD_FIND, V_RAD_FIND, V_MARKS };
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
static int quit_;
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
    SA_LYR_FIND, SA_LYR_FORGET, SA_ART_FIND, SA_ART_FORGET, SA_MARK_RENAME, SA_MARK_DELETE,
    SA_POD_NEXT, SA_POD_QUEUE, SA_POD_GET, SA_POD_RMDL, SA_POD_PLAYED, SA_POD_ALLPLAYED, SA_POD_UNSUB, SA_RAD_REMOVE,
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
enum { KB_PLAYLIST, KB_MARK, KB_MARK_RENAME, KB_PRESET, KB_SERVER };   /* what V_KEYBOARD names: its frame id */
static int marks_count(void);
static int sound_changed(void);
static int preset_now(char *name, size_t cap);
static void open_preset_choice(void);
static enum Present preset_pick(int v);
static void sound_own_toggle(void);
static void find_all_covers(void);
static char kb_text[120];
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
    A_VOL_UP, A_VOL_SET, A_QUEUE, A_JUMP, A_GOTO_ALBUM, A_BT, A_RESCAN,
    A_OPEN_FOLDER, A_PLAY_FOLDER_TRACK, A_SLEEPMENU, A_SHEET, A_SHEET_CLOSE, A_KEY, A_KB_ALT, A_KB_CARET, A_KB_DONE, A_KB_CANCEL,
    A_SEARCH, A_SEARCH_FIELD, A_SEARCH_CLEAR, A_PLAY_SEARCH, A_NET_SEARCH, A_RESUME_BOOK, A_SETTINGS, A_SET, A_LYRICS, A_LYRICS_PAGE, A_UPLOAD, A_SET_DEC, A_SET_INC, A_SET_EQV, A_SET_BALV, A_SORT, A_OPEN_GENRE, A_OPEN_PANEL, A_PN_FL, A_PN_AMBER, A_PN_VOL, A_PN_WIFI, A_PN_BT, A_PN_BT_OPEN, A_PN_BT_POWER, A_PN_DARK, A_PN_SLEEP,
    A_PN_SETTINGS, A_PN_BACK, A_PN_CLOSE, A_PN_SCAN, A_PN_PAIR,
    A_SRV_SYNC, A_SRV_ONOFF, A_SRV_MORE, A_SRV_ADD, A_SRV_TYPE, A_SRV_FIELD, A_SRV_SIGNIN,
    A_SRV_PLEX, A_SRV_SHOW, A_SRV_WIFI, A_HLP_OPEN, A_HLP_PICK, A_HLP_SCAN, A_HLP_TYPE, A_HLP_NEXT, A_HLP_LOCAL, A_HLP_PHONE, A_HLP_DIGIT, A_KEEP_OFFLINE,
    /* podcasts and radio (ui_listen.c) */
    A_POD_FIND, A_RAD_FIND, A_POD_OPEN, A_POD_OPEN_HIT, A_POD_SUB, A_POD_EP, A_POD_DL, A_POD_REFRESH, A_POD_MORE, A_RAD_PLAY,
    A_RAD_HIT, A_RAD_SAVE, A_RAD_CHIP, A_FIND_FIELD, A_FIND_CLEAR, A_SKIP_BACK, A_SKIP_FWD, A_LIVE_FAV, A_SPEED,
    A_MARKS, A_MARK, A_MARK_ADD, A_MARK_SCOPE,   /* bookmarks (ui_marks.c) */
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
    cairo_set_source_surface(cr, cov, PADX, cy - 56);
    cairo_paint(cr);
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
    cairo_set_source_surface(cr, s, x, y);
    cairo_paint(cr);
    gray(cr, 0);
    cairo_set_line_width(cr, border);
    cairo_rectangle(cr, x + border / 2, y + border / 2, size - border, size - border);
    cairo_stroke(cr);
}

/* A grid of album covers, 3 x 2 per page. */
static void draw_album_grid(cairo_t *cr, const int *albums, int n, double top, int page)
{
    for (int k = 0; k < 6; k++) {
        int i = page * 6 + k;
        if (i >= n) break;
        Album *al = &lib->albums[albums ? albums[i] : i];
        double x = PADX + (k % 3) * 384, y = top + (k / 3) * 492;
        cover_at(cr, art_album(lib, albums ? albums[i] : i, 352), x, y, 352, 2);
        if (al->remote) {   /* on a server: a small cloud in the corner */
            gray(cr, 0xff);
            cairo_new_sub_path(cr);
            cairo_arc(cr, x + 352 - 40, y + 352 - 40, 30, 0, 2 * M_PI);
            cairo_fill_preserve(cr);
            gray(cr, 0);
            cairo_set_line_width(cr, 2);
            cairo_stroke(cr);
            ic_cloud(cr, (Icon){ x + 352 - 40, y + 352 - 40, 40 });
        }
        gray(cr, 0);
        text(cr, &T_GRID_T, x, y + 352 + 18 + 30, LEFT, 352, al->title);
        gray(cr, 0x55);
        text(cr, &T_GRID_S, x, y + 352 + 18 + 30 + 40, LEFT, 352, al->artist);
        hit(x, y, 352, 448, A_OPEN_ALBUM, albums ? albums[i] : i, 0);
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

/* ===================================================================== */
/* Library                                                                 */
/* ===================================================================== */

/* Subfolders first, then the tracks directly inside. */
static int folder_entries(int f) { return folders_[f].nsubs + folders_[f].ntracks; }

static void draw_folder_rows(cairo_t *cr, int f, double top, int per, int page)
{
    Folder *fd = &folders_[f];
    int playing = cur_track();
    resume_reload();
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= folder_entries(f)) break;
        double y = top + k * 112;
        char sub[600], dur[32];
        if (i < fd->nsubs) {
            Folder *s = &folders_[fd->subs[i]];
            snprintf(sub, sizeof sub, "%d song%s%s", s->total, s->total == 1 ? "" : "s",
                     s->nsubs ? " \xc2\xb7 folders inside" : "");
            gray(cr, 0);
            cairo_set_line_width(cr, 3);
            /* a small folder tab shape */
            double fx = PADX, fy = y + 34;
            cairo_move_to(cr, fx, fy + 6); cairo_line_to(cr, fx + 16, fy + 6); cairo_line_to(cr, fx + 22, fy + 12);
            cairo_line_to(cr, fx + 44, fy + 12); cairo_line_to(cr, fx + 44, fy + 42); cairo_line_to(cr, fx, fy + 42);
            cairo_close_path(cr); cairo_stroke(cr);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - 156, s->name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - 148, sub);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
            hit(PADX, y, CW, 112, A_OPEN_FOLDER, fd->subs[i], 1);
        } else {
            int t = fd->tracks[i - fd->nsubs];
            Track *tk = &lib->tracks[t];
            double at = resume_at(t);
            char when[32];
            if (at > 0) {
                fmt_duration(when, sizeof when, at);
                snprintf(sub, sizeof sub, "Resume at %s \xc2\xb7 %s", when, track_artist(tk));
            } else snprintf(sub, sizeof sub, "%s", track_artist(tk));
            fmt_duration(dur, sizeof dur, tk->dur);
            double dw = text_w(&T_TIME, dur);
            int on = t == playing;
            gray(cr, 0);
            row_glyph(cr, ic_note, y, 112);
            text(cr, on ? &T_ROW_ON : &T_ROW, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - dw - 90, track_title(tk));
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - dw - 90, sub);
            gray(cr, 0x44);
            text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
            if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - dw - 40, y + 56, 34 }); }
            hit(PADX, y, CW, 112, A_PLAY_FOLDER_TRACK, t, 1);
        }
        row_divider(cr, y + 112);
    }
}

static void ic_moon(cairo_t *cr, Icon ic)
{
    double r = ic.px * 0.42;
    cairo_save(cr);
    cairo_arc(cr, ic.cx, ic.cy, r, 0, 2 * M_PI);
    cairo_clip(cr);
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, ic.cx - r, ic.cy - r, 2 * r, 2 * r);
    cairo_arc(cr, ic.cx + r * 0.5, ic.cy - r * 0.4, r * 0.85, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_restore(cr);
}

#define LIST_TOP 322
#define LIST_ROW 112
#define LIST_PER ((PAGER_Y - LIST_TOP) / LIST_ROW)

static int library_count(int t)
{
    if (t == TAB_PODCASTS || t == TAB_RADIO) return listen_count(t);
    return t == TAB_ALBUMS ? lib->nalbums : t == TAB_ARTISTS ? lib->nartists : t == TAB_SONGS ? lib->nsongs + 1
         : t == TAB_PLAYLISTS ? lib->nplaylists : t == TAB_FOLDERS ? folder_entries(0) : t == TAB_GENRES ? lib->ngenres : 1;
}
static const char *auto_hint(int kind)
{
    return kind == AUTO_MOST ? "Fills up as you listen" : kind == AUTO_ADDED ? "New songs show up here"
                                                                             : "Anything over ten minutes";
}
static IconFn auto_icon(int kind) { return kind == AUTO_MOST ? ic_bars : kind == AUTO_ADDED ? ic_plus : ic_clock; }

static int library_per(int t) { return t == TAB_ALBUMS ? 6 : t == TAB_RECENT ? 1 : LIST_PER; }

static void draw_recent(cairo_t *cr)
{
    recent_reload();
    double y = LIST_TOP + 8;
    int sug[3], nsug = 0;   /* a Sleeve Helper's suggestions: Quick picks, mixes, radios */
    for (int i = 0; i < lib->nplaylists && nsug < 3; i++)
        if (lib->playlists[i].rid && !strcmp(lib->playlists[i].kind, "suggestion") && lib->playlists[i].n) sug[nsug++] = i;
    int nm = marks_count();
    if (!nrecent_books_ && !nrecent_albums_ && !nsug && !nm) {
        gray(cr, 0);
        text(cr, &T_H1_IT_SM, PADX, y + 120, LEFT, CW, "Nothing played yet");
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, y + 190, LEFT, CW, "What you play shows up here.");
        text(cr, &T_BODY, PADX, y + 240, LEFT, CW, "Books pick up where you left off.");
        return;
    }
    if (nrecent_books_) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "CONTINUE LISTENING");
        y += 52;
        for (int i = 0; i < nrecent_books_; i++) {
            Track *t = &lib->tracks[recent_books_[i].track];
            double ry = y + i * 136;
            cover_at(cr, art_album(lib, t->alb, 112), PADX, ry + 12, 112, 2);
            double tx = PADX + 112 + 32, tw = CW - 112 - 32 - 80;
            gray(cr, 0);
            text(cr, &T_ROW_B, tx, ry + 54, LEFT, tw, track_title(t));
            char sub[600], left[32];
            fmt_duration(left, sizeof left, t->dur - recent_books_[i].pos);
            snprintf(sub, sizeof sub, "%s left \xc2\xb7 %s", left, track_artist(t));
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, tx, ry + 94, LEFT, tw, sub);
            double pct = t->dur > 0 ? CLAMP(recent_books_[i].pos / t->dur, 0, 1) : 0;
            gray(cr, 0xcc); cairo_rectangle(cr, tx, ry + 112, tw, 6); cairo_fill(cr);
            gray(cr, 0); cairo_rectangle(cr, tx, ry + 112, tw * pct, 6); cairo_fill(cr);
            ic_play(cr, (Icon){ W - PADX - 28, ry + 68, 48 });
            hit(PADX, ry, CW, 136, A_RESUME_BOOK, recent_books_[i].track, 1);
        }
        y += nrecent_books_ * 136 + 24;
    }
    if (nm) {
        char b[40];
        snprintf(b, sizeof b, "Bookmarks \xc2\xb7 %d", nm);
        gray(cr, 0);
        row_glyph(cr, ic_bookmark, y - 12, 96);
        text(cr, &T_ROW_B, PADX + ROW_IN, y + 49, LEFT, CW - ROW_IN - 80, b);
        gray(cr, 0x88);
        ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 36, 44 });
        hit(PADX, y - 12, CW, 96, A_MARKS, 1, 1);
        row_divider(cr, y + 84);
        y += 108;
    }
    if (nsug) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "FOR YOU");
        y += 44;
        for (int i = 0; i < nsug; i++) {
            const Playlist *pl = &lib->playlists[sug[i]];
            char sub[200];
            snprintf(sub, sizeof sub, "%d song%s \xc2\xb7 from Sleeve Helper", pl->n, pl->n == 1 ? "" : "s");
            gray(cr, 0);
            row_glyph(cr, ic_star, y, 104);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 46, LEFT, CW - ROW_IN - 80, pl->name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 84, LEFT, CW - ROW_IN - 80, sub);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 52, 44 });
            hit(PADX, y, CW, 104, A_OPEN_PLAYLIST, sug[i], 1);
            row_divider(cr, y + 104);
            y += 104;
        }
        y += 20;
    }
    if (nrecent_albums_) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 30, LEFT, CW, "RECENTLY PLAYED");
        y += 56;
        int rows = (int)((PAGER_Y + 60 - y) / 492);
        if (rows < 1) rows = 1;
        int n = nrecent_albums_ < rows * 3 ? nrecent_albums_ : rows * 3;
        draw_album_grid(cr, recent_albums_, n, y, 0);
    }
}


/* ===================================================================== */
/* Sorting: the A–Z label on the tab row opens a choice                    */
/* ===================================================================== */

static const char *const sort_names[NTABS][6] = {
    [TAB_ALBUMS] = { "A\xe2\x80\x93Z", "Artist", "Newest", "Recently added" },
    [TAB_ARTISTS] = { "A\xe2\x80\x93Z", "Most songs", "Most albums" },
    [TAB_SONGS] = { "A\xe2\x80\x93Z", "Artist", "Album", "Recently added", "Longest" },
    [TAB_GENRES] = { "A\xe2\x80\x93Z", "Most songs" },
};
static int sort_[NTABS], sort_loaded_;
static int *alb_order_, *art_order_, *gen_order_, *songs_title_, ord_gen_ = -1, songs_gen_ = -1;

static void sort_load(void)
{
    sort_loaded_ = 1;
    FILE *f = fopen(DATA_DIR "/sort.conf", "r");
    if (!f) return;
    for (int t = 0; t < NTABS; t++) if (fscanf(f, "%d", &sort_[t]) != 1) break;
    fclose(f);
    for (int t = 0; t < NTABS; t++) if (sort_[t] < 0 || sort_[t] >= 6 || !sort_names[t][sort_[t]]) sort_[t] = 0;
}
static void sort_save(void)
{
    FILE *f = fopen(DATA_DIR "/sort.conf", "w");
    if (!f) return;
    for (int t = 0; t < NTABS; t++) fprintf(f, "%d ", sort_[t]);
    fclose(f);
}

static long album_added(int a)
{
    long m = 0;
    for (int k = 0; k < lib->albums[a].ntracks; k++) m = MAX(m, lib->tracks[lib->albums[a].tracks[k]].mtime);
    return m;
}
static int sort_mode_;
static int cmp_album(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    Album *x = &lib->albums[a], *y = &lib->albums[b];
    if (sort_mode_ == 1) {
        r = strcasecmp(x->artist ? x->artist : "", y->artist ? y->artist : "");
        if (!r) r = x->year - y->year;
    } else if (sort_mode_ == 2) r = y->year - x->year;
    else if (sort_mode_ == 3) { long ma = album_added(a), mb = album_added(b); r = ma < mb ? 1 : ma > mb ? -1 : 0; }
    return r ? r : a - b;   /* ties keep the A–Z order */
}
static int cmp_genre(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb;
    int r = sort_mode_ == 1 ? lib->genres[b].ntracks - lib->genres[a].ntracks : 0;
    return r ? r : a - b;
}
static int cmp_artist(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    if (sort_mode_ == 1) r = lib->artists[b].ntracks - lib->artists[a].ntracks;
    else if (sort_mode_ == 2) r = lib->artists[b].nalbums - lib->artists[a].nalbums;
    return r ? r : a - b;
}
static int *title_rank_;
static int cmp_song(const void *pa, const void *pb)
{
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    Track *x = &lib->tracks[a], *y = &lib->tracks[b];
    if (sort_mode_ == 1) {
        r = strcasecmp(track_artist(x), track_artist(y));
        if (!r) r = strcasecmp(lib->albums[x->alb].title, lib->albums[y->alb].title);
        if (!r) r = (x->disc * 1000 + x->track) - (y->disc * 1000 + y->track);
    } else if (sort_mode_ == 2) {
        r = strcasecmp(lib->albums[x->alb].title, lib->albums[y->alb].title);
        if (!r) r = x->alb - y->alb;
        if (!r) r = (x->disc * 1000 + x->track) - (y->disc * 1000 + y->track);
    } else if (sort_mode_ == 3) r = x->mtime < y->mtime ? 1 : x->mtime > y->mtime ? -1 : 0;
    else if (sort_mode_ == 4) r = x->dur < y->dur ? 1 : x->dur > y->dur ? -1 : 0;
    return r ? r : title_rank_[a] - title_rank_[b];
}

/* Orders for the library's lists, rebuilt when the library or a sort changes. */
static void ensure_orders(void)
{
    if (!sort_loaded_) sort_load();
    if (ord_gen_ == lib_gen_) return;
    if (songs_gen_ != lib_gen_) {   /* a new library: remember its A–Z song order */
        songs_gen_ = lib_gen_;
        free(songs_title_);
        songs_title_ = xmalloc(sizeof(int) * (lib->nsongs + 1));
        memcpy(songs_title_, lib->songs, sizeof(int) * lib->nsongs);
    }
    ord_gen_ = lib_gen_;
    free(alb_order_); free(art_order_); free(gen_order_);
    gen_order_ = xmalloc(sizeof(int) * (lib->ngenres + 1));
    for (int i = 0; i < lib->ngenres; i++) gen_order_[i] = i;
    sort_mode_ = sort_[TAB_GENRES];
    if (sort_mode_) qsort(gen_order_, lib->ngenres, sizeof(int), cmp_genre);
    alb_order_ = xmalloc(sizeof(int) * (lib->nalbums + 1));
    art_order_ = xmalloc(sizeof(int) * (lib->nartists + 1));
    for (int i = 0; i < lib->nalbums; i++) alb_order_[i] = i;
    for (int i = 0; i < lib->nartists; i++) art_order_[i] = i;
    sort_mode_ = sort_[TAB_ALBUMS];
    if (sort_mode_) qsort(alb_order_, lib->nalbums, sizeof(int), cmp_album);
    sort_mode_ = sort_[TAB_ARTISTS];
    if (sort_mode_) qsort(art_order_, lib->nartists, sizeof(int), cmp_artist);
    memcpy(lib->songs, songs_title_, sizeof(int) * lib->nsongs);
    sort_mode_ = sort_[TAB_SONGS];
    if (sort_mode_) {
        title_rank_ = xmalloc(sizeof(int) * (lib->ntracks + 1));
        for (int i = 0; i < lib->nsongs; i++) title_rank_[lib->songs[i]] = i;
        qsort(lib->songs, lib->nsongs, sizeof(int), cmp_song);
        free(title_rank_);
        title_rank_ = NULL;
    }
}

static void open_sort_choice(int tab)
{
    sheet_open(SH_CHOICE, "Sort by", tab_names[tab]);
    sheet_.choice = CH_SORT + tab;
    for (int i = 0; i < 6 && sort_names[tab][i]; i++) sheet_item(sort_names[tab][i], SA_CHOICE, i, sort_[tab] == i);
}

static enum Present sort_set(int tab, int v)
{
    sort_[tab] = v;
    sort_save();
    ord_gen_ = -1;   /* rebuild; the A–Z copy stays, the library didn't change */
    tab_page[tab] = 0;
    return P_NAV;
}

static void draw_library(cairo_t *cr)
{
    ensure_orders();
    gray(cr, 0);
    text(cr, &T_HERO, PADX, 40 + 100, LEFT, 0, "Library");
    ic_close(cr, (Icon){ W - PADX - 40, 108, 56 });
    hit(W - PADX - 96, 52, 112, 112, A_CLOSE, 0, 1);
    ic_sliders(cr, (Icon){ W - PADX - 40 - 128, 108, 56 });
    hit(W - PADX - 96 - 128, 52, 112, 112, A_SETTINGS, 0, 1);
    ic_search(cr, (Icon){ W - PADX - 40 - 256, 108, 60 });
    hit(W - PADX - 96 - 256, 52, 112, 112, A_SEARCH, 0, 1);

    if (!(cfg.tabs & (1u << tab_))) tab_ = cfg.start_tab;
    double x = PADX, base = 254;
    /* nine tabs don't fit at full size when all are on: close the gaps, then shrink the text */
    static const Style T_TAB_SM = { F_INTER, 32, 0, 0 }, T_TAB_SM_ON = { F_INTER_SEMI, 32, 0, 0 };
    int ntab = 0, small = 0;
    double sum = 0, gap = 44;
    for (int k = 0; k < NTABS; k++)
        if (cfg.tabs & (1u << tab_order[k])) { sum += text_w(tab_order[k] == tab_ ? &T_TAB_ON : &T_TAB, tab_names[tab_order[k]]); ntab++; }
    if (ntab > 1 && sum + gap * (ntab - 1) > CW) gap = (CW - sum) / (ntab - 1);
    if (gap < 26) {
        small = 1;
        sum = 0;
        for (int k = 0; k < NTABS; k++)
            if (cfg.tabs & (1u << tab_order[k])) sum += text_w(tab_order[k] == tab_ ? &T_TAB_SM_ON : &T_TAB_SM, tab_names[tab_order[k]]);
        gap = ntab > 1 ? MIN(44, (CW - sum) / (ntab - 1)) : 44;
    }
    for (int k = 0; k < NTABS; k++) {
        int i = tab_order[k];
        if (!(cfg.tabs & (1u << i))) continue;
        const Style *st = small ? (i == tab_ ? &T_TAB_SM_ON : &T_TAB_SM) : i == tab_ ? &T_TAB_ON : &T_TAB;
        gray(cr, i == tab_ ? 0 : 0x55);
        double w = text(cr, st, x, base, LEFT, 0, tab_names[i]);
        if (i == tab_) { gray(cr, 0); cairo_rectangle(cr, x, 270, w, 8); cairo_fill(cr); }
        hit(x - gap / 2, 184, w + gap, 100, A_TAB, i, 0);
        x += w + gap;
    }
    gray(cr, 0);
    cairo_rectangle(cr, PADX, 276, CW, 2);
    cairo_fill(cr);
    if (tab_ < NTABS && sort_names[tab_][0]) {   /* the sort, as a small menu */
        /* on the page row's left, where it fits whatever tabs are on */
        const char *sn = sort_names[tab_][sort_[tab_]];
        double sw = text_w(&T_META, sn), cy = PAGER_Y + 48;
        gray(cr, 0x44);
        text(cr, &T_META, PADX, cy + 11, LEFT, 0, sn);
        ic_chevron_down(cr, (Icon){ PADX + sw + 24, cy, 32 });
        hit(PADX - 20, cy - 50, sw + 80, 100, A_SORT, tab_, 1);
    }

    int n = library_count(tab_), per = library_per(tab_), pages = pages_for(n, per);
    int page = tab_page[tab_] = CLAMP(tab_page[tab_], 0, pages - 1);
    int playing = cur_track();

    if (tab_ == TAB_RECENT) {
        draw_recent(cr);
        draw_mini(cr);
        return;
    } else if (tab_ == TAB_PODCASTS) {
        draw_podcasts_tab(cr, page, per);
    } else if (tab_ == TAB_RADIO) {
        draw_radio_tab(cr, page, per);
    } else if (tab_ == TAB_ALBUMS) {
        draw_album_grid(cr, alb_order_, lib->nalbums, LIST_TOP, page);
    } else if (tab_ == TAB_FOLDERS) {
        draw_folder_rows(cr, 0, LIST_TOP, per, page);
    } else {
        for (int k = 0; k < per; k++) {
            int i = page * per + k;
            if (i >= n) break;
            double y = LIST_TOP + k * LIST_ROW;
            char sub[600], dur[32];
            if (tab_ == TAB_GENRES) {
                int gi = gen_order_[i];
                Genre *g = &lib->genres[gi];
                int nal = 0, last = -1;
                for (int k2 = 0; k2 < g->ntracks; k2++) {   /* tracks come grouped by album */
                    int a = lib->tracks[g->tracks[k2]].alb;
                    if (a != last) { nal++; last = a; }
                }
                snprintf(sub, sizeof sub, "%d song%s \xc2\xb7 %d album%s", g->ntracks, g->ntracks == 1 ? "" : "s", nal,
                         nal == 1 ? "" : "s");
                gray(cr, 0);
                row_glyph(cr, ic_tag, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, g->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_GENRE, gi, 1);
            } else if (tab_ == TAB_ARTISTS) {
                int ai = art_order_[i];
                Artist *ar = &lib->artists[ai];
                snprintf(sub, sizeof sub, "%d album%s \xc2\xb7 %d song%s", ar->nalbums, ar->nalbums == 1 ? "" : "s",
                         ar->ntracks, ar->ntracks == 1 ? "" : "s");
                gray(cr, 0);
                row_glyph(cr, ic_person, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, ar->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_ARTIST, ai, 1);
            } else if (tab_ == TAB_SONGS && i == 0) {
                gray(cr, 0);
                ic_shuffle(cr, (Icon){ PADX + 26, y + LIST_ROW / 2.0, 48 });
                text(cr, &T_ROW_B, PADX + 76, y + 50, LEFT, CW - 80, "Shuffle all");
                snprintf(sub, sizeof sub, "%d song%s", lib->nsongs, lib->nsongs == 1 ? "" : "s");
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + 76, y + 90, LEFT, CW - 80, sub);
                hit(PADX, y, CW, LIST_ROW, A_SHUFFLE_SONGS, 0, 1);
            } else if (tab_ == TAB_SONGS) {
                int si = i - 1, ti = lib->songs[si];
                Track *t = &lib->tracks[ti];
                snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
                fmt_duration(dur, sizeof dur, t->dur);
                int on = ti == playing;
                double dw = text_w(&T_TIME, dur);
                gray(cr, 0);
                row_glyph(cr, ic_note, y, LIST_ROW);
                text(cr, on ? &T_ROW_ON : &T_ROW, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - dw - 90, track_title(t));
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - dw - 90, sub);
                gray(cr, 0x44);
                text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
                if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - dw - 40, y + 56, 34 }); }
                hit(PADX, y, CW, LIST_ROW, A_PLAY_SONG, si, 1);
            } else {
                Playlist *pl = &lib->playlists[i];
                double d = 0;
                for (int k2 = 0; k2 < pl->n; k2++) d += lib->tracks[pl->tracks[k2]].dur;
                if (pl->favourites && !pl->n) snprintf(sub, sizeof sub, "Tap the heart on a song to keep it here");
                else if (pl->autok && !pl->n) snprintf(sub, sizeof sub, "%s", auto_hint(pl->autok));
                else snprintf(sub, sizeof sub, "%s%d song%s \xc2\xb7 %d min%s",
                              pl->rid && !strcmp(pl->kind, "suggestion") ? "Suggested \xc2\xb7 " : "", pl->n,
                              pl->n == 1 ? "" : "s", (int)(d / 60 + 0.5),
                              pl->rid && remote_keep(pl->srv, pl->rid, -1) ? " \xc2\xb7 kept on this Kindle" : "");
                gray(cr, 0);
                if (pl->favourites) ic_heart(cr, (Icon){ PADX + 26, y + LIST_ROW / 2.0, 46 }, 1);
                else if (pl->autok) row_glyph(cr, auto_icon(pl->autok), y, LIST_ROW);
                else row_glyph(cr, pl->rid && !strcmp(pl->kind, "suggestion") ? ic_star : ic_list, y, LIST_ROW);
                text(cr, &T_ROW_B, PADX + ROW_IN, y + 50, LEFT, CW - ROW_IN - 80, pl->name);
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 90, LEFT, CW - ROW_IN - 80, sub);
                gray(cr, 0x88);
                ic_chevron_right(cr, (Icon){ W - PADX - 22, y + LIST_ROW / 2.0, 44 });
                hit(PADX, y, CW, LIST_ROW, A_OPEN_PLAYLIST, i, 1);
            }
            row_divider(cr, y + LIST_ROW);
        }
    }
    draw_pager(cr, page, pages);
    draw_mini(cr);
}

/* ===================================================================== */
/* Album / playlist                                                        */
/* ===================================================================== */

#define TRACKS_TOP 592
#define TRACK_ROW 108
#define TRACKS_PER ((PAGER_Y - 12 - TRACKS_TOP) / TRACK_ROW)

static void view_tracks(const Frame *f, const int **tracks, int *n)
{
    if (f->v == V_ALBUM) { *tracks = lib->albums[f->id].tracks; *n = lib->albums[f->id].ntracks; }
    else if (f->v == V_GENRE) { *tracks = lib->genres[f->id].tracks; *n = lib->genres[f->id].ntracks; }
    else { *tracks = lib->playlists[f->id].tracks; *n = lib->playlists[f->id].n; }
}

static void draw_tracklist(cairo_t *cr)
{
    Frame *f = &TOP;
    const int *tr;
    int n;
    view_tracks(f, &tr, &n);
    int is_album = f->v == V_ALBUM;
    double total = 0;
    for (int i = 0; i < n; i++) total += lib->tracks[tr[i]].dur;

    draw_back(cr, is_album ? (depth_ > 1 && stack_[depth_ - 2].v == V_ARTIST ? lib->artists[stack_[depth_ - 2].id].name : "Albums")
                           : f->v == V_GENRE ? "Genres" : "Playlists");

    cairo_surface_t *cov;
    const char *title, *by;
    char over[96];
    if (is_album) {
        Album *al = &lib->albums[f->id];
        cov = art_album(lib, f->id, 400);
        title = al->title;
        by = al->artist;
        if (al->year) snprintf(over, sizeof over, "ALBUM \xc2\xb7 %d%s", al->year, al->remote ? " \xc2\xb7 ON A SERVER" : "");
        else snprintf(over, sizeof over, "ALBUM%s", al->remote ? " \xc2\xb7 ON A SERVER" : "");
    } else if (f->v == V_GENRE) {
        Genre *g = &lib->genres[f->id];
        cov = art_drawn(fnv1a(g->name), g->name, "Genre", 400, 1);
        title = g->name;
        by = NULL;
        snprintf(over, sizeof over, "GENRE");
    } else {
        Playlist *pl = &lib->playlists[f->id];
        cov = art_drawn(fnv1a(pl->name), pl->name, pl->favourites || pl->autok ? "Sleeve" : "Playlist", 400, 1);
        title = pl->name;
        by = NULL;
        snprintf(over, sizeof over, "%s", pl->autok ? "AUTOMATIC PLAYLIST" : "PLAYLIST");
    }
    cover_at(cr, cov, PADX, 152, 400, 3);

    double ix = PADX + 456, iw = W - PADX - ix;
    gray(cr, 0x55);
    text(cr, &T_OVERLINE, ix, 176, LEFT, iw, over);
    gray(cr, 0);
    double y;
    if (text_w(&T_H1_IT, title) <= iw) {
        text(cr, &T_H1_IT, ix, 268, LEFT, iw, title);
        y = 268;
    } else {
        int lines = text_wrap(cr, &T_H1_IT_SM, ix, 252, iw, 82, 2, LEFT, title);
        y = 252 + (lines - 1) * 82;
    }
    if (by) { y += 56; text(cr, &T_SUB, ix, y, LEFT, iw, by); }
    char meta[96];
    snprintf(meta, sizeof meta, "%d track%s \xc2\xb7 %d min", n, n == 1 ? "" : "s", (int)(total / 60 + 0.5));
    gray(cr, 0x55);
    text(cr, &T_META, ix, y + 46, LEFT, iw, meta);

    if (n) {
        double by0 = 152 + 400 - 96;
        gray(cr, 0);
        double pw = 32 + 40 + 14 + text_w(&T_BTN, "Play") + 40;
        pill(cr, ix, by0, pw, 96, 1);
        gray(cr, 0xff);
        ic_play(cr, (Icon){ ix + 32 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, ix + 32 + 40 + 14, by0 + 59, LEFT, 0, "Play");
        hit(ix, by0, pw, 96, A_PLAY_VIEW, 0, 1);
        double sx = ix + pw + 20, sw = 28 + 40 + 14 + text_w(&T_BTN, "Shuffle") + 36;
        gray(cr, 0);
        pill(cr, sx, by0, sw, 96, 0);
        ic_shuffle(cr, (Icon){ sx + 28 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, sx + 28 + 40 + 14, by0 + 59, LEFT, 0, "Shuffle");
        hit(sx, by0, sw, 96, A_SHUFFLE_VIEW, 0, 1);
        if (is_album && lib->albums[f->id].remote) {   /* keep offline: a round download button */
            double kx = sx + sw + 20;
            gray(cr, 0);
            cairo_set_line_width(cr, 3);
            cairo_new_sub_path(cr);
            cairo_arc(cr, kx + 48, by0 + 48, 46, 0, 2 * M_PI);
            cairo_stroke(cr);
            ic_download(cr, (Icon){ kx + 48, by0 + 48, 44 });
            hit(kx, by0, 96, 96, A_KEEP_OFFLINE, f->id, 1);
        }
    }

    gray(cr, 0);
    cairo_rectangle(cr, PADX, TRACKS_TOP, CW, 2);
    cairo_fill(cr);
    if (!n && f->v == V_PLAYLIST) {
        const Playlist *pl = &lib->playlists[f->id];
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, TRACKS_TOP + 90, LEFT, CW, pl->autok ? auto_hint(pl->autok)
             : pl->favourites ? "Tap the heart on a song to keep it here" : "Nothing in this one yet");
    }
    int pages = pages_for(n, TRACKS_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    int playing = cur_track();
    for (int k = 0; k < TRACKS_PER; k++) {
        int i = f->page * TRACKS_PER + k;
        if (i >= n) break;
        Track *t = &lib->tracks[tr[i]];
        double ry = TRACKS_TOP + 2 + k * TRACK_ROW;
        int on = tr[i] == playing;
        if (on) { gray(cr, 0xee); cairo_rectangle(cr, PADX - 24, ry, CW + 48, TRACK_ROW - 2); cairo_fill(cr); }
        char num[16], dur[32];
        snprintf(num, sizeof num, "%d", is_album && t->track ? t->track : i + 1);
        fmt_duration(dur, sizeof dur, t->dur);
        double dw = text_w(&T_TIME, dur);
        gray(cr, 0);
        if (on) ic_bars(cr, (Icon){ PADX + 20, ry + TRACK_ROW / 2.0, 40 });
        else { gray(cr, 0x55); text(cr, &T_NUM, PADX, ry + 66, LEFT, 0, num); }
        gray(cr, 0);
        const char *label = track_title(t);
        char withartist[600];
        if (!is_album) {
            snprintf(withartist, sizeof withartist, "%s", label);
        }
        char here[700];
        if (!wifi_ok_ && !strncmp(t->path, "srv:", 4) && !remote_cached(t->path, here, sizeof here)) gray(cr, 0x99);   /* can't play now */
        text(cr, on ? &T_ROW_ON : &T_ROW, PADX + 84, is_album ? ry + 66 : ry + 50, LEFT, CW - 84 - dw - 32,
             is_album ? label : withartist);
        if (!is_album) {
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + 84, ry + 88, LEFT, CW - 84 - dw - 32, track_artist(t));
        }
        gray(cr, on ? 0 : 0x44);
        text(cr, &T_TIME, W - PADX, ry + 66, RIGHT, 0, dur);
        row_divider(cr, ry + TRACK_ROW);
        hit(PADX - 24, ry, CW + 48, TRACK_ROW - 2, A_PLAY_IN_VIEW, i, 1);
    }

    if (pages > 1) {
        double cy = PAGER_Y + 48;
        char t[64];
        int a = f->page * TRACKS_PER + 1, b = MIN(n, (f->page + 1) * TRACKS_PER);
        snprintf(t, sizeof t, "Tracks %d\xe2\x80\x93%d of %d", a, b, n);
        gray(cr, 0x55);
        text(cr, &T_SMALL, PADX, cy + 10, LEFT, 0, t);
        for (int side = 0; side < 2; side++) {
            double bx = side ? W - PADX - 44 : W - PADX - 44 - 120;
            int en = side ? f->page < pages - 1 : f->page > 0;
            gray(cr, en ? 0 : 0xbb);
            cairo_set_line_width(cr, 2);
            cairo_arc(cr, bx, cy, 44, 0, 2 * M_PI);
            cairo_stroke(cr);
            gray(cr, en ? 0 : 0x88);
            if (side) ic_chevron_right(cr, (Icon){ bx, cy, 40 });
            else ic_chevron_left(cr, (Icon){ bx, cy, 40 });
            if (en) hit(bx - 56, cy - 56, 112, 112, side ? A_PAGE_NEXT : A_PAGE_PREV, 0, 1);
        }
    }
    draw_mini(cr);
}

/* ===================================================================== */
/* Artist                                                                  */
/* ===================================================================== */

static void draw_artist(cairo_t *cr)
{
    Frame *f = &TOP;
    Artist *ar = &lib->artists[f->id];
    draw_back(cr, "Artists");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 152 + 80, LEFT, CW, ar->name);
    char sub[96];
    snprintf(sub, sizeof sub, "%d album%s \xc2\xb7 %d song%s", ar->nalbums, ar->nalbums == 1 ? "" : "s",
             ar->ntracks, ar->ntracks == 1 ? "" : "s");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 152 + 80 + 56, LEFT, CW, sub);
    int pages = pages_for(ar->nalbums, 6);
    f->page = CLAMP(f->page, 0, pages - 1);
    draw_album_grid(cr, ar->albums, ar->nalbums, 340, f->page);
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}

/* ===================================================================== */
/* Now playing                                                             */
/* ===================================================================== */

#define ART_Y 180
/* Laid out for the full 1696-pixel screen. A shorter page (the status bar
 * is on) shrinks the cover and lifts everything under it by the difference. */
#define NP_DH (H < 1696 ? 1696 - H : 0)
#define ART_S (780 - NP_DH)
#define SCRUB_Y (1176 - NP_DH)

static cairo_surface_t *vinyl_;

static cairo_surface_t *vinyl(void)
{
    if (vinyl_) return vinyl_;
    int d = 760;
    double r = d / 2.0;
    vinyl_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, d, d);
    cairo_t *cr = cairo_create(vinyl_);
    for (double rr = r; rr > r * 0.16; rr -= 3) {
        gray(cr, ((int)((r - rr) / 3) % 2) ? 0x33 : 0x11);
        cairo_arc(cr, r, r, rr, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    gray(cr, 0); cairo_arc(cr, r, r, r * 0.16, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, r, r, r * 0.15, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0); cairo_arc(cr, r, r, 7, 0, 2 * M_PI); cairo_fill(cr);
    cairo_destroy(cr);
    return vinyl_;
}

/* ===================================================================== */
/* Lyrics: a .lrc beside the file, else lyrics in the tags                 */
/* ===================================================================== */

typedef struct { double t; char *s; } LLine;
static struct { char path[1024]; LLine *l; int n, synced; } lyr_;
static int lyrics_on_, lyr_page_;

static int lline_cmp(const void *a, const void *b)
{
    double d = ((const LLine *)a)->t - ((const LLine *)b)->t;
    return d < 0 ? -1 : d > 0;
}

static void lyr_parse(char *txt)
{
    double offset = 0;
    int cap = 0;
    char *save = NULL;
    for (char *line = strtok_r(txt, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t ll = strlen(line);
        while (ll && (line[ll - 1] == '\r' || line[ll - 1] == ' ')) line[--ll] = 0;
        double ts[16];
        int nts = 0;
        char *p = line;
        while (*p == '[') {
            char *close = strchr(p, ']');
            if (!close) break;
            int mm; double ss;
            if (sscanf(p, "[%d:%lf]", &mm, &ss) == 2 && nts < 16) ts[nts++] = mm * 60 + ss;
            else if (!strncasecmp(p, "[offset:", 8)) offset = atof(p + 8) / 1000.0;
            else if (nts == 0) { p = close + 1; goto meta; }
            p = close + 1;
        }
        if (nts) lyr_.synced = 1;
        while (*p == ' ') p++;
        for (int k = 0; k < (nts ? nts : 1); k++) {
            if (lyr_.n == cap) { cap = cap ? cap * 2 : 64; lyr_.l = xrealloc(lyr_.l, sizeof(LLine) * cap); }
            lyr_.l[lyr_.n++] = (LLine){ nts ? ts[k] : -1, xstrdup(p) };
        }
        continue;
    meta:   /* [ar:...], [ti:...] and the like */
        continue;
    }
    if (lyr_.synced) {
        int m = 0;   /* untimed lines in a timed file are dropped */
        for (int i = 0; i < lyr_.n; i++) {
            if (lyr_.l[i].t >= 0) { lyr_.l[i].t -= offset; lyr_.l[m++] = lyr_.l[i]; }
            else free(lyr_.l[i].s);
        }
        lyr_.n = m;
        qsort(lyr_.l, lyr_.n, sizeof(LLine), lline_cmp);
    } else {
        while (lyr_.n && !lyr_.l[lyr_.n - 1].s[0]) free(lyr_.l[--lyr_.n].s);
    }
}

/* Loads lyrics for a file once; 1 if there are any. */
static int lyr_load(const char *path)
{
    if (!path || !path[0]) return 0;
    if (!strcmp(path, lyr_.path)) return lyr_.n > 0;
    char cached[700];
    const char *file = path;   /* a server song: its cached copy, once fetched */
    if (!strncmp(path, "srv:", 4)) { if (!remote_cached(path, cached, sizeof cached)) return 0; file = cached; }
    for (int i = 0; i < lyr_.n; i++) free(lyr_.l[i].s);
    free(lyr_.l);
    memset(&lyr_, 0, sizeof lyr_);
    snprintf(lyr_.path, sizeof lyr_.path, "%s", path);
    lyr_page_ = 0;
    char lrc[1100], *txt = NULL;
    snprintf(lrc, sizeof lrc, "%s", file);
    char *dot = strrchr(lrc, '.'), *slash = strrchr(lrc, '/');
    if (dot && (!slash || dot > slash)) strcpy(dot, ".lrc");
    if (read_file(lrc, &txt, NULL)) txt = tags_lyrics(file);
    if (!txt) {   /* looked up earlier (lookup.c) */
        lookup_lyrics_path(path, lrc, sizeof lrc);
        if (read_file(lrc, &txt, NULL)) txt = NULL;
    }
    if (txt) {
        lyr_parse(txt[0] == '\xef' && txt[1] == '\xbb' && txt[2] == '\xbf' ? txt + 3 : txt);   /* skip a BOM */
        free(txt);
    }
    return lyr_.n > 0;
}

/* Lyrics of its own: beside the file or in it. */
static int own_lyrics(const char *path)
{
    char lrc[1100];
    snprintf(lrc, sizeof lrc, "%s", path);
    char *dot = strrchr(lrc, '.'), *slash = strrchr(lrc, '/');
    if (dot && (!slash || dot > slash) && dot + 5 < lrc + sizeof lrc) strcpy(dot, ".lrc");
    if (!access(lrc, F_OK)) return 1;
    char *txt = tags_lyrics(path);
    free(txt);
    return txt != NULL;
}

/* Greedy word wrap into out[]; returns how many lines. */
static int wrap_text(const Style *st, const char *s, double maxw, char out[][256], int max)
{
    int n = 0;
    char cur[256] = "";
    const char *p = s;
    if (!*s) { if (max) out[0][0] = 0; return max ? 1 : 0; }
    while (*p && n < max) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != ' ') e++;
        char trial[256];
        snprintf(trial, sizeof trial, "%s%s%.*s", cur, cur[0] ? " " : "", (int)(e - p), p);
        if (cur[0] && text_w(st, trial) > maxw) {
            snprintf(out[n++], 256, "%s", cur);
            snprintf(cur, sizeof cur, "%.*s", (int)(e - p), p);
        } else {
            snprintf(cur, sizeof cur, "%s", trial);
        }
        p = e;
    }
    if (cur[0] && n < max) snprintf(out[n++], 256, "%s", cur);
    return n;
}

#define LYR_ROWS ((ART_S - 30) / LYR_LH)   /* 12 on a full screen */
#define LYR_LH 62
static void draw_lyrics(cairo_t *cr)
{
    static const Style T_LYR = { F_INTER, 40, 0, 0 }, T_LYR_ON = { F_INTER_SEMI, 42, 0, 0 };
    double top = ART_Y + 20, maxw = CW - 20;
    /* lay every line out, remembering which source line each row came from */
    static char rows[400][256];
    static int src[400];
    int nr = 0, cur = -1;
    if (lyr_.synced) for (int i = 0; i < lyr_.n; i++) if (lyr_.l[i].t <= S.pos + 0.3) cur = i;
    for (int i = 0; i < lyr_.n && nr < 400; i++) {
        int k = wrap_text(i == cur ? &T_LYR_ON : &T_LYR, lyr_.l[i].s, maxw, rows + nr, 400 - nr);
        for (int j = 0; j < k; j++) src[nr + j] = i;
        nr += k;
    }
    int nrows = LYR_ROWS;
    if (!lyr_.synced && nr > nrows) nrows--;   /* the page count gets a row of its own */
    int first;
    if (lyr_.synced) {
        int r0 = 0;
        while (r0 < nr && src[r0] < cur) r0++;
        first = cur < 0 ? 0 : MAX(0, MIN(r0 - 3, nr - nrows));
    } else {
        int pages = MAX(1, (nr + nrows - 1) / nrows);
        lyr_page_ %= pages;
        first = lyr_page_ * nrows;
    }
    for (int r = first; r < nr && r < first + nrows; r++) {
        int on = lyr_.synced && src[r] == cur;
        gray(cr, !lyr_.synced ? 0 : on ? 0 : src[r] < cur ? 0xaa : 0x55);
        text(cr, on ? &T_LYR_ON : &T_LYR, PADX, top + 44 + (r - first) * LYR_LH, LEFT, maxw, rows[r]);
    }
    if (!lyr_.synced && nr > nrows) {
        char pg[32];
        snprintf(pg, sizeof pg, "%d / %d \xe2\x80\x94 tap for more", lyr_page_ + 1, (nr + nrows - 1) / nrows);
        gray(cr, 0x88);
        text(cr, &T_SMALL, PADX, ART_Y + ART_S - 10, LEFT, CW, pg);
    }
    hit(PADX, ART_Y, CW, ART_S, lyr_.synced ? A_TOGGLE : A_LYRICS_PAGE, 0, 0);
}

/* ---------- playback speed ---------- */

static void fmt_speed(char *out, size_t cap, int pct)
{
    int n = snprintf(out, cap, "%d.%02d", pct / 100, pct % 100);
    while (n > 0 && out[n - 1] == '0') out[--n] = 0;
    if (n > 0 && out[n - 1] == '.') out[--n] = 0;
    snprintf(out + n, cap - n, "\xc3\x97");
}

/* Says itself that it's spoken: the file type, the genre or the folder. */
static int marked_book(const Track *t)
{
    const char *dot = strrchr(t->path, '.');
    if (dot && !strcasecmp(dot, ".m4b")) return 1;
    if (strcasestr(t->path, "/audiobook") || strcasestr(t->path, "/audio book")) return 1;
    return t->genre && (strcasestr(t->genre, "audiobook") || strcasestr(t->genre, "audio book") ||
                        strcasestr(t->genre, "spoken") || strcasestr(t->genre, "speech"));
}

/* Chapters of a quarter of an hour on average: a book nobody tagged as one. */
static int long_chapters(const Track *t)
{
    const Album *al = &lib->albums[t->alb];
    return al->ntracks > 0 && al->dur / al->ntracks >= 900;
}

static int is_book(const Track *t) { return marked_book(t) || t->dur >= 1200 || long_chapters(t); }

/* The speed button shows for episodes and books, and for anything already
 * changed, so it can always be put back. */
static int has_speed(const Track *t)
{
    return now_kind() == NK_POD || (t && (is_book(t) || S.speed != 100));
}

/* Keeps a speed for the whole book, or for one long file among other music. */
static void set_book_speed(int ti, int pct)
{
    const Track *t = &lib->tracks[ti];
    const Album *al = &lib->albums[t->alb];
    const int *set = &ti;
    int n = 1;
    if (marked_book(t) || long_chapters(t)) { set = al->tracks; n = al->ntracks; }
    char *old = NULL;
    if (read_file(SPEED_FILE, &old, NULL)) old = NULL;
    FILE *f = fopen(SPEED_FILE ".tmp", "w");
    if (!f) { free(old); toast("Couldn't save the speed"); return; }
    char *save, *line = old ? strtok_r(old, "\n", &save) : NULL;
    while (line) {
        char *tab = strchr(line, '\t');
        int drop = !tab;
        for (int i = 0; i < n && !drop; i++) drop = !strcmp(tab + 1, lib->tracks[set[i]].path);
        if (!drop) fprintf(f, "%s\n", line);
        line = strtok_r(NULL, "\n", &save);
    }
    free(old);
    if (pct != 100) for (int i = 0; i < n; i++) fprintf(f, "%d\t%s\n", pct, lib->tracks[set[i]].path);
    if (fclose(f) || rename(SPEED_FILE ".tmp", SPEED_FILE)) { toast("Couldn't save the speed"); return; }
    ipcf("SPEEDS");
}

static void draw_now(cairo_t *cr)
{
    int t = cur_track();
    Track *tk = t >= 0 ? &lib->tracks[t] : NULL;

    gray(cr, 0);
    ic_chevron_down(cr, (Icon){ PADX + 56, 96, 56 });
    hit(PADX, 40, 112, 112, A_BACK, 0, 1);
    int nk = tk ? NK_TRACK : now_kind();
    if (tk || nk == NK_POD) {
        ic_more(cr, (Icon){ W - PADX - 56, 96, 56 });
        hit(W - PADX - 112, 40, 112, 112, A_GOTO_ALBUM, 0, 1);
    }
    char over[64];
    snprintf(over, sizeof over, "PLAYING FROM %s", nk == NK_SPOT ? "SPOTIFY" : ctx_kind);
    gray(cr, 0x55);
    text(cr, &T_OVERLINE, W / 2.0, 83, CENTER, 760, over);
    gray(cr, 0);
    text(cr, &T_CONTEXT, W / 2.0, 127, CENTER, 760, nk == NK_SPOT ? (S.lname[0] ? S.lname : "Spotify app") : ctx_name[0] ? ctx_name : "Queue");

    int has_lyr = lyr_load(S.path);
    if (lyrics_on_ && has_lyr) {
        draw_lyrics(cr);
    } else {
        double k = ART_S / 780.0;   /* the record shrinks with the cover */
        cairo_save(cr);
        cairo_translate(cr, PADX + 352 * k, ART_Y + 10 * k);
        cairo_scale(cr, k, k);
        cairo_set_source_surface(cr, vinyl(), 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_t *cov = tk ? art_album(lib, tk->alb, ART_S) : now_cover(ART_S);
        cover_at(cr, cov, PADX, ART_Y, ART_S, 3);
        hit(PADX, ART_Y, ART_S, ART_S, A_TOGGLE, 0, 0);
    }

    /* title + heart */
    char ntitle[300] = "", nsub[400] = "";
    if (!tk) now_text(ntitle, sizeof ntitle, nsub, sizeof nsub);
    const char *title = tk ? track_title(tk) : ntitle;
    /* a place to keep in anything long; episodes have no heart, so it goes there */
    int markable = nk == NK_POD || (tk && is_book(tk));
    double tmax = CW - 112 - 16 - (tk && markable ? 112 : 0);
    if (markable) {
        double bx = W - PADX - 56 - (tk ? 112 : 0);
        gray(cr, 0);
        ic_bookmark(cr, (Icon){ bx, 1090 - NP_DH, 56 });
        hit(bx - 56, 1034 - NP_DH, 112, 112, A_MARKS, 0, 1);
    }
    gray(cr, 0);
    const Style *ts = text_w(&T_TITLE, title) <= tmax ? &T_TITLE : &T_TITLE_SM;
    text(cr, ts, PADX, 1069 - NP_DH, LEFT, tmax, title);
    if (tk) {
        char sub[600];
        if (lib->albums[tk->alb].year) snprintf(sub, sizeof sub, "%s \xc2\xb7 %d", track_artist(tk), lib->albums[tk->alb].year);
        else snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(tk), lib->albums[tk->alb].title);
        gray(cr, 0x44);
        text(cr, &T_SUB, PADX, 1136 - NP_DH, LEFT, tmax, sub);
        gray(cr, 0);
        ic_heart(cr, (Icon){ W - PADX - 56, 1090 - NP_DH, 60 }, library_is_fav(lib, t));
        hit(W - PADX - 112, 1034 - NP_DH, 112, 112, A_FAV, 0, 1);
    } else if (nsub[0]) {
        gray(cr, 0x44);
        text(cr, &T_SUB, PADX, 1136 - NP_DH, LEFT, tmax, nsub);
        if (nk == NK_RADIO) {   /* the heart keeps the station */
            gray(cr, 0);
            ic_heart(cr, (Icon){ W - PADX - 56, 1090 - NP_DH, 60 }, now_station_saved());
            hit(W - PADX - 112, 1034 - NP_DH, 112, 112, A_LIVE_FAV, 0, 1);
        }
    }

    /* scrubber; a station has none: it says it's live instead */
    double x0 = PADX, x1 = W - PADX, ty = SCRUB_Y + 20;
    if (nk == NK_RADIO) {
        gray(cr, 0xbb); cairo_rectangle(cr, x0, ty - 2, x1 - x0, 4); cairo_fill(cr);
        double bw = text_w(&T_BTN, "LIVE") + 48;
        gray(cr, 0); pill(cr, x0, ty - 30, bw, 60, 1);
        gray(cr, 0xff); text(cr, &T_BTN, x0 + bw / 2, ty + 11, CENTER, 0, "LIVE");
        char m[260] = "";
        if (S.st == ST_STOPPED && S.ferr[0]) snprintf(m, sizeof m, "%s", S.ferr);
        else if (S.live == 2) snprintf(m, sizeof m, "%s", S.pos < 1 ? "Connecting\xe2\x80\xa6" : "Buffering\xe2\x80\xa6");
        else if (S.st == ST_PAUSED) snprintf(m, sizeof m, "Paused \xc2\xb7 picks up live");
        gray(cr, 0);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, m);
    } else {
    double pct = S.dur > 0 ? CLAMP(S.pos / S.dur, 0, 1) : 0, kx = x0 + pct * (x1 - x0);
    gray(cr, 0xbb); cairo_rectangle(cr, x0, ty - 2, x1 - x0, 4); cairo_fill(cr);
    gray(cr, 0); cairo_rectangle(cr, x0, ty - 4, kx - x0, 8); cairo_fill(cr);
    cairo_arc(cr, kx, ty, 20, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0xff); cairo_arc(cr, kx, ty, 18, 0, 2 * M_PI); cairo_fill(cr);
    gray(cr, 0); cairo_arc(cr, kx, ty, 14, 0, 2 * M_PI); cairo_fill(cr);
    char a[24], b[24];
    fmt_duration(a, sizeof a, S.pos);
    b[0] = 0;
    if (S.dur > 0) { strcpy(b, "\xe2\x88\x92"); fmt_duration(b + 3, sizeof b - 3, S.dur - S.pos); }
    gray(cr, 0x44);
    if (S.fetch >= 0) {   /* a server song on its way */
        char m[220];
        if (S.fnote[0]) snprintf(m, sizeof m, "%s", S.fnote);   /* the computer is still getting it */
        else if (nk == NK_POD) snprintf(m, sizeof m, "Downloading the episode \xc2\xb7 %d%%", S.fetch);
        else snprintf(m, sizeof m, "Downloading \xc2\xb7 %d%%", S.fetch / 10 * 10);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, m);
    } else if (S.st == ST_STOPPED && S.ferr[0]) {
        gray(cr, 0);
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, x1 - x0, S.ferr);
    } else {
        text(cr, &T_TIME, x0, SCRUB_Y + 79, LEFT, 0, a);
        text(cr, &T_TIME, x1, SCRUB_Y + 79, RIGHT, 0, b);
    }
    hit(x0 - 20, SCRUB_Y - 30, x1 - x0 + 40, 90, A_SEEK, 0, 0);
    }

    /* transport */
    double cy = 1384 - NP_DH, play = W / 2.0, gap = (CW - (4 * 112 + 196)) / 4.0;
    double c1 = PADX + 56, c2 = c1 + 56 + gap + 56, c4 = W - PADX - 56 - 112 - gap, c5 = W - PADX - 56;
    if (nk == NK_POD) {   /* episodes: jump back and forward instead of shuffle and repeat */
        gray(cr, 0);
        ic_skip_secs(cr, (Icon){ c1, cy, 72 }, cfg.pod_skip_back, 0);
        ic_skip_secs(cr, (Icon){ c5, cy, 72 }, cfg.pod_skip_fwd, 1);
    } else if (nk == NK_TRACK || nk == NK_SPOT) {
        gray(cr, S.shuf ? 0 : 0x88);
        ic_shuffle(cr, (Icon){ c1, cy, 52 });
        if (S.shuf) { cairo_arc(cr, c1, cy + 44, 5, 0, 2 * M_PI); cairo_fill(cr); }
        gray(cr, S.rep ? 0 : 0x88);
        ic_repeat(cr, (Icon){ c5, cy, 52 });
        if (S.rep) { cairo_arc(cr, c5, cy + 44, 5, 0, 2 * M_PI); cairo_fill(cr); }
        if (S.rep == 2) {
            gray(cr, 0); cairo_arc(cr, c5 + 26, cy - 24, 15, 0, 2 * M_PI); cairo_fill(cr);
            gray(cr, 0xff);
            Style one = { F_INTER_SEMI, 20, 0, 0 };
            text(cr, &one, c5 + 26, cy - 17, CENTER, 0, "1");
        }
    }
    gray(cr, 0);
    ic_skip(cr, (Icon){ c2, cy, 76 }, 0);
    cairo_arc(cr, play, cy, 98, 0, 2 * M_PI);
    cairo_fill(cr);
    gray(cr, 0xff);
    if (S.st == ST_PLAYING) ic_pause(cr, (Icon){ play, cy, 84 });
    else ic_play(cr, (Icon){ play + 4, cy, 84 });
    gray(cr, 0);
    ic_skip(cr, (Icon){ c4, cy, 76 }, 1);
    if (nk == NK_TRACK || nk == NK_SPOT) hit(c1 - 56, cy - 56, 112, 112, A_SHUFFLE, 0, 1);
    else if (nk == NK_POD) hit(c1 - 56, cy - 56, 112, 112, A_SKIP_BACK, 0, 1);
    hit(c2 - 56, cy - 56, 112, 112, A_PREV, 0, 1);
    hit(play - 98, cy - 98, 196, 196, A_TOGGLE, 0, 1);
    hit(c4 - 56, cy - 56, 112, 112, A_NEXT, 0, 1);
    if (nk == NK_TRACK || nk == NK_SPOT) hit(c5 - 56, cy - 56, 112, 112, A_REPEAT, 0, 1);
    else if (nk == NK_POD) hit(c5 - 56, cy - 56, 112, 112, A_SKIP_FWD, 0, 1);

    /* bottom row */
    double rule = H - 56 - 110;
    gray(cr, 0);
    cairo_rectangle(cr, PADX, rule, CW, 2);
    cairo_fill(cr);
    double py = rule + 22, ph = 88, mid = py + ph / 2;
    if (volpanel_) {
        gray(cr, 0);
        ic_minus(cr, (Icon){ PADX + 56, mid, 52 });
        ic_plus(cr, (Icon){ W - PADX - 56, mid, 52 });
        hit(PADX, py - 12, 112, 112, A_VOL_DOWN, 0, 1);
        hit(W - PADX - 112, py - 12, 112, 112, A_VOL_UP, 0, 1);
        double bx = PADX + 140, bw = CW - 280, segw = (bw - 9 * 12) / 10.0;
        for (int i = 0; i < 10; i++) {
            double sx = bx + i * (segw + 12);
            gray(cr, (i + 1) * 10 <= S.vol + 4 ? 0 : 0xdd);
            rrect(cr, sx, mid - 14, segw, 28, 6);
            cairo_fill(cr);
            hit(sx - 6, py - 12, segw + 12, 112, A_VOL_SET, (i + 1) * 10, 0);
        }
    } else {
        int connected = S.bt[0] != 0;
        const char *label = connected ? S.bt : "No headphones";
        double tw = MIN(text_w(&T_PILL, label), has_lyr && has_speed(tk) ? 190 : has_lyr || has_speed(tk) ? 300 : 420);
        double pw = 20 + 44 + 16 + tw + 28;
        gray(cr, connected ? 0 : 0x88);
        pill(cr, PADX, py, pw, ph, 0);
        ic_headphones(cr, (Icon){ PADX + 20 + 22, mid, 44 });
        gray(cr, connected ? 0 : 0x55);
        text(cr, &T_PILL, PADX + 20 + 44 + 16, mid + 11, LEFT, tw, label);
        hit(PADX, py - 12, pw, 112, A_BT, 0, 1);

        double uw = 28 + 44 + 14 + text_w(&T_PILL, "Up next") + 28, ux = W - PADX - uw;
        gray(cr, 0);
        pill(cr, ux, py, uw, ph, 1);
        gray(cr, 0xff);
        ic_list(cr, (Icon){ ux + 28 + 22, mid, 44 });
        text(cr, &T_PILL, ux + 28 + 44 + 14, mid + 11, LEFT, 0, "Up next");
        hit(ux, py - 12, uw, 112, A_QUEUE, 0, 1);
        gray(cr, 0);
        ic_volume(cr, (Icon){ ux - 8 - 56, mid, 52 });
        hit(ux - 8 - 112, py - 12, 112, 112, A_VOLPANEL, 0, 1);
        double mx = ux - 8 - 112 - 56;
        gray(cr, S.sleep ? 0 : 0x88);
        ic_moon(cr, (Icon){ mx, mid, 48 });
        double lw = 0;
        if (S.sleep) {
            char t[32];
            if (S.sleep > 0) snprintf(t, sizeof t, "%d min", (S.sleep + 59) / 60);
            else snprintf(t, sizeof t, "%s", S.sleep == -1 ? "Track" : "Queue");
            gray(cr, 0);
            lw = text(cr, &T_SMALL, mx - 40, mid + 10, RIGHT, 0, t) + 8;
        }
        hit(mx - 56 - lw, py - 12, 112 + lw, 112, A_SLEEPMENU, 0, 1);
        double lx = mx - 56 - lw - 64;
        if (has_speed(tk)) {
            char sp[16];
            fmt_speed(sp, sizeof sp, S.speed);
            static const Style T_SPEED = { F_INTER_SEMI, 38, 0, 0 };
            gray(cr, 0);
            text(cr, &T_SPEED, lx, mid + 13, CENTER, 0, sp);
            hit(lx - 56, py - 12, 112, 112, A_SPEED, 0, 1);
            lx -= 112;
        }
        if (has_lyr) {   /* a quote mark: show the words instead of the cover */
            static const Style T_QUOTE = { F_DISPLAY, 104, 0, 0 };
            if (lyrics_on_) { gray(cr, 0); pill(cr, lx - 44, mid - 40, 88, 80, 1); gray(cr, 0xff); }
            else gray(cr, 0);
            text(cr, &T_QUOTE, lx, mid + 64, CENTER, 0, "\xe2\x80\x9c");
            hit(lx - 56, py - 12, 112, 112, A_LYRICS, 0, 1);
        }
    }
}

/* ===================================================================== */
/* Queue                                                                   */
/* ===================================================================== */

/* ===================================================================== */
/* Folder                                                                  */
/* ===================================================================== */

#define F_TOP 456
#define F_PER ((PAGER_Y - F_TOP) / 112)

static void draw_folder(cairo_t *cr)
{
    Frame *f = &TOP;
    Folder *fd = &folders_[f->id];
    draw_back(cr, fd->parent > 0 ? folders_[fd->parent].name : "Folders");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, fd->name);
    char meta[96];
    if (fd->nsubs) snprintf(meta, sizeof meta, "%d folder%s \xc2\xb7 %d song%s", fd->nsubs, fd->nsubs == 1 ? "" : "s",
                            fd->total, fd->total == 1 ? "" : "s");
    else snprintf(meta, sizeof meta, "%d song%s", fd->total, fd->total == 1 ? "" : "s");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 288, LEFT, CW, meta);
    if (fd->total) {
        double by0 = 328;
        gray(cr, 0);
        double pw = 32 + 40 + 14 + text_w(&T_BTN, "Play all") + 40;
        pill(cr, PADX, by0, pw, 96, 1);
        gray(cr, 0xff);
        ic_play(cr, (Icon){ PADX + 32 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, PADX + 32 + 40 + 14, by0 + 59, LEFT, 0, "Play all");
        hit(PADX, by0, pw, 96, A_PLAY_VIEW, 0, 1);
        double sx = PADX + pw + 20, sw = 28 + 40 + 14 + text_w(&T_BTN, "Shuffle") + 36;
        gray(cr, 0);
        pill(cr, sx, by0, sw, 96, 0);
        ic_shuffle(cr, (Icon){ sx + 28 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, sx + 28 + 40 + 14, by0 + 59, LEFT, 0, "Shuffle");
        hit(sx, by0, sw, 96, A_SHUFFLE_VIEW, 0, 1);
    }
    int pages = pages_for(folder_entries(f->id), F_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    draw_folder_rows(cr, f->id, F_TOP, F_PER, f->page);
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}

/* ===================================================================== */
/* Sheet, toast, keyboard                                                  */
/* ===================================================================== */

#define SHEET_ROW 108


/* Menus: a picture per action. Lists of like items (playlists, choices) go without. */
enum SetId {
    SET_SRV_ON = 100, SET_SRV_SYNC, SET_SRV_EVERY, SET_SRV_NAME, SET_SRV_ADDR, SET_SRV_LOGIN, SET_SRV_LIB, SET_SRV_RATE,
    SET_SRV_OPTS, SET_SRV_PHONE, SET_SRV_CLEAR, SET_SRV_ALL, SET_SRV_REMOVE, SET_SRV_OPT, SET_SRV_HOURS, SET_SRV_RETRY,   /* one media server's page */
    SET_TAB = 1, SET_START_TAB, SET_START_VIEW, SET_LEVEL, SET_RESUME, SET_UPLOAD_CODE, SET_SERVERS, SET_UPLOAD,
    SET_PAGE, SET_EQ, SET_BASS, SET_TREBLE, SET_BALANCE, SET_MONO, SET_SOUND_RESET, SET_CROSSFADE, SET_THEME,
    SET_TEXT, SET_TIMEOUT, SET_IDLE_SLEEP, SET_PROGRESS, SET_MINLEN, SET_RETAG, SET_CLEAR_CACHE, SET_CACHE_GB, SET_CLEAR_ART,
    SET_CLEAR_HISTORY, SET_RESET, SET_BAL_RESET, SET_STATUS_BAR,
    SET_POD_AUTODL, SET_POD_DELETE, SET_POD_BACK, SET_POD_FWD, SET_POD_SPEED, SET_CLEAR_PODS, SET_SCROB_PAUSE, SET_SCROB_LB_OFF,
    SET_SCROB_LFM_OFF, SET_SPOTIFY, SET_SPOT_RATE, SET_SPOT_FORGET, SET_PRESET, SET_OWN_SOUND, SET_LOOKUP, SET_FIND_COVERS,
};

static IconFn row_icon_id(int id);
static IconFn tab_icon(int t);
static void ic_heart_full(cairo_t *cr, Icon ic) { ic_heart(cr, ic, 1); }

/* Choices that differ in kind get a picture each; lists of numbers have one,
 * beside the sheet's title. */
static IconFn choice_icon(const SheetItem *it)
{
    if (sheet_.choice == SET_START_TAB) return tab_icon(it->arg);
    if (sheet_.choice == SET_THEME) return it->arg == THEME_DARK ? ic_moon : ic_sun;
    if (sheet_.choice == SET_LEVEL) return it->arg == RG_OFF ? ic_close : it->arg == RG_TRACK ? ic_note : ic_disc;
    if (sheet_.choice >= CH_SORT) {
        const char *l = it->label;
        return !strcmp(l, "Artist") ? ic_person : !strcmp(l, "Album") || !strcmp(l, "Most albums") ? ic_disc
             : !strcmp(l, "Newest") ? ic_star : !strcmp(l, "Recently added") ? ic_plus : !strcmp(l, "Longest") ? ic_clock
             : !strcmp(l, "Most songs") ? ic_note : ic_text_size;
    }
    return NULL;
}

static IconFn sheet_icon(const SheetItem *it)
{
    switch (it->act) {
    case 0: return ic_close;
    case SA_CHOICE: return choice_icon(it);
    case SA_SLEEP: return it->arg == 0 ? ic_close : it->arg == -1 ? ic_note : it->arg == -2 ? ic_list : ic_clock;
    case SA_TO_PLAYLIST: return lib->playlists[it->arg].favourites ? ic_heart_full : ic_list;
    case SA_POD_NEXT: return ic_play_next;
    case SA_POD_QUEUE: return ic_list;
    case SA_POD_GET: return ic_download;
    case SA_POD_RMDL: return ic_trash;
    case SA_POD_PLAYED: case SA_POD_ALLPLAYED: return ic_check;
    case SA_POD_UNSUB: case SA_RAD_REMOVE: return ic_minus;
    case SA_PLAY_NEXT: case SA_Q_NEXT: return ic_play_next;
    case SA_ADD_QUEUE: return ic_list;
    case SA_ADD_PLAYLIST: case SA_NEW_PLAYLIST: return ic_plus;
    case SA_GOTO_ALBUM: return ic_disc;
    case SA_GOTO_ARTIST: return ic_person;
    case SA_PL_REMOVE: case SA_Q_REMOVE: return ic_minus;
    case SA_PL_UP: return ic_arrow_up;
    case SA_PL_DOWN: return ic_arrow_down;
    case SA_DELETE_PL: case SA_DELETE_YES: return ic_trash;
    case SA_MORE: return ic_more;
    case SA_OPEN_FOLDER: return ic_folder;
    case SA_FILE_INFO: return ic_info;
    case SA_KEEP_OFFLINE: case SA_KEEP_PL: return ic_download;
    case SA_UNKEEP_PL: return ic_cloud;
    case SA_RADIO: return ic_radio;
    case SA_LYR_FIND: case SA_LYR_FORGET: return ic_doc;
    case SA_ART_FIND: case SA_ART_FORGET: return ic_image;
    case SA_MARK_RENAME: return ic_text_size;
    case SA_MARK_DELETE: return ic_trash;
    case SA_BT_DEV: case SA_BT_NEW: return ic_bluetooth;
    case SA_BT_SCAN: return ic_search;
    case SA_BT_POWER: return ic_power;
    case SA_HOME_LIB: return ic_library;
    case SA_HOME_KINDLE: return ic_close;
    case SA_QUIT_ALL: return ic_power;
    }
    return NULL;
}

static void draw_sheet(cairo_t *cr)
{
    nhits = 0; /* the screen underneath doesn't take taps while a sheet is up */
    hit(0, 0, W, H, A_SHEET_CLOSE, 0, 0);
    int n = sheet_.n;
    double head = sheet_.sub[0] ? 150 : 112;
    double h = head + n * SHEET_ROW + 40;
    double y0 = H - h;
    /* the page above gets a light screen so the sheet reads as on top */
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, W, y0);
    cairo_clip(cr);
    gray(cr, 0xff);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
    cairo_paint(cr);
    cairo_restore(cr);
    gray(cr, 0xff);
    cairo_rectangle(cr, 0, y0, W, h);
    cairo_fill(cr);
    gray(cr, 0);
    cairo_rectangle(cr, 0, y0, W, 4);
    cairo_fill(cr);
    hit(0, y0, W, h, A_NONE, 0, 0); /* taps on the sheet's blank parts do nothing */
    double hx = PADX;
    IconFn hic = sheet_.kind != SH_CHOICE ? NULL : sheet_.choice >= CH_SORT ? ic_sliders
               : sheet_.choice == CH_BOOK_SPEED ? ic_speed : row_icon_id(sheet_.choice);
    if (hic) { hic(cr, (Icon){ PADX + 26, y0 + (sheet_.sub[0] ? 82 : 58), 52 }); hx += ROW_IN; }
    text(cr, &T_CONTEXT, hx, y0 + 70, LEFT, CW - 80 - (hx - PADX), sheet_.title);
    if (sheet_.sub[0]) { gray(cr, 0x55); text(cr, &T_META, hx, y0 + 116, LEFT, CW - 80 - (hx - PADX), sheet_.sub); }
    gray(cr, 0);
    ic_close(cr, (Icon){ W - PADX - 28, y0 + 58, 44 });
    hit(W - PADX - 84, y0 + 4, 112, 108, A_SHEET_CLOSE, 0, 1);
    for (int i = 0; i < n; i++) {
        SheetItem *it = &sheet_.items[i];
        double y = y0 + head + i * SHEET_ROW;
        gray(cr, 0xdd);
        cairo_rectangle(cr, PADX, y, CW, 2);
        cairo_fill(cr);
        gray(cr, 0);
        IconFn icf = sheet_icon(it);
        double lx = PADX;
        if (icf) { icf(cr, (Icon){ PADX + 24, y + SHEET_ROW / 2.0, 46 }); lx += 76; }
        text(cr, it->on ? &T_ROW_ON : &T_ROW, lx, y + 68, LEFT, CW - 80 - (lx - PADX), it->label);
        if (it->on) { gray(cr, 0); cairo_arc(cr, W - PADX - 20, y + SHEET_ROW / 2.0, 12, 0, 2 * M_PI); cairo_fill(cr); }
        hit(0, y + 2, W, SHEET_ROW - 2, A_SHEET, i, 1);
    }
}

static void draw_toast(cairo_t *cr)
{
    double tw = MIN(text_w(&T_BTN, toast_), CW - 80);
    double w = tw + 80, h = 88;
    double y = (S.ok && S.path[0] && TOP.v != V_NOW && TOP.v != V_KEYBOARD ? H - MINI_H : H) - h - 36;
    double x = (W - w) / 2;
    gray(cr, 0);
    pill(cr, x, y, w, h, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W / 2.0, y + h / 2 + 11, CENTER, tw, toast_);
}

static double mark_new_pos_;
#include "keyboard.c"

static void draw_keyboard(cairo_t *cr)
{
    draw_back(cr, "Cancel");
    hits[nhits - 1].act = A_KB_CANCEL;
    int kind = TOP.id;
    static const char *const titles[] = { "New playlist", "New bookmark", "Rename bookmark", "New preset", "Rename server" };
    static const char *const go[] = { "Create playlist", "Save bookmark", "Rename", "Save preset", "Rename" };
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, titles[kind]);
    char sub[96] = "";
    if (kind == KB_PLAYLIST) snprintf(sub, sizeof sub, "%d song%s will go in", kb_ntracks, kb_ntracks == 1 ? "" : "s");
    else if (kind == KB_MARK) {
        char at[32];
        fmt_duration(at, sizeof at, mark_new_pos_);
        snprintf(sub, sizeof sub, "At %s. The name is optional.", at);
    } else if (kind == KB_PRESET) snprintf(sub, sizeof sub, "Keeps the equalizer as it is now");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 288, LEFT, CW, sub);

    /* the name field */
    double fy = 340;
    gray(cr, 0);
    cairo_rectangle(cr, PADX, fy + 110, CW, 3);
    cairo_fill(cr);
    Style field = { F_DISPLAY_IT, 72, 0, 0 };
    kb_field(cr, &field, PADX, fy + 86, CW, 1, 0, "Name");
    hit(PADX, fy, CW, 120, A_KB_CARET, 0, 0);
    draw_keys(cr);
    /* create */
    double cw = 40 + text_w(&T_BTN, go[kind]) + 40, cy = fy + 160;
    gray(cr, kb_ready() ? 0 : 0xaa);
    pill(cr, W - PADX - cw, cy, cw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - cw / 2, cy + 59, CENTER, 0, go[kind]);
    if (kb_ready()) hit(W - PADX - cw, cy, cw, 96, A_KB_DONE, 0, 1);
}

/* ===================================================================== */
/* Settings                                                                */
/* ===================================================================== */

enum { PG_ROOT, PG_LIBRARY, PG_SOUND, PG_PLAYBACK, PG_DISPLAY, PG_ADD, PG_STORAGE, PG_SPOTIFY, PG_SCROBBLE, PG_ABOUT, NPAGES,
       PG_SERVER = NPAGES, PG_SRV_OPTS };   /* one media server, and a helper's own settings */
static const char *const page_names[NPAGES] = { "Settings", "Library", "Sound", "Playback", "Display", "Add music",
                                                "Storage", "Spotify Connect", "Scrobbling",
                                                "About & reset" };
typedef struct {
    int header; const char *label; char sub[160]; char value[64];
    int toggle, on, id, arg, stepper, eqblock, balblock;
    const char *button;   /* a small pill instead of the chevron: the row acts, it doesn't open */
    void (*icon)(cairo_t *, Icon);   /* settings home: a picture for each page; others get row_icon() */
} SRow;
static int srv_rows(int page, SRow *r);
static const char *srv_page_name(void);
static IconFn srv_row_icon(int id);
static enum Present srv_set(int id, int arg);
static void srv_choice(int id);
static enum Present srv_choice_set(int id, int v);
static int srv_named(void);

static long long st_music_, st_free_, st_cache_, st_art_, st_pods_;   /* Storage page sizes, measured on opening it */
static int confirm_id_;
static double confirm_at_;

static long long du(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return 0;
    long long sum = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        sum += S_ISDIR(st.st_mode) ? du(p) : (long long)st.st_size;
    }
    closedir(d);
    return sum;
}
static void measure_storage(void)
{
    st_music_ = du(MUSIC_DIR);
    st_cache_ = du(REMOTE_DIR "/cache");
    st_art_ = du(ART_DIR) + du(REMOTE_DIR "/covers");
    st_pods_ = pod_storage();
    struct statvfs v;
    st_free_ = statvfs(MUSIC_DIR, &v) ? 0 : (long long)v.f_bavail * v.f_frsize;
}
static void fmt_size(char *out, size_t cap, long long b)
{
    if (b >= 1LL << 30) snprintf(out, cap, "%.1f GB", b / 1073741824.0);
    else if (b >= 1 << 20) snprintf(out, cap, "%.0f MB", b / 1048576.0);
    else snprintf(out, cap, "%lld KB", b >> 10);
}

static int settings_rows(int page, SRow *r)
{
    if (page >= NPAGES) return srv_rows(page, r);
    int n = 0;
    char a[64], b[64];
    if (page == PG_ROOT) {
        static const char *subs[NPAGES] = { 0, "Tabs, covers, scanning", "Equalizer, presets, balance, mono, headphones",
                                            "Crossfade, levelling, resuming, podcasts", "Theme, text size, status bar, sleep",
                                            "Wi-Fi upload, media servers", "Space used, caches, history",
                                            "Play here from the Spotify app",
                                            "ListenBrainz and Last.fm", "Version, licences, start over" };
        for (int pg = 1; pg < NPAGES; pg++) {
            static void (*const icons[NPAGES])(cairo_t *, Icon) = { 0, ic_library, ic_sliders, ic_play_circle, ic_contrast,
                                                                     ic_download, ic_storage, ic_spotify, ic_bars, ic_info };
            SRow x = { .label = page_names[pg], .id = SET_PAGE, .arg = pg, .icon = icons[pg] };
            snprintf(x.sub, sizeof x.sub, "%s", subs[pg]);
            r[n++] = x;
        }
        return n;
    }
    if (page == PG_LIBRARY) {
        r[n++] = (SRow){ .header = 1, .label = "TABS" };
        for (int k = 0; k < NTABS; k++) {
            int t = tab_order[k];
            SRow x = { .label = tab_names[t], .toggle = 1, .on = !!(cfg.tabs & (1u << t)), .id = SET_TAB, .arg = t };
            if (t == TAB_RECENT) snprintf(x.sub, sizeof x.sub, "Continue listening, recently played, suggestions");
            if (t == TAB_PODCASTS) snprintf(x.sub, sizeof x.sub, "Shows you subscribe to");
            if (t == TAB_RADIO) snprintf(x.sub, sizeof x.sub, "Internet radio stations");
            r[n++] = x;
        }
        r[n++] = (SRow){ .header = 1, .label = "OPENING" };
        SRow st = { .label = "Library opens on", .id = SET_START_TAB };
        snprintf(st.value, sizeof st.value, "%s", tab_names[cfg.start_tab]);
        r[n++] = st;
        SRow sv = { .label = "Now Playing first", .toggle = 1, .on = cfg.start_view == START_NOW, .id = SET_START_VIEW };
        snprintf(sv.sub, sizeof sv.sub, "If music is playing when Sleeve opens");
        r[n++] = sv;
        r[n++] = (SRow){ .header = 1, .label = "COVERS AND LYRICS" };
        SRow lk = { .label = "Look up what's missing", .toggle = 1, .on = cfg.lookup, .id = SET_LOOKUP };
        snprintf(lk.sub, sizeof lk.sub, "Sends song names to Apple and LRCLIB");
        r[n++] = lk;
        SRow fc = { .label = "Covers for every album", .id = SET_FIND_COVERS, .button = "Find" };
        snprintf(fc.sub, sizeof fc.sub, "About 20 a minute");
        r[n++] = fc;
        r[n++] = (SRow){ .header = 1, .label = "SCANNING" };
        SRow ml = { .label = "Skip short files", .id = SET_MINLEN };
        if (cfg.min_len) snprintf(ml.value, sizeof ml.value, "Under %d s", cfg.min_len); else snprintf(ml.value, sizeof ml.value, "Off");
        snprintf(ml.sub, sizeof ml.sub, "Hides jingles and sound effects");
        r[n++] = ml;
        SRow rt = { .label = "Read every file again", .id = SET_RETAG, .button = "Read" };
        snprintf(rt.sub, sizeof rt.sub, "After editing tags on a computer");
        r[n++] = rt;
        return n;
    }
    if (page == PG_SOUND) {
        r[n++] = (SRow){ .header = 1, .label = "EQUALIZER", .id = SET_SOUND_RESET, .button = "Reset sound" };
        r[n++] = (SRow){ .eqblock = 1 };
        SRow pr = { .label = "Preset", .id = SET_PRESET };
        preset_now(pr.value, sizeof pr.value);
        r[n++] = pr;
        r[n++] = (SRow){ .header = 1, .label = "BALANCE", .id = SET_BAL_RESET, .button = "Centre" };
        r[n++] = (SRow){ .balblock = 1 };
        SRow mo = { .label = "Mono", .toggle = 1, .on = cfg.mono, .id = SET_MONO };
        snprintf(mo.sub, sizeof mo.sub, "Both ears hear everything");
        r[n++] = mo;
        SRow ow = { .label = "Own sound for these headphones", .toggle = 1, .on = S.sdev[0] != 0, .id = SET_OWN_SOUND };
        if (S.sdev[0]) snprintf(ow.sub, sizeof ow.sub, "Comes on with %s", S.sdev);
        else if (S.bt[0]) snprintf(ow.sub, sizeof ow.sub, "%s uses the same sound as the rest", S.bt);
        else snprintf(ow.sub, sizeof ow.sub, "Connect headphones first");
        r[n++] = ow;
        return n;
    }
    if (page == PG_PLAYBACK) {
        SRow cf = { .label = "Crossfade", .id = SET_CROSSFADE };
        if (cfg.crossfade) snprintf(cf.value, sizeof cf.value, "%d s", cfg.crossfade); else snprintf(cf.value, sizeof cf.value, "Off");
        snprintf(cf.sub, sizeof cf.sub, "%s", cfg.crossfade ? "Songs fade into each other" : "Albums play without gaps");
        r[n++] = cf;
        SRow lv = { .label = "Volume levelling", .id = SET_LEVEL };
        static const char *lvl[] = { "Off", "By track", "By album" };
        snprintf(lv.value, sizeof lv.value, "%s", lvl[cfg.levelling]);
        snprintf(lv.sub, sizeof lv.sub, "%s", cfg.levelling == RG_OFF ? "Uses ReplayGain tags when on"
                                            : cfg.levelling == RG_TRACK ? "Every song at the same loudness"
                                                                        : "Albums keep their quiet parts");
        r[n++] = lv;
        SRow rs = { .label = "Remember my place", .toggle = 1, .on = cfg.resume, .id = SET_RESUME };
        snprintf(rs.sub, sizeof rs.sub, "In long files and podcasts");
        r[n++] = rs;
        r[n++] = (SRow){ .header = 1, .label = "PODCASTS" };
        SRow pa = { .label = "Download new episodes", .toggle = 1, .on = cfg.pod_autodl, .id = SET_POD_AUTODL };
        snprintf(pa.sub, sizeof pa.sub, "The latest of each show");
        r[n++] = pa;
        SRow pd = { .label = "Delete after playing", .toggle = 1, .on = cfg.pod_delete_played, .id = SET_POD_DELETE };
        snprintf(pd.sub, sizeof pd.sub, "Once heard to the end");
        r[n++] = pd;
        SRow sp = { .label = "Playback speed", .id = SET_POD_SPEED };
        snprintf(sp.sub, sizeof sp.sub, "Audiobooks keep their own");
        fmt_speed(sp.value, sizeof sp.value, cfg.pod_speed);
        r[n++] = sp;
        SRow pb = { .label = "Skip back", .id = SET_POD_BACK };
        snprintf(pb.value, sizeof pb.value, "%d s", cfg.pod_skip_back);
        r[n++] = pb;
        SRow pf = { .label = "Skip forward", .id = SET_POD_FWD };
        snprintf(pf.value, sizeof pf.value, "%d s", cfg.pod_skip_fwd);
        r[n++] = pf;
        return n;
    }
    if (page == PG_SPOTIFY) {
        SRow on = { .label = "Show this Kindle in Spotify", .toggle = 1, .on = cfg.spotify, .id = SET_SPOTIFY };
        snprintf(on.sub, sizeof on.sub, "Shows up as Kindle on the same Wi-Fi");
        r[n++] = on;
        if (cfg.spotify) {
            SRow st = { .label = "Status" };
            switch (S.spot) {
            case CONNECT_MISSING: snprintf(st.sub, sizeof st.sub, "Files missing. Install Sleeve again."); break;
            case CONNECT_NO_WIFI: snprintf(st.sub, sizeof st.sub, "Waiting for Wi-Fi"); break;
            case CONNECT_WAITING: snprintf(st.sub, sizeof st.sub, "Ready. Pick Kindle in the Spotify app"); break;
            case CONNECT_ONLINE: snprintf(st.sub, sizeof st.sub, "%s", now_kind() == NK_SPOT ? "Playing from Spotify" : "Ready. Pick Kindle in the Spotify app"); break;
            case CONNECT_OFFLINE: snprintf(st.sub, sizeof st.sub, "Can't reach Spotify. Trying again"); break;
            default: snprintf(st.sub, sizeof st.sub, "Starting\xe2\x80\xa6");
            }
            r[n++] = st;
        }
        SRow ra = { .label = "Sound quality", .id = SET_SPOT_RATE };
        snprintf(ra.value, sizeof ra.value, "%d kbps", cfg.spotify_rate);
        r[n++] = ra;
        if (!access(SPOTIFY_DIR "/credentials.json", F_OK)) {
            SRow ac = { .label = "Spotify account", .id = SET_SPOT_FORGET, .button = "Forget" };
            if (S.suser[0]) snprintf(ac.sub, sizeof ac.sub, "Signed in as %s", S.suser);
            else snprintf(ac.sub, sizeof ac.sub, "Signed in");
            r[n++] = ac;
        }
        r[n++] = (SRow){ .header = 1, .label = "GOOD TO KNOW" };
        SRow pr = { .label = "Needs Spotify Premium" };
        snprintf(pr.sub, sizeof pr.sub, "Free accounts won't work");
        r[n++] = pr;
        SRow wh = { .label = "Who can play here" };
        snprintf(wh.sub, sizeof wh.sub, "Anyone on this Wi-Fi with Premium");
        r[n++] = wh;
        SRow wn = { .label = "When it shows up" };
        snprintf(wn.sub, sizeof wn.sub, "While Sleeve is open, and 15 minutes after");
        r[n++] = wn;
        return n;
    }
    if (page == PG_SCROBBLE) {
        ScrobbleCfg sc;
        scrobble_cfg_load(&sc);
        ScrobbleStatus ss;
        scrobble_status(&ss);
        SRow lb = { .label = "ListenBrainz" };
        if (sc.lb_token[0]) { snprintf(lb.sub, sizeof lb.sub, "Connected as %s", sc.lb_user); lb.id = SET_SCROB_LB_OFF; lb.button = "Disconnect"; }
        else snprintf(lb.sub, sizeof lb.sub, "%s", ss.err_lb[0] ? ss.err_lb : "Not connected");
        r[n++] = lb;
        SRow lf = { .label = "Last.fm" };
        if (sc.lfm_sk[0]) { snprintf(lf.sub, sizeof lf.sub, "Connected as %s", sc.lfm_user); lf.id = SET_SCROB_LFM_OFF; lf.button = "Disconnect"; }
        else snprintf(lf.sub, sizeof lf.sub, "%s", ss.err_lfm[0] ? ss.err_lfm : "Not connected");
        r[n++] = lf;
        SRow co = { .label = "Connect an account", .id = SET_UPLOAD };
        snprintf(co.sub, sizeof co.sub, "Sign in from a phone");
        r[n++] = co;
        r[n++] = (SRow){ .header = 1, .label = "SENDING" };
        SRow pz = { .label = "Pause scrobbling", .toggle = 1, .on = sc.off, .id = SET_SCROB_PAUSE };
        snprintf(pz.sub, sizeof pz.sub, "Plays aren't sent");
        r[n++] = pz;
        SRow st = { .label = "Plays sent" };
        int waiting = MAX(ss.queued_lb, ss.queued_lfm);
        if (waiting) snprintf(st.sub, sizeof st.sub, "%d sent \xc2\xb7 %d waiting for Wi-Fi", ss.sent, waiting);
        else snprintf(st.sub, sizeof st.sub, "%d sent", ss.sent);
        r[n++] = st;
        SRow nv = { .label = "Subsonic servers" };
        snprintf(nv.sub, sizeof nv.sub, "Plays count there too");
        r[n++] = nv;
        return n;
    }
    if (page == PG_DISPLAY) {
        SRow th = { .label = "Theme", .id = SET_THEME };
        snprintf(th.value, sizeof th.value, "%s", cfg.theme == THEME_DARK ? "Dark" : "Light");
        r[n++] = th;
        SRow tx = { .label = "Larger text", .toggle = 1, .on = cfg.text_large, .id = SET_TEXT };
        snprintf(tx.sub, sizeof tx.sub, "Bigger text in lists and settings");
        r[n++] = tx;
        SRow sb = { .label = "Status bar", .toggle = 1, .on = cfg.status_bar, .id = SET_STATUS_BAR };
        snprintf(sb.sub, sizeof sb.sub, "Time, Wi-Fi, Bluetooth, battery");
        r[n++] = sb;
        SRow to = { .label = "Screen sleeps after", .id = SET_TIMEOUT };
        if (cfg.screen_timeout) snprintf(to.value, sizeof to.value, "%d min", cfg.screen_timeout); else snprintf(to.value, sizeof to.value, "Never");
        snprintf(to.sub, sizeof to.sub, "Music keeps playing. Tap to wake.");
        r[n++] = to;
        r[n++] = (SRow){ .header = 1, .label = "BATTERY" };
        SRow is = { .label = "Sleep when nothing plays", .id = SET_IDLE_SLEEP };
        if (cfg.idle_sleep) snprintf(is.value, sizeof is.value, "%d min", cfg.idle_sleep); else snprintf(is.value, sizeof is.value, "Never");
        snprintf(is.sub, sizeof is.sub, "The power button wakes it");
        r[n++] = is;
        SRow pr = { .label = "Now Playing clock", .id = SET_PROGRESS };
        static const char *rates[] = { "Every second", "Every 10 s", "Per song" };
        snprintf(pr.value, sizeof pr.value, "%s", rates[cfg.progress_rate]);
        snprintf(pr.sub, sizeof pr.sub, "Fewer screen updates save battery");
        r[n++] = pr;
        return n;
    }
    if (page == PG_ADD) {
        SRow up = { .label = "Upload over Wi-Fi", .id = SET_UPLOAD };
        snprintf(up.sub, sizeof up.sub, "From a phone or computer");
        r[n++] = up;
        SRow uc = { .label = "Ask for a code", .toggle = 1, .on = cfg.upload_code, .id = SET_UPLOAD_CODE };
        snprintf(uc.sub, sizeof uc.sub, "%s", cfg.upload_code ? "Typed in the browser"
                                                             : "Anyone on your Wi-Fi can upload");
        r[n++] = uc;
        SRow ms = { .label = "Media servers", .id = SET_SERVERS };
        snprintf(ms.sub, sizeof ms.sub, "Jellyfin, Emby, Plex, Subsonic, Sleeve Helper");
        r[n++] = ms;
        return n;
    }
    if (page == PG_STORAGE) {
        SRow mu = { .label = "Music folder" };
        fmt_size(a, sizeof a, st_music_);
        fmt_size(b, sizeof b, st_free_);
        snprintf(mu.sub, sizeof mu.sub, "%s of music \xc2\xb7 %s free on the Kindle", a, b);
        r[n++] = mu;
        r[n++] = (SRow){ .header = 1, .label = "CACHES" };
        SRow sc = { .label = "Server songs kept", .id = SET_CLEAR_CACHE, .button = "Clear" };
        fmt_size(a, sizeof a, st_cache_);
        snprintf(sc.sub, sizeof sc.sub, "%s, plays without Wi-Fi", a);
        r[n++] = sc;
        SRow cl = { .label = "Keep at most", .id = SET_CACHE_GB };
        snprintf(cl.value, sizeof cl.value, "%d GB", cfg.cache_gb);
        snprintf(cl.sub, sizeof cl.sub, "Oldest songs go first");
        r[n++] = cl;
        SRow ar = { .label = "Album art", .id = SET_CLEAR_ART, .button = "Clear" };
        fmt_size(a, sizeof a, st_art_);
        snprintf(ar.sub, sizeof ar.sub, "%s", a);
        r[n++] = ar;
        SRow pe = { .label = "Podcast episodes", .id = SET_CLEAR_PODS, .button = "Clear" };
        fmt_size(a, sizeof a, st_pods_);
        snprintf(pe.sub, sizeof pe.sub, "%s downloaded", a);
        r[n++] = pe;
        r[n++] = (SRow){ .header = 1, .label = "HISTORY" };
        SRow hi = { .label = "Playback history", .id = SET_CLEAR_HISTORY, .button = "Clear" };
        snprintf(hi.sub, sizeof hi.sub, "Play counts and places in books");
        r[n++] = hi;
        return n;
    }
    SRow ab = { .label = "Sleeve " SLEEVE_VERSION };
    snprintf(ab.sub, sizeof ab.sub, "A music player for Kindle");
    r[n++] = ab;
    SRow li = { .label = "Licences" };
    snprintf(li.sub, sizeof li.sub, "In extensions/sleeve/licenses");
    r[n++] = li;
    SRow rs = { .label = "All settings", .id = SET_RESET, .button = "Reset" };
    snprintf(rs.sub, sizeof rs.sub, "Music and servers stay");
    r[n++] = rs;
    return n;
}

#define SET_TOP 300
static double eq_top_;


/* Balance: one horizontal fader, left to right, centre marked. */
#define BAL_BLOCK_H 190
static double bal_top_;
static void draw_bal_block(cairo_t *cr, double y)
{
    double x0 = PADX + 70, x1 = W - PADX - 70, ty = y + 110, mid = (x0 + x1) / 2;
    double kx = mid + cfg.balance / 10.0 * (x1 - mid);
    char val[32];
    if (!cfg.balance) snprintf(val, sizeof val, "Centre");
    else snprintf(val, sizeof val, "%s %d%%", cfg.balance < 0 ? "Left" : "Right", abs(cfg.balance) * 10);
    gray(cr, 0);
    text(cr, &T_ROW_ON, kx, ty - 52, CENTER, 0, val);
    text(cr, &T_ROW, PADX, ty + 12, LEFT, 0, "L");
    text(cr, &T_ROW, W - PADX, ty + 12, RIGHT, 0, "R");
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, 3);
    cairo_move_to(cr, x0, ty); cairo_line_to(cr, x1, ty); cairo_stroke(cr);
    cairo_move_to(cr, mid, ty - 20); cairo_line_to(cr, mid, ty + 20); cairo_stroke(cr);
    cairo_set_line_width(cr, 12);
    cairo_move_to(cr, mid, ty); cairo_line_to(cr, kx, ty); cairo_stroke(cr);
    gray(cr, 0xff);
    cairo_arc(cr, kx, ty, 30, 0, 2 * M_PI); cairo_fill_preserve(cr);
    gray(cr, 0);
    cairo_set_line_width(cr, 3); cairo_stroke(cr);
    hit(x0 - 40, ty - 60, x1 - x0 + 80, 120, A_SET_BALV, 0, 0);
}
static enum Present bal_drag(int x, int commit)
{
    double x0 = PADX + 70, x1 = W - PADX - 70, mid = (x0 + x1) / 2;
    int v = (int)lround((x - mid) / (x1 - mid) * 10);
    v = CLAMP(v, -10, 10);
    if (abs(v) == 1) v = 0;   /* a little snap at the centre */
    int changed = cfg.balance != v;
    cfg.balance = v;
    static double last;
    if (commit || (changed && now_ms() - last > 350)) {
        last = now_ms();
        sound_changed();
    }
    return changed || commit ? P_FAST : (enum Present)-1;
}

/* Seven faders: bass shelf, the five bands, treble shelf. Drag or tap. */
#define EQ_BLOCK_H 570
#define EQ_TOP 70
#define EQ_LEN 400
static int *eq_slot(int k) { return k == 0 ? &cfg.bass : k == 6 ? &cfg.treble : &cfg.eq[k - 1]; }
static void draw_eq_block(cairo_t *cr, double y)
{
    static const char *names[7] = { "Bass", "60 Hz", "250 Hz", "1 kHz", "4 kHz", "12 kHz", "Treble" };
    double cw = (double)CW / 7, yt = y + EQ_TOP, yb = yt + EQ_LEN, mid = (yt + yb) / 2;
    gray(cr, 0xcc);
    cairo_set_line_width(cr, 2);
    double dash[] = { 6, 8 };
    cairo_set_dash(cr, dash, 2, 0);
    cairo_move_to(cr, PADX, mid); cairo_line_to(cr, W - PADX, mid); cairo_stroke(cr);
    cairo_set_dash(cr, NULL, 0, 0);
    for (int k = 0; k < 7; k++) {
        int v = *eq_slot(k);
        double cx = PADX + cw * (k + 0.5), ky = mid - v / 12.0 * (EQ_LEN / 2);
        gray(cr, 0);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_width(cr, 3);
        cairo_move_to(cr, cx, yt); cairo_line_to(cr, cx, yb); cairo_stroke(cr);
        cairo_set_line_width(cr, 12);
        cairo_move_to(cr, cx, mid); cairo_line_to(cr, cx, ky); cairo_stroke(cr);
        gray(cr, 0xff);
        cairo_arc(cr, cx, ky, 30, 0, 2 * M_PI); cairo_fill_preserve(cr);
        gray(cr, 0);
        cairo_set_line_width(cr, 3); cairo_stroke(cr);
        char num[16];
        snprintf(num, sizeof num, v ? "%+d" : "0", v);
        text(cr, &T_ROW_ON, cx, yt - 26, CENTER, cw, num);
        gray(cr, 0x55);
        text(cr, &T_SMALL, cx, yb + 66, CENTER, cw, names[k]);
        hit(cx - cw / 2, yt - 40, cw, EQ_LEN + 80, A_SET_EQV, k, 0);
    }
}

/* Sets the fader under the finger; saves and tells the player when commit. */
static enum Present eq_drag(int k, int y, int commit)
{
    double yt = eq_top_ + EQ_TOP, mid = yt + EQ_LEN / 2.0;
    int v = (int)lround((mid - y) / (EQ_LEN / 2.0) * 12);
    v = CLAMP(v, -12, 12);
    int changed = *eq_slot(k) != v;
    *eq_slot(k) = v;
    if (commit || changed) {
        static double last;
        if (commit || now_ms() - last > 350) {   /* live, but not on every finger move */
            last = now_ms();
            sound_changed();
        }
    }
    return changed || commit ? P_FAST : (enum Present)-1;
}
static void draw_switch(cairo_t *cr, double x, double cy, int on)
{
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    pill(cr, x, cy - 28, 100, 56, on);
    if (!on) { rrect(cr, x, cy - 28, 100, 56, 28); cairo_stroke(cr); }
    gray(cr, on ? 0xff : 0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, on ? x + 72 : x + 28, cy, 18, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void draw_stepper(cairo_t *cr, double y, const SRow *r)
{
    double xr = W - PADX, bw = 84;
    gray(cr, 0);
    cairo_set_line_width(cr, 2.5);
    for (int k = 0; k < 2; k++) {
        double x = k ? xr - bw : xr - bw - 200 - bw;
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + bw / 2, y + 56, bw / 2 - 4, 0, 2 * M_PI);
        cairo_stroke(cr);
        if (k) ic_plus(cr, (Icon){ x + bw / 2, y + 56, 40 }); else ic_minus(cr, (Icon){ x + bw / 2, y + 56, 40 });
        hit(x - 8, y, bw + 16, 112, k ? A_SET_INC : A_SET_DEC, r->id << 8 | r->arg, 1);
    }
    text(cr, &T_ROW_ON, xr - bw - 100, y + 68, CENTER, 190, r->value);
}


static void ic_skip_fwd(cairo_t *cr, Icon ic) { ic_skip(cr, ic, 1); }

static IconFn tab_icon(int t)
{
    switch (t) {
    case TAB_ALBUMS: return ic_disc;
    case TAB_ARTISTS: return ic_person;
    case TAB_SONGS: return ic_note;
    case TAB_PLAYLISTS: return ic_list;
    case TAB_FOLDERS: return ic_folder;
    case TAB_RECENT: return ic_clock;
    case TAB_GENRES: return ic_tag;
    case TAB_PODCASTS: return ic_podcast;
    case TAB_RADIO: return ic_radio;
    }
    return NULL;
}

static IconFn row_icon(const SRow *r);
static IconFn row_icon_id(int id) { return row_icon(&(SRow){ .id = id, .label = "" }); }

/* A picture for each settings row, by what it sets. */
static IconFn row_icon(const SRow *r)
{
    if (r->icon) return r->icon;
    if (r->header || r->eqblock || r->balblock) return NULL;
    if (r->id >= SET_SRV_ON) return srv_row_icon(r->id);
    switch (r->id) {
    case SET_TAB: return tab_icon(r->arg);
    case SET_START_TAB: return ic_library;
    case SET_START_VIEW: return ic_play_circle;
    case SET_MINLEN: return ic_skip_fwd;
    case SET_RETAG: return ic_refresh;
    case SET_MONO: return ic_volume;
    case SET_PRESET: return ic_sliders;
    case SET_OWN_SOUND: return ic_headphones;
    case SET_LOOKUP: return ic_search;
    case SET_FIND_COVERS: return ic_image;
    case SET_CROSSFADE: return ic_crossfade;
    case SET_LEVEL: return ic_volume;
    case SET_RESUME: return ic_bookmark;
    case SET_THEME: return ic_contrast;
    case SET_TEXT: return ic_text_size;
    case SET_STATUS_BAR: return ic_battery_row;
    case SET_TIMEOUT: case SET_IDLE_SLEEP: return ic_moon;
    case SET_PROGRESS: return ic_clock;
    case SET_UPLOAD: return ic_wifi;
    case SET_UPLOAD_CODE: return ic_lock;
    case SET_SERVERS: return ic_cloud;
    case SET_CLEAR_CACHE: return ic_cloud;
    case SET_CACHE_GB: return ic_storage;
    case SET_CLEAR_ART: return ic_image;
    case SET_CLEAR_HISTORY: return ic_clock;
    case SET_RESET: return ic_refresh;
    case SET_POD_AUTODL: return ic_download;
    case SET_POD_DELETE: return ic_trash;
    case SET_POD_SPEED: return ic_speed;
    case SET_POD_BACK: return ic_back_secs;
    case SET_POD_FWD: return ic_fwd_secs;
    case SET_CLEAR_PODS: return ic_podcast;
    case SET_SPOTIFY: return ic_spotify;
    case SET_SPOT_RATE: return ic_bars;
    case SET_SPOT_FORGET: return ic_person;
    case SET_SCROB_PAUSE: return ic_pause;
    case SET_SCROB_LB_OFF: return ic_listenbrainz;
    case SET_SCROB_LFM_OFF: return ic_lastfm;
    case 0:
        if (!strcmp(r->label, "ListenBrainz")) return ic_listenbrainz;
        if (!strcmp(r->label, "Last.fm")) return ic_lastfm;
        if (!strcmp(r->label, "Plays sent")) return ic_send;
        if (!strcmp(r->label, "Subsonic servers")) return ic_cloud;
        if (!strcmp(r->label, "Status")) return ic_info;
        if (!strcmp(r->label, "Needs Spotify Premium")) return ic_star;
        if (!strcmp(r->label, "Who can play here")) return ic_person;
        if (!strcmp(r->label, "When it shows up")) return ic_clock;
        if (!strcmp(r->label, "Music folder")) return ic_folder;
        if (!strcmp(r->label, "Licences")) return ic_doc;
        if (!strncmp(r->label, "Sleeve", 6)) return ic_info;
        return NULL;
    }
    return NULL;
}


static void draw_settings(cairo_t *cr)
{
    int pg = TOP.id;
    draw_back(cr, pg == PG_ROOT ? "Library" : pg == PG_SERVER ? "Servers" : pg == PG_SRV_OPTS ? "Server" : "Settings");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, pg >= NPAGES ? srv_page_name() : page_names[pg]);
    SRow rows[40];
    int n = settings_rows(pg, rows);
    double avail = PAGER_Y - SET_TOP;
    int starts[10], np = 0;
    double h = avail + 1;
    for (int i = 0; i < n; i++) {
        double rh = rows[i].header ? 84 : rows[i].eqblock ? EQ_BLOCK_H : rows[i].balblock ? BAL_BLOCK_H : 112;
        if (h + rh > avail || (rows[i].header && h + rh + 112 > avail)) { starts[np++] = i; h = 0; }
        h += rh;
    }
    starts[np] = n;
    int page = TOP.page = CLAMP(TOP.page, 0, np - 1);
    double y = SET_TOP;
    for (int i = starts[page]; i < starts[page + 1]; i++) {
        SRow *r = &rows[i];
        if (r->header) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y + 60, LEFT, CW, r->label);
            if (r->button) { cairo_set_line_width(cr, 2.5); draw_small_pill(cr, W - PADX, y + 8, r->button, 0, A_SET, r->id << 8); }
            y += 84;
            continue;
        }
        if (r->balblock) {
            bal_top_ = y;
            draw_bal_block(cr, y);
            y += BAL_BLOCK_H;
            continue;
        }
        if (r->eqblock) {
            eq_top_ = y;
            draw_eq_block(cr, y);
            y += EQ_BLOCK_H;
            continue;
        }
        double rw = r->stepper ? 400 : r->toggle ? 130 : r->button ? text_w(&T_BTN, r->button) + 90
                  : r->value[0] ? text_w(&T_ROW, r->value) + 80 : r->id ? 70 : 0;
        gray(cr, 0);
        double lx = PADX;
        IconFn icf = row_icon(r);
        if (icf) {
            icf(cr, (Icon){ PADX + 26, y + 60, r->icon ? 56 : 48 });
            lx += 84;
        }
        text(cr, &T_ROW, lx, y + (r->sub[0] ? 48 : 68), LEFT, CW - rw - (lx - PADX), r->label);
        if (r->sub[0]) { gray(cr, 0x55); text(cr, &T_ROW_SUB, lx, y + 88, LEFT, CW - rw - (lx - PADX), r->sub); }
        if (r->button) { cairo_set_line_width(cr, 2.5); draw_small_pill(cr, W - PADX, y + 18, r->button, 0, A_SET, r->id << 8 | r->arg); }
        else if (r->stepper) draw_stepper(cr, y, r);
        else if (r->toggle) draw_switch(cr, W - PADX - 100, y + 56, r->on);
        else if (r->value[0]) {
            gray(cr, 0);
            text(cr, &T_ROW_ON, W - PADX - 50, y + 68, RIGHT, 0, r->value);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
        } else if (r->id) {
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 56, 44 });
        }
        if (r->id && !r->stepper && !r->button) hit(PADX, y, CW, 112, A_SET, r->id << 8 | r->arg, 1);
        row_divider(cr, y + 112);
        y += 112;
    }
    draw_pager(cr, page, np);
}

static void open_settings_page(int pg)
{
    if (pg == PG_STORAGE) measure_storage();
    push(V_SETTINGS, pg);
}

/* Destructive rows ask for a second tap. */
static int confirmed(int id, const char *what)
{
    if (confirm_id_ == id && now_ms() - confirm_at_ < 5000) { confirm_id_ = 0; return 1; }
    confirm_id_ = id;
    confirm_at_ = now_ms();
    toast("Tap again to %s", what);
    return 0;
}

static void rmtree_files(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (lstat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { rmtree_files(p); rmdir(p); } else unlink(p);
    }
    closedir(d);
}

static void apply_display(void);

static void apply_display(void)
{
    gfx_set_theme(cfg.theme == THEME_DARK);
    gfx_set_text_scale(cfg.text_large ? 1.15 : 1.0);
}


/* Settings with several values pick from a list, like a dialog. */
static void choice_add(const char *label, int value, int cur) { sheet_item(label, SA_CHOICE, value, value == cur); }

static void open_choice(int id)
{
    sheet_close();
    sheet_.choice = id;
    if (id >= SET_SRV_ON && id < CH_SORT) { srv_choice(id); return; }
    switch (id) {
    case SET_START_TAB:
        sheet_open(SH_CHOICE, "Library opens on", NULL);
        for (int k = 0; k < NTABS; k++)
            if (cfg.tabs & (1u << tab_order[k])) choice_add(tab_names[tab_order[k]], tab_order[k], cfg.start_tab);
        break;
    case SET_LEVEL:
        sheet_open(SH_CHOICE, "Volume levelling", "Uses ReplayGain tags");
        choice_add("Off", RG_OFF, cfg.levelling);
        choice_add("By track: every song as loud as the next", RG_TRACK, cfg.levelling);
        choice_add("By album: albums keep their quiet parts", RG_ALBUM, cfg.levelling);
        break;
    case SET_CROSSFADE: {
        sheet_open(SH_CHOICE, "Crossfade", "Off plays albums without gaps");
        static const int v[] = { 0, 2, 4, 6, 8, 10, 12 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            if (v[i]) snprintf(l, sizeof l, "%d seconds", v[i]); else snprintf(l, sizeof l, "Off");
            choice_add(l, v[i], cfg.crossfade);
        }
        break;
    }
    case SET_THEME:
        sheet_open(SH_CHOICE, "Theme", NULL);
        choice_add("Light", THEME_LIGHT, cfg.theme);
        choice_add("Dark", THEME_DARK, cfg.theme);
        break;
    case SET_TIMEOUT: case SET_IDLE_SLEEP: {
        int idle = id == SET_IDLE_SLEEP;
        sheet_open(SH_CHOICE, idle ? "Sleep when nothing plays" : "Screen sleeps after",
                   idle ? "The power button wakes it" : "Music keeps playing. Tap to wake.");
        static const int v[] = { 0, 1, 2, 5, 10, 30 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            if (v[i]) snprintf(l, sizeof l, "%d minute%s", v[i], v[i] == 1 ? "" : "s"); else snprintf(l, sizeof l, "Never");
            choice_add(l, v[i], idle ? cfg.idle_sleep : cfg.screen_timeout);
        }
        break;
    }
    case SET_PROGRESS:
        sheet_open(SH_CHOICE, "Now Playing clock", "Fewer screen updates save battery");
        choice_add("Every second", PROGRESS_SECOND, cfg.progress_rate);
        choice_add("Every 10 seconds", PROGRESS_10S, cfg.progress_rate);
        choice_add("Once per song", PROGRESS_TRACK, cfg.progress_rate);
        break;
    case SET_MINLEN:
        sheet_open(SH_CHOICE, "Skip short files", "Hides jingles and sound effects");
        choice_add("Off", 0, cfg.min_len);
        choice_add("Under 30 seconds", 30, cfg.min_len);
        choice_add("Under 1 minute", 60, cfg.min_len);
        choice_add("Under 2 minutes", 120, cfg.min_len);
        break;
    case SET_POD_BACK: case SET_POD_FWD: {
        sheet_open(SH_CHOICE, id == SET_POD_BACK ? "Skip back" : "Skip forward", "In podcast episodes");
        static const int v[] = { 5, 10, 15, 30, 45, 60 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[24];
            snprintf(l, sizeof l, "%d seconds", v[i]);
            choice_add(l, v[i], id == SET_POD_BACK ? cfg.pod_skip_back : cfg.pod_skip_fwd);
        }
        break;
    }
    case SET_POD_SPEED: case CH_BOOK_SPEED: {
        int pod = id == SET_POD_SPEED, t = cur_track();
        if (!pod && t < 0) return;
        sheet_open(SH_CHOICE, "Playback speed", pod ? "For every podcast" :
                   marked_book(&lib->tracks[t]) || long_chapters(&lib->tracks[t]) ? "Kept for this book" : "Kept for this file");
        static const int v[] = { 75, 100, 110, 125, 150, 175, 200, 250 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) {
            char l[32];
            fmt_speed(l, sizeof l, v[i]);
            if (v[i] == 100) snprintf(l + strlen(l), sizeof l - strlen(l), "  Normal");
            choice_add(l, v[i], pod ? cfg.pod_speed : S.speed);
        }
        break;
    }
    case SET_PRESET: open_preset_choice(); break;
    case SET_SPOT_RATE:
        sheet_open(SH_CHOICE, "Sound quality", "For Spotify");
        choice_add("96 kbps, least data", 96, cfg.spotify_rate);
        choice_add("160 kbps", 160, cfg.spotify_rate);
        choice_add("320 kbps, best", 320, cfg.spotify_rate);
        break;
    case SET_CACHE_GB: {
        sheet_open(SH_CHOICE, "Keep server songs up to", "The oldest go first");
        static const int v[] = { 1, 2, 5, 10, 20 };
        for (int i = 0; i < (int)ARRAY_LEN(v); i++) { char l[16]; snprintf(l, sizeof l, "%d GB", v[i]); choice_add(l, v[i], cfg.cache_gb); }
        break;
    }
    default:
        if (id >= CH_SORT && id < CH_SORT + NTABS) { open_sort_choice(id - CH_SORT); break; }
        return;
    }
}

static enum Present choice_set(int id, int v)
{
    if (id >= CH_SORT && id < CH_SORT + NTABS) return sort_set(id - CH_SORT, v);
    if (id >= SET_SRV_ON && id < CH_SORT) return srv_choice_set(id, v);
    switch (id) {
    case SET_START_TAB: cfg.start_tab = v; break;
    case SET_LEVEL: cfg.levelling = v; break;
    case SET_CROSSFADE: cfg.crossfade = v; break;
    case SET_THEME: cfg.theme = v; break;
    case SET_TIMEOUT: cfg.screen_timeout = v; break;
    case SET_IDLE_SLEEP: cfg.idle_sleep = v; break;
    case SET_PROGRESS: cfg.progress_rate = v; break;
    case SET_MINLEN: if (cfg.min_len != v) lib_dirty_ = 1; cfg.min_len = v; break;
    case SET_CACHE_GB: cfg.cache_gb = v; break;
    case SET_POD_BACK: cfg.pod_skip_back = v; break;
    case SET_POD_FWD: cfg.pod_skip_fwd = v; break;
    case SET_SPOT_RATE: cfg.spotify_rate = v; break;
    case SET_POD_SPEED: cfg.pod_speed = v; break;
    case SET_PRESET: return preset_pick(v);
    case CH_BOOK_SPEED: { int t = cur_track(); if (t >= 0) set_book_speed(t, v); status_refresh(); return P_UPDATE; }
    }
    if (settings_save()) toast("Couldn't save settings");
    ipcf("SETTINGS");
    if (id == SET_THEME) { apply_display(); return P_FLASH; }
    if (id == SET_POD_SPEED) status_refresh();
    return P_UPDATE;
}

static enum Present settings_act(int v, int dir)
{
    int id = v >> 8, arg = v & 0xff;
    if (id >= SET_SRV_ON) return srv_set(id, arg);
    switch (id) {
    case SET_PAGE: open_settings_page(arg); return P_NAV;
    case SET_TAB: {
        unsigned m = cfg.tabs ^ (1u << arg);
        if (!m) { toast("Keep at least one tab"); return P_UPDATE; }
        cfg.tabs = m;
        if (!(m & (1u << cfg.start_tab)))
            for (int k = 0; k < NTABS; k++) if (m & (1u << tab_order[k])) { cfg.start_tab = tab_order[k]; break; }
        if (!(m & (1u << tab_))) tab_ = cfg.start_tab;
        break;
    }
    case SET_START_TAB: case SET_LEVEL: case SET_CROSSFADE: case SET_THEME: case SET_TIMEOUT: case SET_IDLE_SLEEP: case SET_PROGRESS:
    case SET_MINLEN: case SET_CACHE_GB: case SET_POD_BACK: case SET_POD_FWD: case SET_POD_SPEED: case SET_SPOT_RATE:
    case SET_PRESET:
        if (!dir) { open_choice(id); return P_UPDATE; }
        break;
    case SET_SPOTIFY: cfg.spotify = !cfg.spotify; break;
    case SET_OWN_SOUND: sound_own_toggle(); return P_UPDATE;
    case SET_LOOKUP: cfg.lookup = !cfg.lookup; break;
    case SET_FIND_COVERS: find_all_covers(); return P_UPDATE;
    case SET_SPOT_FORGET:
        if (!confirmed(id, "sign Spotify out on this Kindle")) return P_UPDATE;
        ipcf("SPOTFORGET");
        toast("Signed out");
        return P_UPDATE;
    case SET_POD_AUTODL: cfg.pod_autodl = !cfg.pod_autodl; break;
    case SET_POD_DELETE: cfg.pod_delete_played = !cfg.pod_delete_played; break;
    case SET_CLEAR_PODS:
        if (!confirmed(id, "delete every downloaded episode")) return P_UPDATE;
        pod_clear_downloads();
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_SCROB_PAUSE: case SET_SCROB_LB_OFF: case SET_SCROB_LFM_OFF: {
        if (id == SET_SCROB_PAUSE) {
            ScrobbleCfg sc;
            scrobble_cfg_load(&sc);
            sc.off = !sc.off;
            scrobble_cfg_save(&sc);
        } else {
            if (!confirmed(id, id == SET_SCROB_LB_OFF ? "disconnect ListenBrainz" : "disconnect Last.fm")) return P_UPDATE;
            scrobble_disconnect(id == SET_SCROB_LFM_OFF);
            toast("Disconnected");
        }
        return P_UPDATE;
    }
    case SET_BAL_RESET: cfg.balance = 0; break;
    case SET_START_VIEW: cfg.start_view = cfg.start_view == START_NOW ? START_LIBRARY : START_NOW; break;
    case SET_RESUME: cfg.resume = !cfg.resume; break;
    case SET_UPLOAD_CODE: cfg.upload_code = !cfg.upload_code; break;
    case SET_UPLOAD: open_upload(); return P_NAV;
    case SET_SERVERS: open_servers(); return P_NAV;
    case SET_BASS: cfg.bass = CLAMP(cfg.bass + 2 * dir, -12, 12); break;
    case SET_TREBLE: cfg.treble = CLAMP(cfg.treble + 2 * dir, -12, 12); break;
    case SET_EQ: cfg.eq[arg] = CLAMP(cfg.eq[arg] + 2 * dir, -12, 12); break;
    case SET_BALANCE: cfg.balance = CLAMP(cfg.balance + dir, -10, 10); break;
    case SET_MONO: cfg.mono = !cfg.mono; break;
    case SET_SOUND_RESET:
        cfg.bass = cfg.treble = cfg.balance = cfg.mono = 0;
        for (int i = 0; i < EQ_BANDS; i++) cfg.eq[i] = 0;
        toast("Sound is flat again");
        break;
    case SET_TEXT: cfg.text_large = !cfg.text_large; break;
    case SET_STATUS_BAR: cfg.status_bar = !cfg.status_bar; break;
    case SET_RETAG:
        unlink(LIB_CACHE);
        lib_dirty_ = 1;
        toast("Reading tags again");
        return P_UPDATE;
    case SET_CLEAR_CACHE:
        if (!confirmed(id, "clear the server song cache")) return P_UPDATE;
        rmtree_files(REMOTE_DIR "/cache");
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_CLEAR_ART:
        if (!confirmed(id, "clear album art")) return P_UPDATE;
        rmtree_files(ART_DIR);
        rmtree_files(REMOTE_DIR "/covers"); /* the size above counts both */
        art_flush();
        measure_storage();
        toast("Cleared");
        return P_UPDATE;
    case SET_CLEAR_HISTORY:
        if (!confirmed(id, "clear playback history")) return P_UPDATE;
        unlink(DATA_DIR "/history.tsv");
        unlink(DATA_DIR "/resume.tsv");
        unlink(PLAYS_FILE);
        library_refresh_auto(lib);
        ipcf("SETTINGS");   /* the player rereads its saved places */
        toast("History cleared");
        return P_UPDATE;
    case SET_RESET:
        if (!confirmed(id, "reset every setting")) return P_UPDATE;
        settings_reset();
        apply_display();
        sound_changed();
        toast("Settings reset");
        return P_FLASH;
    default: return -1;
    }
    int sound = id == SET_BAL_RESET || id == SET_BASS || id == SET_TREBLE || id == SET_EQ || id == SET_BALANCE ||
                id == SET_MONO || id == SET_SOUND_RESET;
    if (sound ? sound_changed() : settings_save()) toast("Couldn't save settings");
    if (!sound) ipcf("SETTINGS");
    if (id == SET_THEME || id == SET_TEXT) { apply_display(); return P_FLASH; }
    return P_FAST;
}

/* ===================================================================== */
/* Quick panel: Wi-Fi, Bluetooth, dark mode, sleep timer, settings, light
 * and volume (swipe down from the top)                                    */
/* ===================================================================== */

/* Sleeve holds the touchscreen, so the Kindle's own panel can't open over
 * it. This one copies its layout (round toggles, then brightness, warmth
 * and volume sliders) and
 * does the same jobs through lipc. TOP.id 0 is the panel, 1 the Bluetooth
 * device list, laid out like the Kindle's own dialog. */
typedef struct { char name[96], addr[24]; int connected, paired; } BtDev;
static BtDev bt_[12], btn_[12];
static int nbt_, nbtn_, pn_fl_, pn_amber_ = -1, pn_wifi_, pn_batt_, pn_charging_, pn_bt_;
static char pn_ssid_[96], pn_name_[96];
static double bt_scan_at_, pn_refreshed_;
#define PN_BOTTOM H

static int lipc_int(const char *svc, const char *prop)
{
    char cmd[200], out[64] = "";
    snprintf(cmd, sizeof cmd, "lipc-get-prop %s %s 2>/dev/null", svc, prop);
    if (run_cmd(cmd, out, sizeof out)) return -1;
    return out[0] ? atoi(out) : -1;
}

/* lipc-hash-prop prints "Hash Index: n" then tab-indented key = value lines. */
static int bt_list(const char *prop, BtDev *d, int max)
{
    char cmd[160], *out = xmalloc(16384);
    snprintf(cmd, sizeof cmd, "lipc-hash-prop com.lab126.btfd %s 2>/dev/null", prop);
    out[0] = 0;
    run_cmd_all(cmd, out, 16384);
    int n = -1;
    for (char *l = strtok(out, "\n"); l; l = strtok(NULL, "\n")) {
        while (*l == ' ' || *l == '\t') l++;
        if (!strncmp(l, "Hash Index", 10)) { if (n + 1 < max) { n++; memset(&d[n], 0, sizeof d[n]); } continue; }
        if (n < 0) continue;
        char *q = strchr(l, '"');
        if (!strncmp(l, "bd_name", 7) && q) { snprintf(d[n].name, sizeof d[n].name, "%s", q + 1); d[n].name[strcspn(d[n].name, "\"")] = 0; }
        else if (!strncmp(l, "bd_address", 10) && q) { snprintf(d[n].addr, sizeof d[n].addr, "%s", q + 1); d[n].addr[strcspn(d[n].addr, "\"")] = 0; }
        else if (!strncmp(l, "is_connected", 12)) d[n].connected = strstr(l, "(1)") != NULL;
        else if (!strncmp(l, "is_paired", 9)) d[n].paired = strstr(l, "(1)") != NULL;
    }
    free(out);
    return n + 1;
}

static void wifi_ssid(char *out, size_t cap)
{
    char *buf = xmalloc(4096);
    buf[0] = 0;
    out[0] = 0;
    run_cmd_all("lipc-hash-prop com.lab126.wifid currentEssid 2>/dev/null", buf, 4096);
    char *e = strstr(buf, "essid = \"");
    if (e && strstr(buf, "connected = \"yes\"")) {
        snprintf(out, cap, "%s", e + 9);
        out[strcspn(out, "\"")] = 0;
    }
    free(buf);
}

static void panel_refresh(void)
{
    pn_refreshed_ = now_ms();
#ifndef SLEEVE_HOST
    if (!pn_name_[0]) {
        run_cmd("lipc-get-prop com.lab126.amazonRegistrationService GetDeviceName 2>/dev/null", pn_name_, sizeof pn_name_);
        if (!pn_name_[0]) snprintf(pn_name_, sizeof pn_name_, "Kindle");
    }
    pn_fl_ = lipc_int("com.lab126.powerd", "flIntensity");
    pn_amber_ = lipc_int("com.lab126.powerd", "currentAmberLevel");
    pn_wifi_ = lipc_int("com.lab126.cmd", "wirelessEnable") == 1;
    if (pn_wifi_) wifi_ssid(pn_ssid_, sizeof pn_ssid_); else pn_ssid_[0] = 0;
    pn_batt_ = lipc_int("com.lab126.powerd", "battLevel");
    pn_charging_ = lipc_int("com.lab126.powerd", "isCharging") == 1;
    pn_bt_ = lipc_int("com.lab126.btfd", "BTstate");
    nbt_ = pn_bt_ > 0 ? bt_list("ListPaired", bt_, ARRAY_LEN(bt_)) : 0;
    nbtn_ = 0;
    if (pn_bt_ > 0 && bt_scan_at_ && now_ms() - bt_scan_at_ < 60000) {   /* new devices, for a minute after a scan */
        BtDev all[12];
        int n = bt_list("ListDiscovered", all, ARRAY_LEN(all));
        for (int i = 0; i < n && nbtn_ < (int)ARRAY_LEN(btn_); i++) {
            int known = !all[i].name[0];
            for (int k = 0; k < nbt_; k++) if (!strcmp(bt_[k].addr, all[i].addr)) known = 1;
            if (!known) btn_[nbtn_++] = all[i];
        }
    }
#else
    snprintf(pn_name_, sizeof pn_name_, "My Kindle");
    pn_fl_ = 14; pn_amber_ = 19; pn_wifi_ = 1; pn_batt_ = 18; pn_charging_ = 0; pn_bt_ = 2;
    snprintf(pn_ssid_, sizeof pn_ssid_, "Home Wi-Fi");
    nbt_ = 2;
    bt_[0] = (BtDev){ "Studio Headphones", "AA:00:00:00:00:01", 1, 1 };
    bt_[1] = (BtDev){ "Car speaker", "00:11:22:33:44:55", 0, 1 };
#endif
}

static void open_panel(void)
{
    panel_refresh();
    push(V_PANEL, 0);
}

static const char *bt_connected_name(void)
{
    for (int i = 0; i < nbt_; i++) if (bt_[i].connected) return bt_[i].name[0] ? bt_[i].name : bt_[i].addr;
    return NULL;
}

static void panel_sig(char *out, size_t cap)
{
    time_t now = time(NULL);
    size_t n = (size_t)snprintf(out, cap, "%d|%d|%d|%d|%d|%d|%d|%d|%s|%d|%d|%d|%ld|", TOP.id, pn_fl_, pn_amber_, pn_wifi_,
                                pn_batt_, pn_bt_, nbt_, nbtn_, pn_ssid_, S.vol, S.sleep / 60, cfg.theme, (long)now / 60);
    for (int i = 0; i < nbt_ && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s%d", bt_[i].addr, bt_[i].connected);
    for (int i = 0; i < nbtn_ && n < cap; i++) n += (size_t)snprintf(out + n, cap - n, "%s", btn_[i].addr);
    if (n < cap) snprintf(out + n, cap - n, "%d", bt_scan_at_ && now_ms() - bt_scan_at_ < 20000);
}

static const Style T_PN_NAME = { F_INTER_BOLD, 40, 0, 0 };
static const Style T_PN_LBL  = { F_INTER, 34, 0, 0 };
static const Style T_PN_VAL  = { F_INTER, 26, 0, 1 };

/* A round toggle with its label underneath, like the Kindle's. */
static void pn_toggle(cairo_t *cr, double cx, double cy, int on, void (*icon)(cairo_t *, Icon), const char *label, int act)
{
    gray(cr, 0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, 50, 0, 2 * M_PI);
    if (on) cairo_fill(cr);
    else { cairo_set_line_width(cr, 4); cairo_stroke(cr); }
    gray(cr, on ? 0xff : 0);
    icon(cr, (Icon){ cx, cy, 56 });
    gray(cr, 0);
    text_wrap(cr, &T_PN_LBL, cx, cy + 104, 330, 46, 2, CENTER, label);
    hit(cx - 200, cy - 64, 400, 190, act, 0, 1);
}

/* Label, value over the knob, thick track up to the knob, - and + at the ends. */
static void pn_slider(cairo_t *cr, double y, IconFn ic, const char *label, int v, int max, int act)
{
    double x0 = 144, x1 = W - 142, ty = y + 118;
    gray(cr, 0);
    ic(cr, (Icon){ 84, y - 11, 46 });
    text(cr, &T_PN_LBL, 124, y, LEFT, 0, label);
    double kx = x0 + (x1 - x0) * CLAMP(v, 0, max) / max;
    char num[16];
    snprintf(num, sizeof num, "%d", v);
    text(cr, &T_PN_VAL, kx, ty - 52, CENTER, 0, num);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, 12);
    cairo_move_to(cr, x0, ty); cairo_line_to(cr, kx, ty); cairo_stroke(cr);
    cairo_set_line_width(cr, 3);
    cairo_move_to(cr, kx, ty); cairo_line_to(cr, x1, ty); cairo_stroke(cr);
    gray(cr, 0xff);
    cairo_arc(cr, kx, ty, 34, 0, 2 * M_PI); cairo_fill_preserve(cr);
    gray(cr, 0);
    cairo_set_line_width(cr, 3); cairo_stroke(cr);
    cairo_set_line_width(cr, 3.5);
    cairo_move_to(cr, 64, ty); cairo_line_to(cr, 100, ty);
    cairo_move_to(cr, W - 100, ty); cairo_line_to(cr, W - 64, ty);
    cairo_move_to(cr, W - 82, ty - 18); cairo_line_to(cr, W - 82, ty + 18);
    cairo_stroke(cr);
    hit(x0 - 20, ty - 60, x1 - x0 + 40, 120, act, -1, 0);   /* tap along the track */
    hit(20, ty - 60, 120, 120, act, -2, 1);                   /* minus */
    hit(W - 140, ty - 60, 120, 120, act, -3, 1);              /* plus */
}

static void draw_battery(cairo_t *cr, double xr, double y, int pct, int charging)
{
    char b[32];
    snprintf(b, sizeof b, "%d%%", pct);
    double w = 56, h = 28, x = xr - w - 6;
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    cairo_rectangle(cr, x, y - h, w, h); cairo_stroke(cr);
    cairo_rectangle(cr, x + w, y - h * 0.68, 6, h * 0.36); cairo_fill(cr);
    cairo_rectangle(cr, x + 5, y - h + 5, (w - 10) * CLAMP(pct, 0, 100) / 100.0, h - 10); cairo_fill(cr);
    text(cr, &T_PN_LBL, x - 16, y, RIGHT, 0, charging ? "\xe2\x9a\xa1" : "");
    text(cr, &T_PN_LBL, x - (charging ? 50 : 16), y, RIGHT, 0, b);
}

static void draw_bt_devices(cairo_t *cr)
{
    gray(cr, 0);
    ic_arrow_left(cr, (Icon){ 56, 156, 48 });
    hit(0, 96, 130, 120, A_PN_BACK, 0, 1);
    text(cr, &T_PN_NAME, 136, 170, LEFT, W - 300, "Bluetooth Devices");
    ic_close(cr, (Icon){ W - 58, 156, 48 });
    hit(W - 130, 96, 130, 120, A_PN_CLOSE, 0, 1);
    gray(cr, 0x88);
    cairo_rectangle(cr, 0, 212, W, 2); cairo_fill(cr);
    gray(cr, 0);
    double y = 284;
    if (pn_bt_ <= 0) {
        text(cr, &T_PN_LBL, 54, y, LEFT, W - 108, "Bluetooth is off.");
        y += 60;
    } else {
        text(cr, &T_PN_LBL, 54, y, LEFT, W - 108, "Paired and nearby devices");
        y += 30;
        for (int i = 0; i < nbt_ + nbtn_ && y < H - 360; i++) {
            BtDev *d = i < nbt_ ? &bt_[i] : &btn_[i - nbt_];
            int fresh = i >= nbt_;
            gray(cr, 0);
            cairo_set_line_width(cr, 2.5);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 84, y + 66, 21, 0, 2 * M_PI); cairo_stroke(cr);
            ic_bluetooth(cr, (Icon){ 84, y + 66, 30 });
            const char *nm = d->name[0] ? d->name : d->addr;
            const char *sub = fresh ? "New \xc2\xb7 tap to pair" : d->connected ? "Connected \xc2\xb7 tap to disconnect" : "Tap to connect";
            text(cr, &T_PN_LBL, 136, y + 62, LEFT, W - 300, nm);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, 136, y + 102, LEFT, W - 300, sub);
            gray(cr, 0);
            if (d->connected) ic_check(cr, (Icon){ W - 88, y + 66, 48 });
            hit(0, y, W, 132, fresh ? A_PN_PAIR : A_PN_BT, fresh ? i - nbt_ : i, 1);
            gray(cr, 0xcc);
            cairo_rectangle(cr, 36, y + 132, W - 72, 2); cairo_fill(cr);
            y += 134;
        }
        int scanning = bt_scan_at_ && now_ms() - bt_scan_at_ < 20000;
        gray(cr, scanning ? 0x88 : 0);
        ic_search(cr, (Icon){ 84, y + 60, 46 });
        text(cr, &T_PN_LBL, 136, y + 72, LEFT, W - 202, scanning ? "Searching\xe2\x80\xa6 put your device in pairing mode" : "Rescan");
        if (!scanning) hit(0, y, W, 120, A_PN_SCAN, 0, 1);
        y += 120;
    }
    gray(cr, 0xcc);
    cairo_rectangle(cr, 36, y, W - 72, 2); cairo_fill(cr);
    gray(cr, 0);
    ic_power(cr, (Icon){ 84, y + 60, 46 });
    text(cr, &T_PN_LBL, 136, y + 72, LEFT, W - 202, pn_bt_ > 0 ? "Turn off Bluetooth" : "Turn on Bluetooth");
    hit(0, y, W, 120, A_PN_BT_POWER, 0, 1);
}

static void draw_view(cairo_t *cr);

static void draw_panel(cairo_t *cr)
{
    if (TOP.id == 1) { draw_bt_devices(cr); return; }
    /* the screen underneath stays, the panel slides over its top */
    depth_--;
    draw_view(cr);
    depth_++;
    nhits = 0;
    hit(0, 0, W, H, A_PN_CLOSE, 0, 0);   /* a tap below the panel closes it */
    gray(cr, 0xff);
    cairo_rectangle(cr, 0, 0, W, PN_BOTTOM); cairo_fill(cr);
    hit(0, 0, W, PN_BOTTOM, 0, 0, 0);    /* taps on the panel's blank parts do nothing */
    gray(cr, 0);
    text(cr, &T_PN_NAME, 36, 72, LEFT, W - 300, pn_name_);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char t1[32], t2[32], line[80];
    strftime(t1, sizeof t1, "%I:%M %p", &tm);
    strftime(t2, sizeof t2, "%b %d, %Y", &tm);
    snprintf(line, sizeof line, "%s \xe2\x97\x8f %s", t1, t2);
    text(cr, &T_PN_LBL, 36, 128, LEFT, 0, line);
    if (pn_batt_ >= 0) draw_battery(cr, W - 36, 62, pn_batt_, pn_charging_);

    const char *btn = bt_connected_name();
    pn_toggle(cr, W / 6.0, 262, pn_wifi_, ic_wifi, pn_wifi_ ? (pn_ssid_[0] ? pn_ssid_ : "On") : "Off", A_PN_WIFI);
    pn_toggle(cr, W / 2.0, 262, pn_bt_ > 0, ic_bluetooth, btn ? btn : pn_bt_ > 0 ? "On" : "Off", A_PN_BT_OPEN);
    pn_toggle(cr, W * 5 / 6.0, 262, cfg.theme == THEME_DARK, ic_contrast, "Dark Mode", A_PN_DARK);
    char sl[32];
    if (S.sleep > 0) snprintf(sl, sizeof sl, "%d min left", (S.sleep + 59) / 60);
    else if (S.sleep == -1) snprintf(sl, sizeof sl, "End of track");
    else if (S.sleep == -2) snprintf(sl, sizeof sl, "End of queue");
    else snprintf(sl, sizeof sl, "Sleep timer");
    pn_toggle(cr, W / 3.0, 486, S.sleep != 0, ic_moon, sl, A_PN_SLEEP);
    pn_toggle(cr, W * 2 / 3.0, 486, 0, ic_gear, "Sleeve Settings", A_PN_SETTINGS);

    gray(cr, 0x88);
    cairo_rectangle(cr, 0, 692, W, 2); cairo_fill(cr);
    pn_slider(cr, 760, ic_sun, "Brightness", MAX(0, pn_fl_), 24, A_PN_FL);
    if (pn_amber_ >= 0) pn_slider(cr, 1000, ic_flame, "Warmth", pn_amber_, 24, A_PN_AMBER);
    pn_slider(cr, 1240, ic_volume, "Volume", (S.vol + 5) / 10, 10, A_PN_VOL);
    if (btn) { gray(cr, 0x55); text(cr, &T_PN_LBL, W - 66, 1240, RIGHT, 600, btn); }

    gray(cr, 0);
    ic_chevron_wide_up(cr, (Icon){ W / 2.0, H - 120, 110 });
    hit(W / 2.0 - 160, H - 200, 320, 200, A_PN_CLOSE, 0, 1);
}

static enum Present panel_act(Hit *h, int x)
{
    char cmd[200];
    switch (h->act) {
    case A_PN_FL: case A_PN_AMBER: case A_PN_VOL: {
        int max = h->act == A_PN_VOL ? 10 : 24;
        int cur = h->act == A_PN_FL ? pn_fl_ : h->act == A_PN_AMBER ? pn_amber_ : (S.vol + 5) / 10;
        int v = h->arg == -2 ? cur - 1 : h->arg == -3 ? cur + 1
                                       : (int)floor((x - 144) * (double)max / (W - 142 - 144) + 0.5);
        v = CLAMP(v, 0, max);
        if (h->act == A_PN_VOL) { ipcf("VOL %d", v * 10); S.vol = v * 10; return P_FAST; }
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.powerd %s %d 2>/dev/null",
                 h->act == A_PN_FL ? "flIntensity" : "currentAmberLevel", v);
        run_cmd(cmd, NULL, 0);
        if (h->act == A_PN_FL) pn_fl_ = v; else pn_amber_ = v;
        return P_FAST;
    }
    case A_PN_WIFI:
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.cmd wirelessEnable %d 2>/dev/null", !pn_wifi_);
        run_cmd(cmd, NULL, 0);
        pn_wifi_ = !pn_wifi_;
        if (!pn_wifi_) pn_ssid_[0] = 0;
        return P_UPDATE;
    case A_PN_BT_OPEN:   /* like the Kindle: turns Bluetooth on if needed, then lists devices */
        if (pn_bt_ <= 0) {
            run_cmd("lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
            pn_bt_ = 1;
        }
        push(V_PANEL, 1);
        return P_NAV;
    case A_PN_BT_POWER:
        run_cmd(pn_bt_ > 0 ? "lipc-set-prop -s com.lab126.btfd BTenable 0 2>/dev/null"
                           : "lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
        pn_bt_ = pn_bt_ > 0 ? 0 : 1;
        if (!pn_bt_) nbt_ = nbtn_ = 0;
        return P_UPDATE;
    case A_PN_BT: {
        BtDev *d = &bt_[h->arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd %s '%s' 2>/dev/null", d->connected ? "Disconnect" : "Connect", d->addr);
        run_cmd(cmd, NULL, 0);
        toast(d->connected ? "Disconnecting %s" : "Connecting to %s", d->name[0] ? d->name : d->addr);
        return P_UPDATE;
    }
    case A_PN_SCAN:
        run_cmd("lipc-set-prop com.lab126.btfd triggerBTscan 1 2>/dev/null", NULL, 0);
        bt_scan_at_ = now_ms();
        return P_UPDATE;
    case A_PN_PAIR: {
        BtDev *d = &btn_[h->arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd Bond '%s' 2>/dev/null", d->addr);
        run_cmd(cmd, NULL, 0);
        toast("Pairing with %s", d->name[0] ? d->name : d->addr);
        return P_UPDATE;
    }
    case A_PN_DARK:
        cfg.theme = cfg.theme == THEME_DARK ? THEME_LIGHT : THEME_DARK;
        settings_save();
        apply_display();
        return P_FLASH;
    case A_PN_SLEEP:
        while (TOP.v == V_PANEL) depth_--;
        open_sleep_sheet();
        return P_NAV;
    case A_PN_SETTINGS:
        while (TOP.v == V_PANEL) depth_--;
        push(V_SETTINGS, PG_ROOT);
        return P_NAV;
    case A_PN_BACK:
        depth_--;
        return P_NAV;
    case A_PN_CLOSE:
        while (TOP.v == V_PANEL) depth_--;
        return P_NAV;
    }
    return -1;
}


/* Bluetooth from Now Playing: a dialog over the player, not the whole panel. */
static void build_bt_sheet(void)
{
    const char *cn = bt_connected_name();
    char sub[200];
    if (pn_bt_ <= 0) snprintf(sub, sizeof sub, "Bluetooth is off");
    else if (cn) snprintf(sub, sizeof sub, "Playing through %s", cn);
    else if (nbt_ + nbtn_ == 0) snprintf(sub, sizeof sub, "Not connected \xc2\xb7 tap Look for new devices to pair");
    else snprintf(sub, sizeof sub, "Not connected \xc2\xb7 tap a device to connect");
    sheet_open(SH_BT, "Bluetooth", sub);
    if (pn_bt_ > 0) {
        for (int i = 0; i < nbt_ && sheet_.n < 8; i++) {
            char l[140];
            snprintf(l, sizeof l, "%s%s", bt_[i].name[0] ? bt_[i].name : bt_[i].addr, bt_[i].connected ? " \xc2\xb7 disconnect" : "");
            sheet_item(l, SA_BT_DEV, i, bt_[i].connected);
        }
        for (int i = 0; i < nbtn_ && sheet_.n < 9; i++) {
            char l[140];
            snprintf(l, sizeof l, "Pair with %s", btn_[i].name[0] ? btn_[i].name : btn_[i].addr);
            sheet_item(l, SA_BT_NEW, i, 0);
        }
        int scanning = bt_scan_at_ && now_ms() - bt_scan_at_ < 20000;
        sheet_item(scanning ? "Looking for devices\xe2\x80\xa6 put yours in pairing mode" : "Look for new devices", SA_BT_SCAN, 0, 0);
    }
    sheet_item(pn_bt_ > 0 ? "Turn off Bluetooth" : "Turn on Bluetooth", SA_BT_POWER, 0, 0);
}

static void open_bt_sheet(void)
{
    sheet_close();
    panel_refresh();
    build_bt_sheet();
}

/* Keeps the dialog current while it's open; 1 if it changed. */
static int bt_sheet_tick(void)
{
    if (sheet_.kind != SH_BT || now_ms() - pn_refreshed_ < 2500) return 0;
    char before[1200] = "", after[1200] = "";
    for (int i = 0; i < sheet_.n; i++) { strncat(before, sheet_.items[i].label, 90); strncat(before, sheet_.sub, 0); }
    strncat(before, sheet_.sub, 200);
    panel_refresh();
    build_bt_sheet();
    for (int i = 0; i < sheet_.n; i++) strncat(after, sheet_.items[i].label, 90);
    strncat(after, sheet_.sub, 200);
    return strcmp(before, after) != 0;
}

static enum Present bt_sheet_act(int act, int arg)
{
    char cmd[200];
    switch (act) {
    case SA_BT_DEV: {
        BtDev *d = &bt_[arg];
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd %s '%s' 2>/dev/null", d->connected ? "Disconnect" : "Connect", d->addr);
        run_cmd(cmd, NULL, 0);
        toast(d->connected ? "Disconnecting %s" : "Connecting to %s", d->name[0] ? d->name : d->addr);
        break;
    }
    case SA_BT_NEW:
        snprintf(cmd, sizeof cmd, "lipc-set-prop -s com.lab126.btfd Bond '%s' 2>/dev/null", btn_[arg].addr);
        run_cmd(cmd, NULL, 0);
        toast("Pairing with %s", btn_[arg].name[0] ? btn_[arg].name : btn_[arg].addr);
        break;
    case SA_BT_SCAN:
        run_cmd("lipc-set-prop com.lab126.btfd triggerBTscan 1 2>/dev/null", NULL, 0);
        bt_scan_at_ = now_ms();
        break;
    case SA_BT_POWER:
        run_cmd(pn_bt_ > 0 ? "lipc-set-prop -s com.lab126.btfd BTenable 0 2>/dev/null"
                           : "lipc-set-prop -s com.lab126.btfd BTenable 1 2>/dev/null", NULL, 0);
        pn_bt_ = pn_bt_ > 0 ? 0 : 1;
        if (!pn_bt_) nbt_ = nbtn_ = 0;
        break;
    }
    pn_refreshed_ = 0;   /* look again at the next tick */
    build_bt_sheet();
    return P_UPDATE;
}

/* ===================================================================== */
/* File info                                                               */
/* ===================================================================== */

static int is_found_cover(const Album *al);
static int has_found_lyrics(const char *path);
static void draw_info(cairo_t *cr)
{
    Track *t = &lib->tracks[TOP.id];
    draw_back(cr, "Back");
    gray(cr, 0);
    text(cr, &T_TITLE_SM, PADX, 220, LEFT, CW, track_title(t));
    gray(cr, 0x55);
    text(cr, &T_SUB, PADX, 282, LEFT, CW, track_artist(t));

    char file[800];
    int remote = t->ralbum != NULL, here = 1;
    if (remote) here = remote_cached(t->path, file, sizeof file);
    else snprintf(file, sizeof file, "%s", t->path);
    TagInfo ti = { 0 };
    struct stat st = { 0 };
    if (here) { tags_read(file, &ti); stat(file, &st); }

    struct { const char *k; char v[400]; } rows[20];
    int n = 0;
#define ROW(key, ...) do { rows[n].k = key; snprintf(rows[n].v, sizeof rows[n].v, __VA_ARGS__); n++; } while (0)
    ROW("Album", "%s", lib->albums[t->alb].title);
    if (t->albumartist[0]) ROW("Album artist", "%s", t->albumartist);
    if (t->year) ROW("Year", "%d", t->year);
    if (t->track) { if (t->disc > 1) ROW("Track", "%d, disc %d", t->track, t->disc); else ROW("Track", "%d", t->track); }
    char d[32];
    fmt_duration(d, sizeof d, t->dur);
    ROW("Length", "%s", d);
    if (here) {
        const char *ext = strrchr(file, '.');
        char fmt[16] = "";
        for (int i = 0; ext && ext[i + 1] && i < 15; i++) fmt[i] = (char)toupper((unsigned char)ext[i + 1]);
        char sz[32];
        fmt_size(sz, sizeof sz, st.st_size);
        if (t->dur > 0) ROW("Format", "%s \xc2\xb7 %s \xc2\xb7 about %d kbps", fmt, sz, (int)(st.st_size * 8 / t->dur / 1000));
        else ROW("Format", "%s \xc2\xb7 %s", fmt, sz);
        ROW("Cover", "%s", ti.has_art ? "In the file" : is_found_cover(&lib->albums[t->alb]) ? "Looked up" : lib->albums[t->alb].art_path ? "From a folder or the server cache" : "None");
        if (ti.has_rg & 1) ROW("ReplayGain", "Track %+.1f dB%s", ti.rg_track, (ti.has_rg & 2) ? "" : "");
        if (ti.has_rg & 2) ROW("ReplayGain album", "%+.1f dB", ti.rg_album);
        char *ly = tags_lyrics(file);
        char lrc[820];
        snprintf(lrc, sizeof lrc, "%s", file);
        char *dot = strrchr(lrc, '.');
        if (dot) strcpy(dot, ".lrc");
        struct stat ls;
        ROW("Lyrics", "%s", !stat(lrc, &ls) ? ".lrc file" : ly ? "In the file" : has_found_lyrics(t->path) ? "Looked up" : "None");
        free(ly);
    }
    if (remote) {
        char key[12], id[100];
        Server sv;
        remote_parse_path(t->path, key, id, sizeof id);
        ROW("Server", "%s", remote_server_for(key, &sv) ? "Removed" : sv.name);
        ROW("On this Kindle", "%s", here ? "In the cache" : "Not yet; it downloads when played");
    } else ROW("File", "%s", t->path + (strncmp(t->path, MUSIC_DIR "/", strlen(MUSIC_DIR) + 1) ? 0 : strlen(MUSIC_DIR) + 1));
#undef ROW
    double y = 340;
    for (int i = 0; i < n && y < PAGER_Y; i++) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 36, LEFT, CW, rows[i].k);
        gray(cr, 0);
        int l = text_wrap(cr, &T_ROW, PADX, y + 84, CW, 46, 3, LEFT, rows[i].v);
        y += 84 + (l - 1) * 46 + 32;
    }
    draw_mini(cr);
}

/* ===================================================================== */
/* Media servers                                                           */
/* ===================================================================== */

static Server srv_[MAX_SERVERS];
static int nsrv_, srv_songs_[MAX_SERVERS];
static time_t srv_synced_[MAX_SERVERS];
static int add_type_ = SRV_JELLYFIN, add_field_, add_sent_;
/* Sleeve Helper: 0 pick one found on the Wi-Fi, 1 type an address, 2 type the code,
 * 3 run it on this Kindle, 4 sign in from a phone, 5 say yes in a browser */
static char hlp_url_[256], hlp_name_[96], hlp_code_[8];
static int dl_seen_, sync_seen_;

static time_t srv_saved_;       /* servers.conf as last read */

static time_t servers_saved(void)
{
    struct stat st;
    return stat(DATA_DIR "/servers.conf", &st) ? 0 : st.st_mtime;
}

static void servers_reload(void)
{
    srv_saved_ = servers_saved();
    nsrv_ = servers_load(srv_, MAX_SERVERS);
    for (int i = 0; i < nsrv_; i++) {
        char key[12], file[400], *buf;
        size_t len;
        remote_server_key(&srv_[i], key);
        snprintf(file, sizeof file, "%s/%s.tsv", REMOTE_DIR, key);
        srv_songs_[i] = 0;
        srv_synced_[i] = 0;
        struct stat st;
        if (!stat(file, &st)) srv_synced_[i] = st.st_mtime;
        if (!read_file(file, &buf, &len)) {
            for (size_t k = 0; k < len; k++) srv_songs_[i] += buf[k] == '\n';
            free(buf);
        }
    }
}

/* Catalogues older than half a day refresh in the background. */
static void servers_autosync(void)
{
    servers_reload();
    if (!nsrv_ || !net_up() || remote_init()) return;
    for (int i = 0; i < nsrv_; i++) {
        /* a helper's catalogue is cheap to fetch and changes when you like a song: every hour */
        int helper = srv_[i].type == SRV_HELPER, hours = srv_[i].every ? srv_[i].every : helper ? 1 : 12;
        if (srv_[i].off || hours < 0 || time(NULL) - srv_synced_[i] <= hours * 3600) continue;
        if (helper) sync_quiet(&srv_[i]); else sync_start(&srv_[i]);
    }
}

static void open_servers(void)
{
    servers_reload();
    push(V_SERVERS, 0);
    if (remote_init()) toast("Can't use servers: libcurl is missing");
}

static void open_add_server(void)
{
    kb_show_pw_ = 0;
    memset(add_text_, 0, sizeof add_text_);
    add_field_ = 0;
    add_sent_ = 0;
    add_last_ = 2;
    edit_key_[0] = 0;
    hlp_step_ = 0;
    kb_shift = 0;
    kb_sym = 0;
    if (add_type_ == SRV_HELPER) add_type_ = SRV_JELLYFIN;   /* the helper has its own row; this one picks a server */
    browse_cancel();
    push(V_SRV_ADD, 0);
}

static int edit_moving_;        /* only a helper's address is being changed */

static int srv_index(const char *key)
{
    char k[12];
    for (int i = 0; key[0] && i < nsrv_; i++) {
        remote_server_key(&srv_[i], k);
        if (!strcmp(k, key)) return i;
    }
    return -1;
}

/* Every album in a server's catalogue goes into the download queue. */
static int keep_all_offline(const Server *sv)
{
    char key[12], file[400], *buf;
    remote_server_key(sv, key);
    snprintf(file, sizeof file, "%s/%s.tsv", REMOTE_DIR, key);
    if (read_file(file, &buf, NULL)) return 0;
    int n = 0;
    char last[100] = "";
    char *save, *line = strtok_r(buf, "\n", &save);
    for (; line; line = strtok_r(NULL, "\n", &save)) {
        char *f[8];
        int k = 0;
        for (char *p = line; k < 8; ) { f[k++] = p; char *t = strchr(p, '\t'); if (!t) break; *t = 0; p = t + 1; }
        if (k < 8 || !f[1][0] || !strcmp(f[1], last)) continue;
        snprintf(last, sizeof last, "%s", f[1]);
        RAlbum al = { 0 };
        snprintf(al.id, sizeof al.id, "%s", f[1]);
        snprintf(al.cover, sizeof al.cover, "%s", f[2]);
        snprintf(al.title, sizeof al.title, "%s", f[5]);
        snprintf(al.artist, sizeof al.artist, "%s", f[6][0] ? f[6] : f[4]);
        al.year = atoi(f[7]);
        if (remote_album_state(sv, &al) == 2 || download_queued(sv, &al)) continue;
        download_album(sv, &al);
        n++;
    }
    free(buf);
    return n;
}

static void ago(char *out, size_t cap, time_t t)
{
    long d = (long)(time(NULL) - t);
    if (d < 90) snprintf(out, cap, "just now");
    else if (d < 3600) snprintf(out, cap, "%ld min ago", d / 60);
    else if (d < 86400) snprintf(out, cap, "%ld h ago", d / 3600);
    else snprintf(out, cap, "%ld days ago", d / 86400);
}

static double draw_small_pill(cairo_t *cr, double xr, double y, const char *label, int filled, int act, int arg)
{
    double w = text_w(&T_BTN, label) + 56;
    gray(cr, 0);
    pill(cr, xr - w, y, w, 76, filled);
    gray(cr, filled ? 0xff : 0);
    text(cr, &T_BTN, xr - w / 2, y + 49, CENTER, 0, label);
    hit(xr - w, y, w, 76, act, arg, 1);
    return xr - w - 16;
}

#define SRV_ROW 150
/* What kind of server a row is, at a glance: simplified line-art marks for
 * the media services, a laptop for a Sleeve Helper on a computer, an
 * e-reader for the helper on this Kindle. */
static void srv_badge(cairo_t *cr, double x, double y, double sz, const Server *sv)
{
    gray(cr, 0);
    cairo_set_line_width(cr, 3);
    if (sv->type == SRV_HELPER && local_helper_is(sv)) {          /* an e-reader */
        rrect(cr, x + sz * 0.24, y + sz * 0.06, sz * 0.52, sz * 0.88, sz * 0.07);
        cairo_stroke(cr);
        cairo_rectangle(cr, x + sz * 0.32, y + sz * 0.16, sz * 0.36, sz * 0.56);
        cairo_fill(cr);
        return;
    }
    if (sv->type == SRV_HELPER) {                                  /* a laptop */
        rrect(cr, x + sz * 0.14, y + sz * 0.2, sz * 0.72, sz * 0.46, sz * 0.05);
        cairo_stroke(cr);
        cairo_move_to(cr, x + sz * 0.04, y + sz * 0.78);
        cairo_line_to(cr, x + sz * 0.96, y + sz * 0.78);
        cairo_set_line_width(cr, 5);
        cairo_stroke(cr);
        return;
    }
    /* the services' own marks, simplified to line art */
    double cx = x + sz / 2, cy = y + sz / 2;
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    if (sv->type == SRV_JELLYFIN) {             /* a triangle inside a triangle */
        cairo_move_to(cr, cx, y + sz * 0.1);
        cairo_line_to(cr, x + sz * 0.92, y + sz * 0.84);
        cairo_line_to(cr, x + sz * 0.08, y + sz * 0.84);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, y + sz * 0.4);
        cairo_line_to(cr, x + sz * 0.66, y + sz * 0.68);
        cairo_line_to(cr, x + sz * 0.34, y + sz * 0.68);
        cairo_close_path(cr);
        cairo_stroke(cr);
    } else if (sv->type == SRV_EMBY) {          /* a hexagon around a play mark */
        for (int k = 0; k < 6; k++) {
            double a = M_PI / 6 + k * M_PI / 3;
            double px = cx + cos(a) * sz * 0.44, py = cy + sin(a) * sz * 0.44;
            if (k) cairo_line_to(cr, px, py); else cairo_move_to(cr, px, py);
        }
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - sz * 0.1, cy - sz * 0.16);
        cairo_line_to(cr, cx + sz * 0.17, cy);
        cairo_line_to(cr, cx - sz * 0.1, cy + sz * 0.16);
        cairo_close_path(cr);
        cairo_fill(cr);
    } else if (sv->type == SRV_PLEX) {          /* the chevron */
        cairo_move_to(cr, x + sz * 0.3, y + sz * 0.12);
        cairo_line_to(cr, x + sz * 0.52, y + sz * 0.12);
        cairo_line_to(cr, x + sz * 0.78, cy);
        cairo_line_to(cr, x + sz * 0.52, y + sz * 0.88);
        cairo_line_to(cr, x + sz * 0.3, y + sz * 0.88);
        cairo_line_to(cr, x + sz * 0.56, cy);
        cairo_close_path(cr);
        cairo_stroke(cr);
    } else {                                    /* Navidrome / Subsonic: a record */
        cairo_arc(cr, cx, cy, sz * 0.43, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1.5);
        cairo_arc(cr, cx, cy, sz * 0.31, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy, sz * 0.12, 0, 2 * M_PI);
        cairo_fill(cr);
    }
}

/* What a server is doing, in a line. */
static void srv_status(int i, char *sub, size_t cap, HelperStatus *hs)
{
    Server *sv = &srv_[i];
    char when[40];
    SyncStatus ss;
    sync_status(&ss);
    memset(hs, 0, sizeof *hs);
    if (sv->type == SRV_HELPER) helper_status(sv, hs);
    if (ss.running && !strcmp(ss.name, sv->name) && ss.phase == 2) {
        snprintf(sub, cap, "%s", ss.note[0] ? ss.note : "Syncing\xe2\x80\xa6");
    } else if (ss.running && !strcmp(ss.name, sv->name)) {
        if (ss.phase == 0) snprintf(sub, cap, "Reading the catalogue\xe2\x80\xa6 %d songs", ss.done);
        else snprintf(sub, cap, "Getting covers\xe2\x80\xa6 %d of %d", ss.done, ss.total);
    } else if (ss.err[0] && wifi_ok_ && !strcmp(ss.name, sv->name)) {
        snprintf(sub, cap, "Couldn't sync: %s", ss.err);
    } else if (sv->type == SRV_HELPER && hs->ok && hs->syncing) {
        snprintf(sub, cap, "%s\xe2\x80\xa6", hs->sync_text[0] ? hs->sync_text : "Syncing");
    } else if (sv->type == SRV_HELPER && hs->ok && hs->active) {
        snprintf(sub, cap, "Downloading %.60s%s", hs->current,
                 hs->waiting ? (snprintf(when, sizeof when, " \xc2\xb7 %d waiting", hs->waiting), when) : "");
    } else if (sv->type == SRV_HELPER && !hs->ok && hs->err[0] && !hs->offline && !local_helper_is(sv)) {
        snprintf(sub, cap, "%s", hs->err);
    } else if (srv_synced_[i]) {
        ago(when, sizeof when, srv_synced_[i]);
        if (sv->type == SRV_HELPER && hs->ok && hs->songs > hs->ready)
            snprintf(sub, cap, "%d songs, %d ready \xc2\xb7 synced %s", srv_songs_[i], hs->ready, when);
        else snprintf(sub, cap, "%d songs \xc2\xb7 synced %s", srv_songs_[i], when);
    } else snprintf(sub, cap, "Not synced yet");
    if (sv->off) snprintf(sub, cap, "Off");
}

static void draw_servers(cairo_t *cr)
{
    draw_back(cr, "Settings");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Media servers");
    double y = 290;
    if (!wifi_ok_) {
        int on = net_wanted();
        text(cr, &T_ROW, PADX, y + 50, LEFT, CW - 300, on ? "Connecting to Wi-Fi\xe2\x80\xa6" : "Wi-Fi is off");
        if (!on) draw_small_pill(cr, W - PADX, y, "Turn on", 1, A_SRV_WIFI, 0);
        y += 110;
        row_divider(cr, y);
    }
    for (int i = 0; i < nsrv_; i++) {
        Server *sv = &srv_[i];
        char sub[300];
        HelperStatus hs;
        srv_status(i, sub, sizeof sub, &hs);
        srv_badge(cr, PADX, y + 34, 64, sv);
        double nx = PADX + 88, nw = CW - 88 - 400;   /* room for the switch, Sync and more */
        gray(cr, sv->off ? 0x88 : 0);
        text(cr, &T_ROW_B, nx, y + 58, LEFT, nw, sv->name);
        gray(cr, sv->off ? 0x88 : 0x55);
        text(cr, &T_ROW_SUB, nx, y + 100, LEFT, nw, sub);
        hit(PADX, y, 88 + nw, SRV_ROW, A_SRV_MORE, i, 1);
        if (sv->type == SRV_HELPER && hs.ok && hs.err[0] && !sv->off) {
            gray(cr, 0);
            text(cr, &T_ROW_SUB, nx, y + 140, LEFT, nw, hs.err);
            y += 40;
        }
        cairo_set_line_width(cr, 2.5);
        double rh = SRV_ROW;
        double sx = W - PADX - 90 - 300;   /* the on/off switch, left of Sync */
        draw_switch(cr, sx, y + 79, !sv->off);
        hit(sx - 20, y, 140, rh, A_SRV_ONOFF, i, 1);
        if (!sv->off) draw_small_pill(cr, W - PADX - 90, y + (SRV_ROW - 76) / 2.0, "Sync", 0, A_SRV_SYNC, i);
        gray(cr, 0);
        ic_chevron_right(cr, (Icon){ W - PADX - 22, y + SRV_ROW / 2.0, 44 });
        hit(W - PADX - 90, y, 100, SRV_ROW, A_SRV_MORE, i, 1);
        row_divider(cr, y + SRV_ROW);
        y += SRV_ROW;
    }
    if (nsrv_ < MAX_SERVERS) {
        gray(cr, 0);
        ic_plus(cr, (Icon){ PADX + 24, y + 56, 48 });
        text(cr, &T_ROW, PADX + 72, y + 68, LEFT, CW - 72, "Add a server");
        hit(PADX, y, CW, 112, A_SRV_ADD, 0, 1);
        row_divider(cr, y + 112);
        y += 112;
        /* the helper is its own thing, not one more kind of server */
        gray(cr, 0);
        ic_computer(cr, (Icon){ PADX + 24, y + 66, 48 });
        text(cr, &T_ROW, PADX + 72, y + 60, LEFT, CW - 72, "Sleeve Helper");
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + 72, y + 102, LEFT, CW - 72, "YouTube Music, Spotify and others");
        hit(PADX, y, CW, 132, A_HLP_OPEN, 0, 1);
        row_divider(cr, y + 132);
        y += 132;
    }

    /* downloads */
    DownloadStatus d;
    download_status(&d);
    y = MAX(y + 60, PAGER_Y - 200);
    if (d.queued) {
        char line[300];
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "DOWNLOADING");
        gray(cr, 0);
        text(cr, &T_ROW_B, PADX, y + 56, LEFT, CW, d.album);
        double frac = d.ntracks ? (MAX(0, d.track - 1) + (d.total > 0 ? (double)d.bytes / d.total : 0)) / d.ntracks : 0;
        gray(cr, 0xdd); cairo_rectangle(cr, PADX, y + 80, CW, 8); cairo_fill(cr);
        gray(cr, 0); cairo_rectangle(cr, PADX, y + 80, CW * CLAMP(frac, 0, 1), 8); cairo_fill(cr);
        if (d.note[0]) snprintf(line, sizeof line, "%s", d.note);
        else snprintf(line, sizeof line, "Song %d of %d%s", MAX(1, d.track), d.ntracks,
                 d.queued > 1 ? (snprintf(line + 200, 90, " \xc2\xb7 %d more album%s waiting", d.queued - 1, d.queued == 2 ? "" : "s"), line + 200) : "");
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX, y + 130, LEFT, CW, line);
    } else if (d.failed) {
        char line[300];
        snprintf(line, sizeof line, "%d failed: %s", d.failed, d.err);
        gray(cr, 0);
        text_wrap(cr, &T_ROW_SUB, PADX, y + 40, CW, 40, 2, LEFT, line);
    }
    draw_mini(cr);
}

static const char *const type_short[SRV_NTYPES] = { "Jellyfin", "Emby", "Plex", "Navidrome", "Sleeve Helper" };

#define HLP_ROW 132
/* A QR code in the middle of the page. Returns where the page goes on. */
static double draw_qr(cairo_t *cr, double y, const char *text)
{
    unsigned char m[QR_MAX * QR_MAX];
    int n = qr_make(text, m);
    if (!n) return y;
    int q = 560 / n, x0 = (W - q * n) / 2;   /* whole pixels, or a phone struggles */
    cairo_set_source_rgb(cr, 1, 1, 1);   /* not gray(): phones want dark on light in the dark theme too */
    cairo_rectangle(cr, x0 - 4 * q, (int)y, q * (n + 8), q * (n + 8));
    cairo_fill(cr);
    cairo_set_source_rgb(cr, 0, 0, 0);
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
            if (m[j * n + i]) cairo_rectangle(cr, x0 + i * q, (int)y + (4 + j) * q, q, q);
    cairo_fill(cr);
    return (int)y + q * (n + 8) + 16;
}

static void draw_helper_add(cairo_t *cr, int busy, int kind, int ok, const char *err)
{
    draw_back(cr, "Servers");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Sleeve Helper");
    double y = 300;
    if (hlp_step_ == 0) {
        y += 20;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "ON YOUR WI-FI");
        y += 20;
        Browse *b;
        browse_lock(&b);
        int nf = b->nfound;
        HelperFound f[MAX_FOUND];
        memcpy(f, b->found, sizeof f);
        browse_unlock();
        int looking = busy && kind == RQ_DISCOVER;
        for (int i = 0; i < nf && !looking; i++) {
            gray(cr, 0);
            row_glyph(cr, ic_computer, y, HLP_ROW);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 58, LEFT, CW - ROW_IN - 80, f[i].name);
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 100, LEFT, CW - ROW_IN - 80, strstr(f[i].url, "://") + 3);
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + HLP_ROW / 2.0, 44 });
            hit(PADX, y, CW, HLP_ROW, A_HLP_PICK, i, 1);
            row_divider(cr, y + HLP_ROW);
            y += HLP_ROW;
        }
        if (looking || !nf) {
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW, PADX, y + 70, CW, 46, 2, LEFT,
                      looking ? "Looking\xe2\x80\xa6" : wifi_ok_ ? "None found. Start Sleeve Helper on your computer." : "Wi-Fi is off");
            y += 140;
            row_divider(cr, y);
        }
        if (!looking) {
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Look again");
            hit(PADX, y, CW, 112, A_HLP_SCAN, 0, 1);
            row_divider(cr, y + 112);
            y += 112;
        }
        gray(cr, 0);
        row_glyph(cr, ic_globe, y, 112);
        text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Enter address");
        hit(PADX, y, CW, 112, A_HLP_TYPE, 0, 1);
        row_divider(cr, y + 112);
        y += 112 + 70;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "NO COMPUTER");
        y += 20;
        gray(cr, 0);
        if (local_helper_installed()) {
            row_glyph(cr, ic_play_circle, y, 112);
            text(cr, &T_ROW_B, PADX + ROW_IN, y + 58, LEFT, CW - ROW_IN - 80, "Run it on this Kindle");
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW_SUB, PADX + ROW_IN, y + 100, CW - ROW_IN - 80, 38, 3, LEFT,
                      "65 MB. Slower, and uses more battery.");
            gray(cr, 0x88);
            ic_chevron_right(cr, (Icon){ W - PADX - 22, y + 66, 44 });
            hit(PADX, y, CW, 132, A_HLP_LOCAL, 0, 1);
            row_divider(cr, y + 132);
        } else {
            gray(cr, 0x55);
            text_wrap(cr, &T_ROW_SUB, PADX, y + 50, CW, 38, 3, LEFT,
                      "It can run on the Kindle too. Install Sleeve-Helper-for-Kindle.zip (65 MB).");
        }
        return;
    }
    if (hlp_step_ == 4) {   /* signing in from a phone or computer on the same Wi-Fi */
        PhoneShare ps;
        local_helper_share_status(&ps);
        gray(cr, 0x33);
        const char *msg = ps.busy ? "Starting\xe2\x80\xa6"
                        : ps.ok ? "Open this on your phone:"
                        : "That didn't work.";
        int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 3, LEFT, msg);
        y += l * 50 + 40;
        if (ps.ok) {
            y = draw_qr(cr, y, ps.url);
            gray(cr, 0);
            l = text_wrap(cr, &T_SUB, PADX, y + 40, CW, 60, 3, LEFT, ps.url);
            y += l * 60 + 60;
            gray(cr, 0x55);
            text_wrap(cr, &T_META, PADX, y, CW, 40, 2, LEFT, "Same Wi-Fi only. Keep this screen open.");
        } else if (!ps.busy) {
            if (ps.err[0]) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 3, LEFT, ps.err); y += 140; }
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_PHONE, 0, 1);
            row_divider(cr, y + 112);
        }
        return;
    }
    if (hlp_step_ == 3) {   /* on this Kindle: starting it, then pairing on its own */
        int starting = busy && kind == RQ_PAIR;
        gray(cr, 0x33);
        int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 4, LEFT,
                          starting ? "Starting\xe2\x80\xa6 The first time takes a minute." : "It didn't start.");
        y += l * 50 + 40;
        if (!starting && err[0]) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 3, LEFT, err); y += 140; }
        if (!starting) {
            gray(cr, 0);
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_LOCAL, 0, 1);
            row_divider(cr, y + 112);
        }
        (void)ok;
        return;
    }
    if (hlp_step_ == 1) {
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y + 50, LEFT, CW, "ADDRESS");
        gray(cr, 0);
        kb_field(cr, &T_SUB, PADX, y + 110, CW, 1, 0, "music.example.com");
        hit(PADX, y + 50, CW, 90, A_KB_CARET, 0, 0);
        cairo_rectangle(cr, PADX, y + 130, CW, 4); cairo_fill(cr);
        int finding = busy && kind == RQ_FIND;
        const char *next = finding ? "Connecting\xe2\x80\xa6" : "Next";
        double bw = text_w(&T_BTN, next) + 80, by = y + 170;
        int can = add_text_[0][0] && !finding;
        if (!busy && !ok && err[0] && kind == RQ_FIND) text_wrap(cr, &T_META, PADX, by + 40, CW - bw - 40, 40, 2, LEFT, err);
        gray(cr, can || finding ? 0 : 0xaa);
        pill(cr, W - PADX - bw, by, bw, 96, 1);
        gray(cr, 0xff);
        text(cr, &T_BTN, W - PADX - bw / 2, by + 59, CENTER, 0, next);
        if (can) hit(W - PADX - bw, by, bw, 96, A_HLP_NEXT, 0, 1);
        gray(cr, 0);
        draw_keys(cr);
        return;
    }
    if (hlp_step_ == 5) {   /* a helper on the internet: its owner says yes in a browser */
        Browse *b;
        browse_lock(&b);
        LinkCode c = b->link;
        browse_unlock();
        if (!busy) {
            gray(cr, 0);
            text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 2, LEFT, err[0] ? err : "That didn't work.");
            y += 140;
            row_glyph(cr, ic_refresh, y, 112);
            text(cr, &T_ROW, PADX + ROW_IN, y + 70, LEFT, CW - ROW_IN, "Try again");
            hit(PADX, y, CW, 112, A_HLP_NEXT, 0, 1);
            row_divider(cr, y + 112);
            return;
        }
        static const Style T_LINK = { F_DISPLAY, 120, 0.06, 1 };
        gray(cr, 0x33);
        text(cr, &T_BODY, PADX, y + 20, LEFT, CW, "Scan this with your phone.");
        y = draw_qr(cr, y + 60, c.open);
        char line[260];
        snprintf(line, sizeof line, "Or open %s and type:", !strncmp(c.page, "https://", 8) ? c.page + 8 : c.page);
        gray(cr, 0x33);
        int n = text_wrap(cr, &T_BODY, PADX, y + 40, CW, 50, 2, LEFT, line);
        gray(cr, 0);
        text(cr, &T_LINK, PADX - 4, y + 40 + n * 50 + 100, LEFT, CW, c.code);
        return;
    }
    /* the code */
    gray(cr, 0x33);
    char line[300];
    snprintf(line, sizeof line, "Type the code shown on %s.", hlp_name_[0] ? hlp_name_ : "your computer");
    int l = text_wrap(cr, &T_BODY, PADX, y + 20, CW, 50, 4, LEFT, line);
    y += l * 50 + 40;
    static const Style T_CODE = { F_DISPLAY, 150, 0.1, 1 };
    char shown[32];
    for (int i = 0; i < 6; i++) { shown[i * 2] = hlp_code_[i] ? hlp_code_[i] : '_'; shown[i * 2 + 1] = ' '; }
    shown[11] = 0;
    gray(cr, 0);
    text(cr, &T_CODE, W / 2.0, y + 150, CENTER, 0, shown);
    y += 200;
    int pairing = busy && kind == RQ_PAIR;
    gray(cr, 0x55);
    if (pairing) text(cr, &T_ROW, W / 2.0, y + 20, CENTER, 0, "Connecting\xe2\x80\xa6");
    else if (!ok && err[0] && kind == RQ_PAIR) { gray(cr, 0); text_wrap(cr, &T_META, PADX, y, CW, 40, 2, LEFT, err); }
    /* a number pad: big keys suit fingers and e-ink */
    double kw = CW / 3.0, kh = 120, ky = H - 40 - 4 * (kh + 12);
    static const char *keys[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "", "0", "delete" };
    for (int k = 0; k < 12; k++) {
        if (!keys[k][0]) continue;
        double x = PADX + (k % 3) * kw, yy = ky + (k / 3) * (kh + 12);
        gray(cr, 0);
        cairo_set_line_width(cr, 2);
        rrect(cr, x + 6, yy, kw - 12, kh, 16);
        cairo_stroke(cr);
        text(cr, k == 11 ? &T_BTN : &T_SUB, x + kw / 2, yy + kh / 2 + 16, CENTER, 0, keys[k]);
        if (!pairing) hit(x, yy - 6, kw, kh + 12, A_HLP_DIGIT, k == 11 ? -1 : keys[k][0] - '0', 1);
    }
}

static void draw_srv_add(cairo_t *cr)
{
    Browse *b;
    browse_lock(&b);
    int busy = b->busy, kind = b->kind, ok = b->ok;
    char err[200], pin[16];
    snprintf(err, sizeof err, "%s", b->err);
    snprintf(pin, sizeof pin, "%s", b->pin);
    browse_unlock();

    if (add_type_ == SRV_HELPER) { draw_helper_add(cr, busy, kind, ok, err); return; }
    int editing_srv = edit_key_[0] != 0;
    draw_back(cr, editing_srv ? "Server" : "Servers");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, !editing_srv ? "Add a server" : add_last_ ? "Address and account" : "Address");
    double x = PADX;
    for (int t = 0; t < SRV_HELPER && !editing_srv; t++) {
        double w = text_w(&T_BTN, type_short[t]) + 64;
        gray(cr, 0);
        pill(cr, x, 290, w, 84, t == add_type_);
        gray(cr, t == add_type_ ? 0xff : 0);
        text(cr, &T_BTN, x + w / 2, 290 + 53, CENTER, 0, type_short[t]);
        hit(x, 290, w, 84, A_SRV_TYPE, t, 1);
        x += w + 16;
    }
    if (add_type_ == SRV_SUBSONIC && !editing_srv) {
        gray(cr, 0x55);
        text(cr, &T_META, PADX, 420, LEFT, CW, "And other Subsonic servers");
    }

    if (add_type_ == SRV_PLEX && add_last_) {
        static const Style T_CODE = { F_DISPLAY, 200, 0.12, 1 }, T_ADDR = { F_INTER_BOLD, 84, -0.02, 1 };
        double y = 470;
        if (busy && kind == RQ_PLEX_WAIT && pin[0]) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "ON A PHONE OR COMPUTER, GO TO");
            gray(cr, 0);
            text(cr, &T_ADDR, PADX, y + 112, LEFT, CW, "plex.tv/link");
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y + 210, LEFT, CW, "AND TYPE THIS CODE");
            char sp[16];
            snprintf(sp, sizeof sp, "%c %c %c %c", pin[0], pin[1] ? pin[1] : ' ', pin[2] ? pin[2] : ' ', pin[3] ? pin[3] : ' ');
            gray(cr, 0);
            text(cr, &T_CODE, PADX - 6, y + 420, LEFT, CW, sp);
            gray(cr, 0x55);
            text(cr, &T_ROW, PADX, y + 540, LEFT, CW, "Waiting for Plex\xe2\x80\xa6");
            return;
        }
        gray(cr, 0);
        int l = text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT,
                          "Get a code, then type it at plex.tv/link.");
        y += l * 52 + 30;
        const char *label = busy ? "Asking Plex\xe2\x80\xa6" : "Get a code";
        double bw = text_w(&T_BTN, label) + 80;
        gray(cr, busy ? 0xaa : 0);
        pill(cr, PADX, y, bw, 96, 1);
        gray(cr, 0xff);
        text(cr, &T_BTN, PADX + bw / 2, y + 59, CENTER, 0, label);
        if (!busy) hit(PADX, y, bw, 96, A_SRV_PLEX, 0, 1);
        if (!busy && !ok && err[0] && (kind == RQ_PLEX_PIN || kind == RQ_PLEX_WAIT)) {
            gray(cr, 0);
            text_wrap(cr, &T_META, PADX, y + 160, CW, 44, 2, LEFT, err);
        }
        return;
    }

    static const char *labels[3] = { "ADDRESS", "USERNAME", "PASSWORD" };
    const char *hint = add_type_ == SRV_SUBSONIC ? "192.168.1.20:4533" : "192.168.1.20:8096";
    int top = editing_srv ? 300 : 450;
    for (int f = 0; f <= add_last_; f++) {
        double fy = top + f * 124;
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, fy + 26, LEFT, CW, labels[f]);
        char shown[600];
        int editing = f == add_field_, dots = f == 2 && !kb_show_pw_;
        double fw = f == 2 ? CW - 140 : CW;
        if (dots) {   /* dots, not the password */
            size_t n = 0;
            for (const char *p = add_text_[2]; *p && n + 4 < sizeof shown; p++)
                if (((unsigned char)*p & 0xc0) != 0x80) { memcpy(shown + n, "\xe2\x80\xa2", 3); n += 3; }
            shown[n] = 0;
        } else snprintf(shown, sizeof shown, "%s", add_text_[f]);
        gray(cr, 0);
        if (editing) kb_field(cr, &T_SUB, PADX, fy + 84, fw, 1, dots, f == 0 ? hint : f == 2 && editing_srv ? "Unchanged" : "");
        else if (shown[0]) text(cr, &T_SUB, PADX, fy + 84, LEFT, fw, shown);
        else if (f == 0 || (f == 2 && editing_srv)) { gray(cr, 0xaa); text(cr, &T_SUB, PADX, fy + 84, LEFT, fw, f ? "Unchanged" : hint); }
        gray(cr, f == add_field_ ? 0 : 0xaa);
        cairo_rectangle(cr, PADX, fy + 104, CW, f == add_field_ ? 4 : 2);
        cairo_fill(cr);
        hit(PADX, fy, CW, 116, A_SRV_FIELD, f, 0);
        if (f == 2) {
            gray(cr, 0);
            text(cr, &T_BTN, W - PADX, fy + 80, RIGHT, 0, kb_show_pw_ ? "Hide" : "Show");
            hit(W - PADX - 130, fy + 20, 150, 90, A_SRV_SHOW, 0, 0);
        }
    }
    int signing = busy && (kind == RQ_LOGIN || kind == RQ_CHECK);
    const char *label = signing ? (editing_srv ? "Checking\xe2\x80\xa6" : "Signing in\xe2\x80\xa6") : editing_srv ? "Save" : "Sign in";
    double bw = text_w(&T_BTN, label) + 80, by = top + (add_last_ + 1) * 124 + 16;
    int can = add_text_[0][0] && (!add_last_ || add_text_[1][0]) && !busy;
    gray(cr, can || signing ? 0 : 0xaa);
    pill(cr, W - PADX - bw, by, bw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - bw / 2, by + 59, CENTER, 0, label);
    if (can) hit(W - PADX - bw, by, bw, 96, A_SRV_SIGNIN, 0, 1);
    if (!busy && !ok && err[0] && (kind == RQ_LOGIN || kind == RQ_CHECK)) {
        gray(cr, 0);
        text_wrap(cr, &T_META, PADX, by + 40, CW - bw - 40, 40, 2, LEFT, err);
    }
    gray(cr, 0);
    draw_keys(cr);
}

#include "ui_server.c"

/* Sign-ins finishing, catalogues landing, downloads completing. */
static int srv_poll(void)
{
    int redraw = 0;
    DownloadStatus d;
    download_status(&d);
    if (d.finished != dl_seen_) { dl_seen_ = d.finished; lib_dirty_ = 1; }
    SyncStatus ss;
    sync_status(&ss);
    if (ss.finished != sync_seen_) {
        sync_seen_ = ss.finished;
        if (!ss.err[0]) lib_dirty_ = 1;
        servers_reload();
        redraw = 1;
    }
    if (srv_saved_ != servers_saved()) { servers_reload(); redraw |= TOP.v == V_SERVERS || on_server_page(); }   /* the player found one's new address */
    redraw |= srv_page_poll();
    if (TOP.v != V_SRV_ADD || !add_sent_) return redraw;
    Browse *b;
    browse_lock(&b);
    if (edit_moving_ && hlp_step_ == 1 && (b->kind == RQ_LINK || (b->kind == RQ_FIND && b->ok && !b->busy))) {
        int i = srv_index(edit_key_);
        HelperFound at = b->at;
        if (i >= 0 && at.id[0] && !strcmp(at.id, srv_[i].uid)) {   /* the same helper elsewhere: its sign-in still holds */
            browse_unlock();
            browse_cancel();
            add_sent_ = 0;
            snprintf(srv_[i].key, sizeof srv_[i].key, "%s", edit_key_);
            snprintf(srv_[i].url, sizeof srv_[i].url, "%s", at.url);
            if (at.away[0]) snprintf(srv_[i].away, sizeof srv_[i].away, "%s", at.away);
            toast(servers_save(srv_, nsrv_) ? "Couldn't save that" : "Saved");
            sync_quiet(&srv_[i]);
            pop();
            servers_reload();
            return 1;
        }
    }
    if (b->kind == RQ_LINK && hlp_step_ == 1) { hlp_step_ = 5; redraw = 1; }
    if (!b->busy && !b->ok && (b->kind == RQ_FIND || b->kind == RQ_LINK)) { add_sent_ = 0; redraw = 1; }
    if (!b->busy && b->ok && b->kind == RQ_FIND) {   /* one at home: it shows a code on the computer */
        snprintf(hlp_url_, sizeof hlp_url_, "%s", b->at.url);
        snprintf(hlp_name_, sizeof hlp_name_, "%s", b->at.name);
        hlp_step_ = 2;
        hlp_code_[0] = 0;
        add_sent_ = 0;
        redraw = 1;
        remote_helper_hello(hlp_url_);
    }
    int done = !b->busy && b->ok && (b->kind == RQ_LOGIN || b->kind == RQ_CHECK || b->kind == RQ_PLEX_WAIT || b->kind == RQ_PLEX_PIN || b->kind == RQ_PAIR || b->kind == RQ_LINK);
    if (!b->busy && !b->ok && b->kind == RQ_PAIR) { hlp_code_[0] = 0; add_sent_ = 0; redraw = 1; }   /* wrong code: type again */
    Server sv = b->srv;
    browse_unlock();
    if (!done) return redraw;
    add_sent_ = 0;
    servers_reload();
    int at = -1, was = srv_index(edit_key_);
    if (was >= 0 && ((sv.type == SRV_HELPER && sv.uid[0] && srv_[was].uid[0] && strcmp(sv.uid, srv_[was].uid)) ||
                     (sv.type == SRV_PLEX && sv.salt[0] && srv_[was].salt[0] && strcmp(sv.salt, srv_[was].salt))))
        was = -1;   /* signed in to another one: that is a new server, the old one stays as it is */
    for (int i = 0; i < nsrv_; i++)
        if ((!strcmp(srv_[i].url, sv.url) && !strcmp(srv_[i].user, sv.user)) ||
            (sv.type == SRV_HELPER && srv_[i].type == SRV_HELPER && sv.uid[0] && !strcmp(srv_[i].uid, sv.uid))) at = i;
    if (was >= 0 && at >= 0 && at != was) { toast("%s already has that address", srv_[at].name); return 1; }
    if (was >= 0) at = was;
    char key[12];
    if (at >= 0) {   /* a known one: its songs on the Kindle and its choices stay */
        const Server *o = &srv_[at];
        remote_server_key(o, key);
        snprintf(sv.key, sizeof sv.key, "%s", key);
        snprintf(sv.name, sizeof sv.name, "%s", o->name);
        snprintf(sv.dir, sizeof sv.dir, "%s", o->dir);
        sv.off = o->off; sv.rate = o->rate; sv.every = o->every;
        if (sv.type == SRV_PLEX) snprintf(sv.uid, sizeof sv.uid, "%s", o->uid);   /* the chosen library */
        if (sv.type == SRV_PLEX || !strcmp(sv.user, o->user)) {
            snprintf(sv.lib, sizeof sv.lib, "%s", o->lib);
            snprintf(sv.libname, sizeof sv.libname, "%s", o->libname);
        }
        if (!sv.away[0]) snprintf(sv.away, sizeof sv.away, "%s", o->away);
    } else if (remote_server_key(&sv, key), srv_index(key) >= 0)   /* taken by one that has moved since */
        snprintf(sv.key, sizeof sv.key, "%08x", (unsigned)(strtoul(key, NULL, 16) ^ (unsigned long)time(NULL)));
    if (at < 0 && nsrv_ >= MAX_SERVERS) { toast("Remove a server first"); return 1; }
    if (at < 0) at = nsrv_++;
    srv_[at] = sv;
    if (servers_save(srv_, nsrv_)) toast("Couldn't save the server");
    else if (edit_key_[0]) toast("Saved");
    else toast(sv.type == SRV_HELPER ? "Connected to %s" : "Signed in to %s", sv.name);
    if (!sv.off) sync_start(&sv);
    pop();
    servers_reload();
    return 1;
}

static enum Present srv_act(Hit *h, int x)
{
    switch (h->act) {
    case A_SRV_SYNC: sync_start(&srv_[h->arg]); return P_UPDATE;
    case A_SRV_ONOFF: return srv_onoff(h->arg);
    case A_SRV_MORE: open_server(h->arg); return P_NAV;
    case A_SRV_ADD: open_add_server(); return P_NAV;
    case A_SRV_TYPE: add_type_ = h->arg; browse_cancel(); return P_UPDATE;
    case A_SRV_FIELD:
        kb_alt_[0] = 0;
        if (add_field_ == h->arg) { kb_caret_to(x); return P_FAST; }
        add_field_ = h->arg; kb_shift = 0; kb_sym = 0;
        return P_UPDATE;
    case A_SRV_SHOW: kb_show_pw_ = !kb_show_pw_; return P_UPDATE;
    case A_SRV_SIGNIN: {
        Server sv = { .type = add_type_ };
        int i = srv_index(edit_key_), same = 0;
        if (i >= 0) {
            sv = srv_[i];
            same = !add_last_ || (!add_text_[2][0] && !strcmp(sv.user, add_text_[1]));   /* the sign-in it has will do */
        }
        snprintf(sv.url, sizeof sv.url, "%s", add_text_[0]);
        if (add_last_) snprintf(sv.user, sizeof sv.user, "%s", add_text_[1]);
        if (same) browse_check(&sv); else browse_login(&sv, add_text_[2]);
        add_sent_ = 1;
        return P_UPDATE;
    }
    case A_SRV_PLEX: browse_plex(); add_sent_ = 1; return P_UPDATE;
    case A_HLP_OPEN:
        open_add_server();
        add_type_ = SRV_HELPER;
        hlp_step_ = 0;
        hlp_code_[0] = 0;
        browse_discover();
        return P_NAV;
    case A_SRV_WIFI: net_turn_on(); return P_UPDATE;
    case A_HLP_SCAN: browse_discover(); return P_UPDATE;
    case A_HLP_PHONE:
        if (!(TOP.v == V_SRV_ADD && add_type_ == SRV_HELPER && hlp_step_ == 4)) {
            open_add_server();
            add_type_ = SRV_HELPER;
            hlp_step_ = 4;
        }
        local_helper_share(1);
        return P_NAV;
    case A_HLP_LOCAL: browse_cancel(); hlp_step_ = 3; browse_pair("local", ""); add_sent_ = 1; return P_NAV;
    case A_HLP_TYPE: hlp_step_ = 1; add_field_ = 0; kb_shift = 0; kb_sym = 0; return P_NAV;
    case A_HLP_NEXT:
        hlp_step_ = 1;
        browse_find(add_text_[0]);
        add_sent_ = 1;
        return P_UPDATE;
    case A_HLP_PICK: {
        Browse *b;
        browse_lock(&b);
        if (h->arg < b->nfound) {
            snprintf(hlp_url_, sizeof hlp_url_, "%s", b->found[h->arg].url);
            snprintf(hlp_name_, sizeof hlp_name_, "%s", b->found[h->arg].name);
        }
        browse_unlock();
        browse_cancel();
        hlp_step_ = 2;
        hlp_code_[0] = 0;
        remote_helper_hello(hlp_url_);
        return P_NAV;
    }
    case A_HLP_DIGIT: {
        size_t n = strlen(hlp_code_);
        if (h->arg < 0) { if (n) hlp_code_[n - 1] = 0; return P_FAST; }
        if (n < 6) { hlp_code_[n] = (char)('0' + h->arg); hlp_code_[n + 1] = 0; }
        if (strlen(hlp_code_) == 6) { browse_pair(hlp_url_, hlp_code_); add_sent_ = 1; return P_UPDATE; }
        return P_FAST;
    }
    }
    return -1;
}

/* Keep offline: an album that is only on a server goes into the music folder. */
static enum Present keep_offline(int album)
{
    Album *al = &lib->albums[album];
    const Track *t = NULL;
    for (int k = 0; k < al->ntracks && !t; k++) if (lib->tracks[al->tracks[k]].ralbum) t = &lib->tracks[al->tracks[k]];
    char key[12], id[100];
    Server sv;
    if (!t || remote_parse_path(t->path, key, id, sizeof id) || remote_server_for(key, &sv)) {
        toast("That server isn't set up any more");
        return P_UPDATE;
    }
    RAlbum ra = { 0 };
    snprintf(ra.id, sizeof ra.id, "%s", t->ralbum);
    snprintf(ra.title, sizeof ra.title, "%s", al->title);
    snprintf(ra.artist, sizeof ra.artist, "%s", al->artist);
    ra.year = al->year;
    if (download_queued(&sv, &ra)) toast("Already downloading");
    else { download_album(&sv, &ra); toast("Downloading %s", al->title); }
    return P_UPDATE;
}

/* ===================================================================== */
/* Upload over Wi-Fi                                                       */
/* ===================================================================== */

static int upload_failed_;
static void open_upload(void)
{
    upload_failed_ = upload_start(cfg.upload_port, cfg.upload_code) != 0;
    upload_dirty_ = 0;
    push(V_UPLOAD, 0);
}

static void draw_upload(cairo_t *cr)
{
    UploadStatus u;
    upload_status(&u);
    if (u.changed) upload_dirty_ = 1;
    draw_back(cr, depth_ > 1 && stack_[depth_ - 2].v == V_SETTINGS ? "Settings" : "Library");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Upload over Wi-Fi");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 290, LEFT, CW, "Keep this screen open.");

    double y = 400;
    if (upload_failed_ || !u.running) {
        gray(cr, 0);
        text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT, "Couldn't start. Try again in a moment.");
    } else if (!u.ip[0]) {
        gray(cr, 0);
        text_wrap(cr, &T_BODY, PADX, y, CW, 52, 4, LEFT, "Wi-Fi is off. Turn it on, then open this again.");
    } else {
        static const Style T_ADDR = { F_INTER_BOLD, 84, -0.02, 1 }, T_CODE = { F_DISPLAY, 200, 0.12, 1 };
        gray(cr, 0x55);
        text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "1  ON A PHONE OR COMPUTER ON THIS WI-FI, TYPE ALL OF");
        char addr[96];
        snprintf(addr, sizeof addr, "%s:%d", u.ip, u.port);
        /* "http://" in full: phone browsers try https first for a bare
         * address, and this little server only speaks http */
        static const Style T_ADDR_SM = { F_INTER_BOLD, 66, -0.02, 1 };
        const Style *as = text_w(&T_ADDR, "http://") + text_w(&T_ADDR, addr) > CW ? &T_ADDR_SM : &T_ADDR;
        gray(cr, 0x88);
        double sw = text(cr, as, PADX, y + 112, LEFT, 0, "http://");
        gray(cr, 0);
        text(cr, as, PADX + sw, y + 112, LEFT, CW - sw, addr);
        y += 210;
        if (u.code[0]) {
            gray(cr, 0x55);
            text(cr, &T_OVERLINE, PADX, y, LEFT, CW, "2  THEN TYPE THIS CODE");
            char sp[16];
            snprintf(sp, sizeof sp, "%c %c %c %c", u.code[0], u.code[1], u.code[2], u.code[3]);
            gray(cr, 0);
            text(cr, &T_CODE, PADX - 6, y + 210, LEFT, CW, sp);
            y += 280;
        } else {
            gray(cr, 0x55);
            text_wrap(cr, &T_META, PADX, y, CW, 44, 2, LEFT, "Anyone on this Wi-Fi can upload while this is open.");
            y += 120;
        }
        /* what is happening */
        y += 20;
        cairo_rectangle(cr, PADX, y, CW, 2); gray(cr, 0xdd); cairo_fill(cr);
        y += 80;
        char line[400];
        if (u.bad_codes >= 10) {
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW, "Too many wrong codes");
            gray(cr, 0x55);
            text(cr, &T_ROW_SUB, PADX, y + 44, LEFT, CW, "Blocked. Close this screen and open it again.");
        } else if (u.current[0] && u.cur_total > 0) {
            int pct = (int)(u.cur_done * 100 / u.cur_total);
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW - 120, u.current);
            text(cr, &T_TIME, W - PADX, y, RIGHT, 0, (snprintf(line, sizeof line, "%d%%", pct / 5 * 5), line));
            gray(cr, 0xdd); cairo_rectangle(cr, PADX, y + 30, CW, 8); cairo_fill(cr);
            gray(cr, 0); cairo_rectangle(cr, PADX, y + 30, CW * (pct / 5 * 5) / 100.0, 8); cairo_fill(cr);
            if (u.files_done) {
                snprintf(line, sizeof line, "%d file%s added so far", u.files_done, u.files_done == 1 ? "" : "s");
                gray(cr, 0x55);
                text(cr, &T_ROW_SUB, PADX, y + 88, LEFT, CW, line);
            }
        } else if (u.files_done) {
            snprintf(line, sizeof line, "%d file%s added", u.files_done, u.files_done == 1 ? "" : "s");
            gray(cr, 0);
            text(cr, &T_ROW_B, PADX, y, LEFT, CW, line);
            gray(cr, 0x55);
            snprintf(line, sizeof line, "Last: %s", u.last);
            text(cr, &T_ROW_SUB, PADX, y + 44, LEFT, CW, line);
        } else {
            gray(cr, 0x55);
            text(cr, &T_ROW, PADX, y, LEFT, CW, u.clients ? "Waiting for files\xe2\x80\xa6" : "Waiting for a browser\xe2\x80\xa6");
        }
    }
    double dw = 80 + text_w(&T_BTN, "Done");
    gray(cr, 0);
    pill(cr, W - PADX - dw, H - 180, dw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - dw / 2, H - 180 + 59, CENTER, 0, "Done");
    hit(W - PADX - dw, H - 180, dw, 96, A_BACK, 0, 1);
}

/* ===================================================================== */
/* Search                                                                  */
/* ===================================================================== */

static int artist_of_album(int a);
enum { SR_ARTIST, SR_ALBUM, SR_SONG, SR_NET };
typedef struct { int type, idx, score; } SResult;
/* Internet search, through a Sleeve Helper: asked for with a tap, not per key */
static int net_have_ = -1;              /* a helper is set up; -1 not looked yet */
static char net_q_[80];                 /* the words the results below are for */
static int *net_tracks_, nnet_;         /* what it found, as library tracks */
static int net_seen_gen_;               /* online_status gen already handled */
static int net_radio_wanted_;           /* a radio asked for: play it when it comes */
static int srch_kb = 1;                 /* keyboard showing */
static SResult *sres_;
static int nsres_;
static int *srch_songs_, nsrch_songs_;  /* the song results, in order, to play from */
static char **fold_track_, **fold_album_, **fold_artist_;   /* folded names, built on first search */
static int fold_gen_ = -1;

static char *fold_dup(const char *s)
{
    char b[1024];
    str_fold(s, b, sizeof b);
    return xstrdup(b);
}

static void fold_build(void)
{
    if (fold_gen_ == lib_gen_ && fold_track_) return;   /* a reloaded lib may reuse the old address */
    if (fold_track_) {
        for (int i = 0; fold_track_[i]; i++) free(fold_track_[i]);
        for (int i = 0; fold_album_[i]; i++) free(fold_album_[i]);
        for (int i = 0; fold_artist_[i]; i++) free(fold_artist_[i]);
        free(fold_track_); free(fold_album_); free(fold_artist_);
    }
    fold_track_ = xcalloc(lib->ntracks + 1, sizeof(char *));
    for (int i = 0; i < lib->ntracks; i++) fold_track_[i] = fold_dup(track_title(&lib->tracks[i]));
    fold_album_ = xcalloc(lib->nalbums + 1, sizeof(char *));
    for (int i = 0; i < lib->nalbums; i++) fold_album_[i] = fold_dup(lib->albums[i].title);
    fold_artist_ = xcalloc(lib->nartists + 1, sizeof(char *));
    for (int i = 0; i < lib->nartists; i++) fold_artist_[i] = fold_dup(lib->artists[i].name);
    fold_gen_ = lib_gen_;
}

/* How well one query word fits a name: 3 at the very start, 2 at the start
 * of a word, 1 anywhere, 0 not at all. */
static int word_score(const char *hay, const char *w, size_t wl)
{
    int best = 0;
    for (const char *p = hay; (p = strstr(p, w)) != NULL; p++) {
        (void)wl;
        int sc = p == hay ? 3 : !isalnum((unsigned char)p[-1]) ? 2 : 1;
        if (sc > best) best = sc;
        if (best == 3) break;
    }
    return best;
}

/* Every word must match one of the names; the score adds up how well. */
static int match(const char *q, const char *a, const char *b, const char *c)
{
    char w[80];
    int total = 0;
    const char *p = q;
    while (*p) {
        while (*p == ' ') p++;
        size_t n = 0;
        while (p[n] && p[n] != ' ' && n + 1 < sizeof w) { w[n] = p[n]; n++; }
        if (!n) break;
        w[n] = 0;
        p += n;
        int sa = word_score(a, w, n) * 2;   /* the item's own name counts double */
        int sb = b ? word_score(b, w, n) : 0, sc = c ? word_score(c, w, n) : 0;
        int s = sa > sb ? sa : sb;
        if (sc > s) s = sc;
        if (!s) return 0;
        total += s;
    }
    return total;
}

static int sres_cmp(const void *x, const void *y)
{
    const SResult *a = x, *b = y;
    if (a->score != b->score) return b->score - a->score;
    return a->idx - b->idx;
}

static void search_net_append(void)
{
    if (net_have_ < 0) net_have_ = !online_helper(NULL);
    if (!net_have_ || !srch_text[0]) return;
    int same = !strcmp(net_q_, srch_text);
    int extra = (same ? nnet_ : 0) + 1;
    sres_ = xrealloc(sres_, sizeof *sres_ * (nsres_ + extra + 1));
    srch_songs_ = xrealloc(srch_songs_, sizeof(int) * (nsrch_songs_ + extra + 1));
    for (int i = 0; same && i < nnet_; i++) {
        int dup = 0;
        for (int k = 0; k < nsrch_songs_ && !dup; k++) dup = srch_songs_[k] == net_tracks_[i];
        if (dup) continue;
        srch_songs_[nsrch_songs_++] = net_tracks_[i];
        sres_[nsres_++] = (SResult){ SR_SONG, net_tracks_[i], -1 };   /* score -1: from the internet */
    }
    if (!same || !nnet_) sres_[nsres_++] = (SResult){ SR_NET, 0, 0 };
}

static void search_run(void)
{
    free(sres_); sres_ = NULL; nsres_ = 0;
    free(srch_songs_); srch_songs_ = NULL; nsrch_songs_ = 0;
    char q[256];
    str_fold(srch_text, q, sizeof q);
    if (!q[0] || !strcmp(q, " ")) return;
    fold_build();
    SResult *ar = xcalloc(lib->nartists + 1, sizeof *ar), *al = xcalloc(lib->nalbums + 1, sizeof *al),
            *so = xcalloc(lib->ntracks + 1, sizeof *so);
    int nar = 0, nal = 0, nso = 0;
    for (int i = 0; i < lib->nartists; i++) {
        int sc = match(q, fold_artist_[i], NULL, NULL);
        if (sc) ar[nar++] = (SResult){ SR_ARTIST, i, sc };
    }
    for (int i = 0; i < lib->nalbums; i++) {
        int a = artist_of_album(i);
        int sc = match(q, fold_album_[i], a >= 0 ? fold_artist_[a] : NULL, NULL);
        if (sc) al[nal++] = (SResult){ SR_ALBUM, i, sc };
    }
    for (int k = 0; k < lib->nsongs; k++) {
        int i = lib->songs[k];   /* A-Z order breaks ties */
        Track *t = &lib->tracks[i];
        int a = artist_of_album(t->alb);
        int sc = match(q, fold_track_[i], fold_album_[t->alb], a >= 0 ? fold_artist_[a] : NULL);
        if (sc) so[nso++] = (SResult){ SR_SONG, k, sc };
    }
    qsort(ar, nar, sizeof *ar, sres_cmp);
    qsort(al, nal, sizeof *al, sres_cmp);
    qsort(so, nso, sizeof *so, sres_cmp);
    /* a few artists and albums first, then the songs */
    int nar_show = nar < 3 ? nar : 3, nal_show = nal < 4 ? nal : 4;
    sres_ = xcalloc(nar_show + nal_show + nso + 1, sizeof *sres_);
    for (int i = 0; i < nar_show; i++) sres_[nsres_++] = ar[i];
    for (int i = 0; i < nal_show; i++) sres_[nsres_++] = al[i];
    srch_songs_ = xcalloc(nso + 1, sizeof(int));
    for (int i = 0; i < nso; i++) {
        so[i].idx = lib->songs[so[i].idx];
        srch_songs_[nsrch_songs_++] = so[i].idx;
        sres_[nsres_++] = so[i];
    }
    free(ar); free(al); free(so);
    search_net_append();
}

#define SR_TOP 300
#define SR_ROW 112

static void draw_search(cairo_t *cr)
{
    draw_back(cr, "Library");
    /* the field */
    double fy = 140;
    Style field = { F_INTER, 56, 0, 0 };
    gray(cr, 0);
    ic_search(cr, (Icon){ PADX + 26, fy + 62, 52 });
    double tx = PADX + 76;
    kb_field(cr, &field, tx, fy + 82, CW - 76 - 110, srch_kb, 0, "Songs, albums, artists");
    cairo_rectangle(cr, PADX, fy + 116, CW, 3);
    cairo_fill(cr);
    hit(PADX, fy, CW - 100, 120, A_SEARCH_FIELD, 0, 0);
    if (srch_text[0]) {
        ic_close(cr, (Icon){ W - PADX - 28, fy + 62, 48 });
        hit(W - PADX - 100, fy, 112, 120, A_SEARCH_CLEAR, 0, 1);
    }

    double bottom = srch_kb ? SR_KB_TOP - 24 : PAGER_Y;
    int per = (int)((bottom - SR_TOP) / SR_ROW);
    if (per < 1) per = 1;
    int pages = pages_for(nsres_, per);
    int page = TOP.page = CLAMP(TOP.page, 0, pages - 1);
    if (srch_kb) page = TOP.page = 0;

    if (srch_text[0] && (!nsres_ || (nsres_ == 1 && sres_[0].type == SR_NET))) {
        char msg[160];
        snprintf(msg, sizeof msg, "Nothing matches \xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
        gray(cr, 0x55);
        text(cr, &T_BODY, PADX, SR_TOP + 70 + (nsres_ ? SR_ROW + 20 : 0), LEFT, CW, msg);
    }
    int playing = cur_track();
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= nsres_) break;
        SResult *r = &sres_[i];
        double y = SR_TOP + k * SR_ROW;
        char sub[600], dur[32] = "";
        const char *title;
        int act, arg = r->idx, chevron = 1, on = 0;
        if (r->type == SR_ARTIST) {
            Artist *ar = &lib->artists[r->idx];
            title = ar->name;
            snprintf(sub, sizeof sub, "Artist \xc2\xb7 %d song%s", ar->ntracks, ar->ntracks == 1 ? "" : "s");
            act = A_OPEN_ARTIST;
        } else if (r->type == SR_ALBUM) {
            Album *al = &lib->albums[r->idx];
            title = al->title;
            snprintf(sub, sizeof sub, "Album \xc2\xb7 %s", al->artist);
            act = A_OPEN_ALBUM;
        } else if (r->type == SR_NET) {
            OnlineStatus os;
            online_status(&os);
            int busy = os.busy && os.kind == ON_SEARCH;
            static char nt[200];
            if (busy) snprintf(nt, sizeof nt, "Searching online\xe2\x80\xa6");
            else snprintf(nt, sizeof nt, "Search online for \xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
            title = nt;
            if (busy) snprintf(sub, sizeof sub, "YouTube Music");
            else if (!wifi_ok_) snprintf(sub, sizeof sub, "Wi-Fi is off");
            else if (!strcmp(net_q_, srch_text) && os.kind == ON_SEARCH && os.err[0]) snprintf(sub, sizeof sub, "%s", os.err);
            else if (!strcmp(net_q_, srch_text) && os.kind == ON_SEARCH && os.ok) snprintf(sub, sizeof sub, "Nothing found");
            else snprintf(sub, sizeof sub, "YouTube Music");
            act = busy ? A_NONE : A_NET_SEARCH;
        } else {
            Track *t = &lib->tracks[r->idx];
            title = track_title(t);
            if (r->score < 0) snprintf(sub, sizeof sub, "From the internet \xc2\xb7 %s", track_artist(t));
            else snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
            fmt_duration(dur, sizeof dur, t->dur);
            act = A_PLAY_SEARCH;
            arg = 0;   /* index among the songs */
            for (int k = 0; k < i; k++) arg += sres_[k].type == SR_SONG;
            chevron = 0;
            on = r->idx == playing;
        }
        double rw = chevron ? 80 : text_w(&T_TIME, dur) + 90;
        gray(cr, 0);
        row_glyph(cr, r->type == SR_ARTIST ? ic_person : r->type == SR_ALBUM ? ic_disc : r->type == SR_NET ? ic_globe : ic_note, y, SR_ROW);
        text(cr, r->type == SR_SONG ? (on ? &T_ROW_ON : &T_ROW) : &T_ROW_B, PADX + ROW_IN, y + 48, LEFT, CW - ROW_IN - rw, title);
        gray(cr, 0x55);
        text(cr, &T_ROW_SUB, PADX + ROW_IN, y + 88, LEFT, CW - ROW_IN - rw, sub);
        if (chevron) { gray(cr, 0x88); ic_chevron_right(cr, (Icon){ W - PADX - 22, y + SR_ROW / 2.0, 44 }); }
        else {
            gray(cr, 0x44);
            text(cr, &T_TIME, W - PADX, y + 66, RIGHT, 0, dur);
            if (on) { gray(cr, 0); ic_bars(cr, (Icon){ W - PADX - text_w(&T_TIME, dur) - 40, y + 56, 34 }); }
        }
        hit(PADX, y, CW, SR_ROW, act, arg, 1);
        row_divider(cr, y + SR_ROW);
    }
    if (srch_kb) {
        gray(cr, 0);
        draw_keys(cr);
    } else {
        draw_pager(cr, page, pages);
        draw_mini(cr);
    }
}

/* An internet search or a radio came back: its songs are in the library
 * after a reload, which keeps you on the screen you were on. */
static int online_busy(void) { OnlineStatus os; online_status(&os); return os.busy; }

static int online_poll(void)
{
    OnlineStatus os;
    online_status(&os);
    if (os.busy || os.gen == net_seen_gen_) return 0;
    net_seen_gen_ = os.gen;
    if (!os.ok) {
        if (os.kind == ON_RADIO && net_radio_wanted_) toast("No radio: %s", os.err);
        net_radio_wanted_ = 0;
        return 1;
    }
    char (*paths)[300] = xcalloc(os.n + 1, 300);
    int n = online_results(paths, os.n);
    int v = TOP.v, t = tab_, pg = TOP.page, kb = srch_kb;
    reload_library();
    tab_ = t;
    free(net_tracks_);
    net_tracks_ = xcalloc(n + 1, sizeof(int));
    nnet_ = 0;
    for (int i = 0; i < n; i++) {
        int k = library_find(lib, paths[i]);
        if (k >= 0) net_tracks_[nnet_++] = k;
    }
    free(paths);
    if (os.kind == ON_RADIO && net_radio_wanted_) {
        net_radio_wanted_ = 0;
        if (!nnet_) { toast("No songs found"); return 1; }
        play_list(net_tracks_, nnet_, 0, 0, "RADIO", os.what);
        push(V_NOW, 0);
        return 1;
    }
    if (v == V_SEARCH) {
        push(V_SEARCH, 0);
        srch_kb = kb;
        search_run();
        TOP.page = pg;
    } else if (v == V_NOW) push(V_NOW, 0);
    return 1;
}

#define Q_TOP 340
#define Q_PER ((PAGER_Y - 12 - Q_TOP) / TRACK_ROW)

static void draw_queue(cairo_t *cr)
{
    Frame *f = &TOP;
    if (order_qv != S.qv) load_order();
    draw_back(cr, "Now playing");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 152 + 80, LEFT, CW, "Up next");
    char sub[96];
    snprintf(sub, sizeof sub, "%s %d of %d%s%s", now_kind() == NK_POD ? "Episode" : now_kind() == NK_RADIO ? "Station" : "Track", S.cur + 1, norder_, S.shuf ? " \xc2\xb7 Shuffle" : "",
             S.rep == 1 ? " \xc2\xb7 Repeat" : S.rep == 2 ? " \xc2\xb7 Repeat one" : "");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 152 + 80 + 56, LEFT, CW, sub);
    gray(cr, 0);
    cairo_rectangle(cr, PADX, Q_TOP, CW, 2);
    cairo_fill(cr);
    int pages = pages_for(norder_, Q_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    for (int k = 0; k < Q_PER; k++) {
        int i = f->page * Q_PER + k;
        if (i >= norder_) break;
        double ry = Q_TOP + 2 + k * TRACK_ROW;
        int on = i == S.cur;
        if (on) { gray(cr, 0xee); cairo_rectangle(cr, PADX - 24, ry, CW + 48, TRACK_ROW - 2); cairo_fill(cr); }
        Track *t = order_[i] >= 0 ? &lib->tracks[order_[i]] : NULL;
        char num[16], dur[32] = "", ititle[300] = "Missing file", isub[400] = "";
        double idur = 0;
        if (!t && order_path_) item_text(order_path_[i], ititle, sizeof ititle, isub, sizeof isub, &idur);
        snprintf(num, sizeof num, "%d", i + 1);
        if (t || idur > 0) fmt_duration(dur, sizeof dur, t ? t->dur : idur);
        double dw = text_w(&T_TIME, dur);
        if (on) { gray(cr, 0); ic_bars(cr, (Icon){ PADX + 20, ry + TRACK_ROW / 2.0, 40 }); }
        else { gray(cr, i < S.cur ? 0x88 : 0x55); text(cr, &T_NUM, PADX, ry + 66, LEFT, 0, num); }
        gray(cr, i < S.cur ? 0x88 : 0);
        text(cr, on ? &T_ROW_ON : &T_ROW, PADX + 84, ry + 50, LEFT, CW - 84 - dw - 32, t ? track_title(t) : ititle);
        gray(cr, i < S.cur ? 0x88 : 0x55);
        text(cr, &T_ROW_SUB, PADX + 84, ry + 88, LEFT, CW - 84 - dw - 32, t ? track_artist(t) : isub);
        gray(cr, 0x44);
        text(cr, &T_TIME, W - PADX, ry + 66, RIGHT, 0, dur);
        row_divider(cr, ry + TRACK_ROW);
        hit(PADX - 24, ry, CW + 48, TRACK_ROW - 2, A_JUMP, i, 1);
    }
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}

/* ===================================================================== */
/* Empty library, scanning, sleep                                          */
/* ===================================================================== */

static void draw_empty(cairo_t *cr)
{
    cairo_surface_t *s = art_drawn(7, "Your music goes here", "Sleeve", 520, 1);
    cover_at(cr, s, (W - 520) / 2.0, 180, 520, 3);
    gray(cr, 0);
    text(cr, &T_H1, W / 2.0, 860, CENTER, CW, "Nothing to play yet");
    gray(cr, 0x44);
    int l = text_wrap(cr, &T_BODY, W / 2.0, 950, CW - 80, 52, 4, CENTER,
                      "Send some over Wi-Fi, or copy files to the music folder over USB.");
    double y = 950 + l * 52 + 60;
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
#ifdef SLEEVE_HOST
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
static Rect on_screen(Rect r) { if (sb_on()) r.y += SB_H; return r; }

static void render(void)
{
    kb_drawn_ = 0;
    cairo_t *cr = gfx_cr();
    nhits = 0;
    gray(cr, 0xff);
    cairo_paint(cr);
    if (sleeping_) { draw_sleep(cr); return; }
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
#include "ui_found.c"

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

/* ===================================================================== */
/* Actions                                                                 */
/* ===================================================================== */

static void reload_library(void)
{
    art_flush();
    library_free(lib);
    scan_last = 0;
    settings_load();
    tab_ = cfg.start_tab;
    lib_gen_++;
    lib = library_load(scan_progress, NULL);
    folders_build();
    depth_ = 0;
    push(lib->ntracks || listen_saved() ? V_LIBRARY : V_EMPTY, 0);
}

/* Only at the top, so no open page loses the album or song it shows. */
static int lib_reload_if_dirty(void)
{
    if (!lib_dirty_ || depth_ != 1 || sheet_.kind != SH_NONE || (TOP.v != V_LIBRARY && TOP.v != V_EMPTY)) return 0;
    lib_dirty_ = 0;
    int t = tab_, pg = tab_page[tab_];
    reload_library();
    if (cfg.tabs & (1u << t)) { tab_ = t; tab_page[t] = pg; }
    return 1;
}

/* ---------- long-press menus ---------- */

static int artist_of_album(int a)
{
    for (int i = 0; i < lib->nartists; i++)
        for (int k = 0; k < lib->artists[i].nalbums; k++) if (lib->artists[i].albums[k] == a) return i;
    return -1;
}

static void sheet_set_tracks(const int *t, int n)
{
    free(sheet_.tracks);
    sheet_.tracks = xmalloc(sizeof(int) * (n ? n : 1));
    memcpy(sheet_.tracks, t, sizeof(int) * n);
    sheet_.ntracks = n;
}

static void sheet_open(int kind, const char *title, const char *sub)
{
    sheet_.kind = kind;
    sheet_.n = 0;
    snprintf(sheet_.title, sizeof sheet_.title, "%s", title);
    snprintf(sheet_.sub, sizeof sheet_.sub, "%s", sub ? sub : "");
}

static void build_playlist_sheet(void)
{
    char sub[64];
    snprintf(sub, sizeof sub, "%d song%s", sheet_.ntracks, sheet_.ntracks == 1 ? "" : "s");
    sheet_open(SH_PLAYLISTS, "Add to playlist", sub);
    sheet_item("New playlist\xe2\x80\xa6", SA_NEW_PLAYLIST, 0, 0);
    int per = 8, start = sheet_.page * per, own = 0;   /* servers' playlists change on the service, not here */
    for (int i = 0; i < lib->nplaylists; i++) own += PLAYLIST_OWN(&lib->playlists[i]);
    if (start >= own) start = sheet_.page = 0;
    for (int i = 0, k = 0; i < lib->nplaylists && k < start + per; i++)
        if (PLAYLIST_OWN(&lib->playlists[i]) && k++ >= start) sheet_item(lib->playlists[i].name, SA_TO_PLAYLIST, i, 0);
    if (own > per) sheet_item("More playlists\xe2\x80\xa6", SA_MORE, 0, 0);
}

static void open_sleep_sheet(void)
{
    sheet_close();
    sheet_open(SH_SLEEP, "Sleep timer", "Fades out, then pauses");
    static const struct { const char *label; int arg; } opts[] = {
        { "Off", 0 }, { "15 minutes", 15 }, { "30 minutes", 30 }, { "45 minutes", 45 },
        { "1 hour", 60 }, { "End of this track", -1 }, { "End of the queue", -2 },
    };
    for (int i = 0; i < (int)ARRAY_LEN(opts); i++) {
        int on = opts[i].arg == 0 ? S.sleep == 0 : opts[i].arg < 0 ? S.sleep == opts[i].arg : 0;
        sheet_item(opts[i].label, SA_SLEEP, opts[i].arg, on);
    }
}

/* What a long press on this hit is about; opens the menu. 0 if nothing. */
static int long_press(const Hit *h)
{
    int one = -1, *many = NULL, n = 0;
    char title[256] = "", sub[256] = "";
    sheet_close();
    sheet_.view = TOP.v; sheet_.view_id = TOP.id; sheet_.pos = -1;
    sheet_.album = sheet_.artist = sheet_.playlist = sheet_.folder = -1;
    switch (h->act) {
    case A_PLAY_SONG: one = lib->songs[h->arg]; break;
    case A_PLAY_FOLDER_TRACK: one = h->arg; break;
    case A_RESUME_BOOK: one = h->arg; break;
    case A_PLAY_SEARCH: if (h->arg < 0 || h->arg >= nsrch_songs_) return 0; one = srch_songs_[h->arg]; break;
    case A_PLAY_IN_VIEW: {
        const int *tr;
        int ntr;
        view_tracks(&TOP, &tr, &ntr);
        if (h->arg < 0 || h->arg >= ntr) return 0;
        one = tr[h->arg];
        if (TOP.v == V_PLAYLIST) { sheet_.playlist = TOP.id; sheet_.pos = h->arg; }
        break;
    }
    case A_JUMP:
        if (h->arg >= norder_) return 0;
        one = order_[h->arg];
        sheet_.pos = h->arg;
        if (one < 0) {   /* an episode or a station: only its place in the queue */
            if (h->arg == S.cur) return 0;
            double d = 0;
            if (order_path_) item_text(order_path_[h->arg], title, sizeof title, sub, sizeof sub, &d);
        }
        break;
    case A_OPEN_ALBUM: {
        Album *al = &lib->albums[h->arg];
        sheet_set_tracks(al->tracks, al->ntracks);
        snprintf(title, sizeof title, "%s", al->title);
        snprintf(sub, sizeof sub, "Album \xc2\xb7 %s", al->artist);
        sheet_.artist = artist_of_album(h->arg);
        break;
    }
    case A_OPEN_ARTIST: {
        Artist *ar = &lib->artists[h->arg];
        for (int k = 0; k < ar->nalbums; k++) {
            Album *al = &lib->albums[ar->albums[k]];
            many = xrealloc(many, sizeof(int) * (n + al->ntracks));
            memcpy(many + n, al->tracks, sizeof(int) * al->ntracks);
            n += al->ntracks;
        }
        sheet_set_tracks(many, n);
        free(many);
        snprintf(title, sizeof title, "%s", ar->name);
        snprintf(sub, sizeof sub, "Artist \xc2\xb7 %d songs", n);
        break;
    }
    case A_OPEN_PLAYLIST: {
        Playlist *pl = &lib->playlists[h->arg];
        sheet_set_tracks(pl->tracks, pl->n);
        snprintf(title, sizeof title, "%s", pl->name);
        snprintf(sub, sizeof sub, "Playlist \xc2\xb7 %d songs", pl->n);
        sheet_.playlist = h->arg;
        break;
    }
    case A_OPEN_FOLDER: {
        many = folder_all(h->arg, &n);
        sheet_set_tracks(many, n);
        free(many);
        snprintf(title, sizeof title, "%s", folders_[h->arg].name);
        snprintf(sub, sizeof sub, "Folder \xc2\xb7 %d songs", n);
        break;
    }
    case A_MARK: return mark_long_press(h->arg);
    default:
        return listen_long_press(h);
    }
    if (one >= 0) {
        Track *t = &lib->tracks[one];
        sheet_set_tracks(&one, 1);
        snprintf(title, sizeof title, "%s", track_title(t));
        snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", track_artist(t), lib->albums[t->alb].title);
        sheet_.album = t->hidden ? -1 : t->alb;
        sheet_.artist = t->hidden ? -1 : artist_of_album(t->alb);
    }
    if (!sheet_.ntracks && h->act != A_OPEN_PLAYLIST && h->act != A_JUMP) return 0;
    sheet_open(SH_ITEM, title, sub);
    if (h->act == A_JUMP) {
        if (sheet_.pos != S.cur) {
            sheet_item("Play next", SA_Q_NEXT, 0, 0);
            sheet_item("Remove from queue", SA_Q_REMOVE, 0, 0);
        }
    } else if (sheet_.ntracks) {
        sheet_item("Play next", SA_PLAY_NEXT, 0, 0);
        sheet_item("Add to queue", SA_ADD_QUEUE, 0, 0);
    }
    if (sheet_.ntracks) sheet_item("Add to playlist\xe2\x80\xa6", SA_ADD_PLAYLIST, 0, 0);
    if (sheet_.pos >= 0 && sheet_.playlist >= 0 && PLAYLIST_OWN(&lib->playlists[sheet_.playlist])) {
        if (sheet_.pos > 0) sheet_item("Move up", SA_PL_UP, 0, 0);
        if (sheet_.pos < lib->playlists[sheet_.playlist].n - 1) sheet_item("Move down", SA_PL_DOWN, 0, 0);
        sheet_item("Remove from this playlist", SA_PL_REMOVE, 0, 0);
    }
    if (sheet_.album >= 0 && !(TOP.v == V_ALBUM && TOP.id == sheet_.album)) sheet_item("Go to album", SA_GOTO_ALBUM, 0, 0);
    if (sheet_.artist >= 0 && !(TOP.v == V_ARTIST && TOP.id == sheet_.artist)) sheet_item("Go to artist", SA_GOTO_ARTIST, 0, 0);
    if (h->act == A_OPEN_PLAYLIST && h->arg > 0 && PLAYLIST_OWN(&lib->playlists[h->arg])) sheet_item("Delete playlist", SA_DELETE_PL, 0, 0);
    if (h->act == A_OPEN_PLAYLIST && lib->playlists[h->arg].rid) {
        const Playlist *pl = &lib->playlists[h->arg];
        if (remote_keep(pl->srv, pl->rid, -1)) sheet_item("Stop keeping on this Kindle", SA_UNKEEP_PL, h->arg, 0);
        else sheet_item("Keep on this Kindle", SA_KEEP_PL, h->arg, 0);
    }
    if (h->act == A_OPEN_ALBUM && lib->albums[h->arg].remote) sheet_item("Keep offline", SA_KEEP_OFFLINE, h->arg, 0);
    if (one >= 0 && !online_helper(NULL)) sheet_item("Song radio", SA_RADIO, one, 0);
    if (h->act == A_OPEN_ALBUM) {
        const Album *al = &lib->albums[h->arg];
        if (is_found_cover(al)) sheet_item("Remove this cover", SA_ART_FORGET, h->arg, 0);
        else if (cover_wanted(al)) sheet_item("Find a cover", SA_ART_FIND, h->arg, 0);
    }
    if (one >= 0 && !lib->tracks[one].ralbum && !is_book(&lib->tracks[one])) {
        if (has_found_lyrics(lib->tracks[one].path)) sheet_item("Remove these lyrics", SA_LYR_FORGET, one, 0);
        else if (!own_lyrics(lib->tracks[one].path)) sheet_item("Find lyrics", SA_LYR_FIND, one, 0);
    }
    if (one >= 0) sheet_item("File info", SA_FILE_INFO, one, 0);
    if (!sheet_.n) { sheet_close(); return 0; }
    return 1;
}

static void write_tracks(const char *file, const int *t, int n)
{
    FILE *f = fopen(file, "w");
    if (!f) return;
    for (int i = 0; i < n; i++) fprintf(f, "%s\n", lib->tracks[t[i]].path);
    fclose(f);
}

static enum Present sheet_act(int i)
{
    if (i < 0 || i >= sheet_.n) return P_UPDATE;
    SheetItem it = sheet_.items[i];
    if (it.act >= SA_POD_NEXT && it.act <= SA_RAD_REMOVE) return listen_sheet_act(it.act);
    const char *edit = DATA_DIR "/edit.m3u";
    int n = sheet_.ntracks;
    char what[64];
    if (n == 1) snprintf(what, sizeof what, "\xe2\x80\x9c%.40s\xe2\x80\x9d", track_title(&lib->tracks[sheet_.tracks[0]]));
    else if (!n && it.act == SA_Q_NEXT) snprintf(what, sizeof what, "\xe2\x80\x9c%.40s\xe2\x80\x9d", sheet_.title);
    else snprintf(what, sizeof what, "%d songs", n);
    switch (it.act) {
    case SA_CHOICE: { int id = sheet_.choice; sheet_close(); return choice_set(id, it.arg); }
    case SA_BT_DEV: case SA_BT_NEW: case SA_BT_SCAN: case SA_BT_POWER: return bt_sheet_act(it.act, it.arg);
    case SA_HOME_LIB:
        volpanel_ = 0;
        while (depth_ > 1) pop();
        tab_page[tab_] = 0;
        return P_NAV;
    case SA_HOME_KINDLE: quit_ = 1; return P_UPDATE;
    case SA_QUIT_ALL: ipcf("QUIT"); quit_ = 1; return P_UPDATE;   /* the music stops too */
    case SA_FILE_INFO: sheet_close(); push(V_INFO, it.arg); return P_NAV;
    case SA_KEEP_OFFLINE: sheet_close(); return keep_offline(it.arg);
    case SA_LYR_FIND: sheet_close(); find_lyrics_now(it.arg); return P_UPDATE;
    case SA_LYR_FORGET: sheet_close(); remove_found_lyrics(lib->tracks[it.arg].path); return P_UPDATE;
    case SA_ART_FIND: sheet_close(); find_cover_now(it.arg); return P_UPDATE;
    case SA_ART_FORGET: sheet_close(); remove_found_cover(it.arg); return P_UPDATE;
    case SA_MARK_RENAME: sheet_close(); mark_rename(); return P_NAV;
    case SA_MARK_DELETE: sheet_close(); mark_delete(); return P_UPDATE;
    case SA_RADIO: {
        const Track *t = &lib->tracks[it.arg];
        Server hs;
        char key[12], id[120] = "", q[300], what[300];
        online_helper(&hs);
        remote_server_key(&hs, key);
        size_t kl = strlen(key);
        if (!strncmp(t->path, "srv:", 4) && !strncmp(t->path + 4, key, kl) && t->path[4 + kl] == '/')
            snprintf(id, sizeof id, "%s", t->path + 5 + kl);
        snprintf(q, sizeof q, "%s %s", track_artist(t), track_title(t));
        snprintf(what, sizeof what, "%s", track_title(t));
        sheet_close();
        net_radio_wanted_ = 1;
        online_start(ON_RADIO, id, q, what);
        toast("Starting a radio from \xe2\x80\x9c%.60s\xe2\x80\x9d\xe2\x80\xa6", what);
        return P_UPDATE;
    }
    case SA_KEEP_PL: case SA_UNKEEP_PL: {
        const Playlist *pl = &lib->playlists[it.arg];
        Server sv;
        sheet_close();
        if (remote_server_for(pl->srv, &sv)) { toast("That server isn't set up any more"); return P_UPDATE; }
        if (it.act == SA_UNKEEP_PL) {
            remote_keep(pl->srv, pl->rid, 0);
            toast("%s won't download new songs", pl->name);
            return P_UPDATE;
        }
        remote_keep(pl->srv, pl->rid, 1);
        download_playlist(&sv, pl->rid, pl->name);
        toast("Downloading %s", pl->name);
        return P_UPDATE;
    }
    case SA_PLAY_NEXT:
        write_tracks(edit, sheet_.tracks, n);
        ipcf("PLAYNEXT %s", edit);
        toast("%s plays next", what);
        break;
    case SA_ADD_QUEUE:
        write_tracks(edit, sheet_.tracks, n);
        ipcf("ADD %s", edit);
        toast("Added %s to the queue", what);
        break;
    case SA_ADD_PLAYLIST:
        sheet_.page = 0;
        build_playlist_sheet();
        return P_UPDATE;
    case SA_MORE:
        sheet_.page++;
        build_playlist_sheet();
        return P_UPDATE;
    case SA_TO_PLAYLIST:
        playlist_add(lib, it.arg, sheet_.tracks, n);
        toast("Added to %s", lib->playlists[it.arg].name);
        break;
    case SA_NEW_PLAYLIST:
        free(kb_tracks);
        kb_tracks = sheet_.tracks;
        kb_ntracks = n;
        sheet_.tracks = NULL;
        kb_text[0] = 0;
        kb_shift = 1;
        sheet_close();
        push(V_KEYBOARD, 0);
        return P_NAV;
    case SA_PL_REMOVE:
        playlist_remove(lib, sheet_.playlist, sheet_.pos);
        toast("Removed from %s", lib->playlists[sheet_.playlist].name);
        break;
    case SA_PL_UP: case SA_PL_DOWN:
        playlist_move(lib, sheet_.playlist, sheet_.pos, sheet_.pos + (it.act == SA_PL_UP ? -1 : 1));
        break;
    case SA_Q_NEXT:
        ipcf("MOVE %d %d", sheet_.pos, sheet_.pos < S.cur ? S.cur : S.cur + 1);
        status_refresh();
        load_order();
        toast("%s plays next", what);
        break;
    case SA_Q_REMOVE:
        ipcf("REMOVE %d", sheet_.pos);
        status_refresh();
        load_order();
        break;
    case SA_GOTO_ALBUM: { int a = sheet_.album; sheet_close(); push(V_ALBUM, a); return P_NAV; }
    case SA_GOTO_ARTIST: { int a = sheet_.artist; sheet_close(); push(V_ARTIST, a); return P_NAV; }
    case SA_DELETE_PL: {
        int pl = sheet_.playlist;
        char t[300];
        snprintf(t, sizeof t, "Delete \xe2\x80\x9c%s\xe2\x80\x9d?", lib->playlists[pl].name);
        sheet_open(SH_CONFIRM_DELETE, t, "The songs stay in your library.");
        sheet_.playlist = pl;
        sheet_item("Delete playlist", SA_DELETE_YES, 0, 0);
        sheet_item("Keep it", 0, 0, 0);
        return P_UPDATE;
    }
    case SA_DELETE_YES: {
        char name[200];
        snprintf(name, sizeof name, "%s", lib->playlists[sheet_.playlist].name);
        if (playlist_delete(lib, sheet_.playlist) == 0) {
            while (depth_ > 1 && (TOP.v == V_PLAYLIST)) pop();
            toast("Deleted %s", name);
        } else toast("Couldn't delete %s", name);
        sheet_close();
        return P_NAV;
    }
    case SA_SLEEP:
        if (it.arg == -1) ipcf("SLEEP track");
        else if (it.arg == -2) ipcf("SLEEP queue");
        else ipcf("SLEEP %d", it.arg);
        status_refresh();
        if (it.arg == 0) toast("Sleep timer off");
        else if (it.arg > 0) toast("Music pauses in %d minutes", it.arg);
        else toast("Music pauses at the end of the %s", it.arg == -1 ? "track" : "queue");
        break;
    }
    sheet_close();
    return P_UPDATE;
}

static void page_turn(int d)
{
    if (TOP.v == V_LIBRARY) tab_page[tab_] += d;
    else TOP.page += d;
}


static enum Present act(Hit *h, int x);

/* Sliders follow the finger: these hits take drags instead of swipes. */
static int is_draggable(const Hit *h)
{
    return h->act == A_SEEK || h->act == A_SET_EQV || h->act == A_SET_BALV ||
           ((h->act == A_PN_FL || h->act == A_PN_AMBER || h->act == A_PN_VOL) && h->arg == -1);
}

/* What a drag shows before the finger lifts. The seek waits for the lift;
 * light, volume and the equalizer change as you go. */
static enum Present drag_preview(Hit *h, int x, int y)
{
    if (h->act == A_SEEK) {
        if (S.dur <= 0) return -1;
        S.pos = CLAMP((double)(x - PADX) / CW, 0, 1) * S.dur;
        seek_hold_pos_ = S.pos;
        seek_hold_until_ = now_ms() + 10000;
        snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", S.path);
        return P_FAST;
    }
    if (h->act == A_SET_EQV) return eq_drag(h->arg, y, 0);
    if (h->act == A_SET_BALV) return bal_drag(x, 0);
    return act(h, x);
}

static enum Present act(Hit *h, int x)
{
    Frame *f = &TOP;
    if (f->v == V_FOLDER && (h->act == A_PLAY_VIEW || h->act == A_SHUFFLE_VIEW)) {
        int n, *all = folder_all(f->id, &n);
        play_list(all, n, h->act == A_PLAY_VIEW ? 0 : -1, h->act == A_SHUFFLE_VIEW, "FOLDER", folders_[f->id].name);
        free(all);
        return P_NAV;
    }
    if (h->act >= A_SRV_SYNC && h->act <= A_HLP_DIGIT) return srv_act(h, x);
    if (h->act >= A_PN_FL && h->act <= A_PN_PAIR) return panel_act(h, x);
    if (h->act >= A_POD_FIND && h->act <= A_LIVE_FAV) return listen_act(h, x);
    switch (h->act) {
    case A_NONE: return -1;
    case A_KEEP_OFFLINE: return keep_offline(h->arg);
    case A_OPEN_FOLDER: push(V_FOLDER, h->arg); return P_NAV;
    case A_PLAY_FOLDER_TRACK: {
        char *dir = path_dir(lib->tracks[h->arg].path);
        int fi = folder_of(dir);
        free(dir);
        if (fi < 0) return P_UPDATE;
        Folder *fd = &folders_[fi];
        int at = 0;
        for (int i = 0; i < fd->ntracks; i++) if (fd->tracks[i] == h->arg) at = i;
        play_list(fd->tracks, fd->ntracks, at, 0, "FOLDER", fd->name);
        return P_NAV;
    }
    case A_SLEEPMENU: open_sleep_sheet(); return P_UPDATE;
    case A_SHEET: return sheet_act(h->arg);
    case A_SHEET_CLOSE: sheet_close(); return P_UPDATE;
    case A_KEY: return kb_press(h->arg, x);
    case A_KB_CANCEL: pop(); return P_NAV;
    case A_SEARCH: srch_kb = 1; srch_text[0] = 0; net_have_ = -1; search_run(); push(V_SEARCH, 0); return P_NAV;
    case A_SEARCH_FIELD: kb_alt_[0] = 0; kb_caret_to(x); if (srch_kb) return P_FAST; srch_kb = 1; return P_NAV;
    case A_KB_CARET: kb_alt_[0] = 0; kb_caret_to(x); return P_FAST;
    case A_KB_ALT: return kb_alt_pick(h->arg);
    case A_SEARCH_CLEAR: srch_text[0] = 0; srch_kb = 1; search_run(); f->page = 0; return P_NAV;
    case A_NET_SEARCH:
        snprintf(net_q_, sizeof net_q_, "%s", srch_text);
        free(net_tracks_); net_tracks_ = NULL; nnet_ = 0;
        net_radio_wanted_ = 0;
        online_start(ON_SEARCH, NULL, srch_text, srch_text);
        srch_kb = 0;
        return P_UPDATE;
    case A_SETTINGS: push(V_SETTINGS, PG_ROOT); return P_NAV;
    case A_UPLOAD: open_upload(); return P_NAV;
    case A_SPEED: open_choice(now_kind() == NK_POD ? SET_POD_SPEED : CH_BOOK_SPEED); return P_UPDATE;
    case A_LYRICS: lyrics_on_ = !lyrics_on_; lyr_page_ = 0; return P_NAV;
    case A_LYRICS_PAGE: lyr_page_++; return P_UPDATE;
    case A_SET: return settings_act(h->arg, 0);
    case A_SET_DEC: return settings_act(h->arg, -1);
    case A_SET_INC: return settings_act(h->arg, 1);
    case A_SET_EQV: return eq_drag(h->arg, drag_y_, 1);
    case A_SET_BALV: return bal_drag(x, 1);
    case A_SORT: open_choice(CH_SORT + h->arg); return P_UPDATE;
    case A_RESUME_BOOK: {   /* its album from this file on; the daemon picks up the place */
        Album *al = &lib->albums[lib->tracks[h->arg].alb];
        int at = 0;
        for (int k = 0; k < al->ntracks; k++) if (al->tracks[k] == h->arg) at = k;
        play_list(al->tracks, al->ntracks, at, 0, "ALBUM", al->title);
        return P_NAV;
    }
    case A_PLAY_SEARCH: {
        char name[120];
        snprintf(name, sizeof name, "\xe2\x80\x9c%s\xe2\x80\x9d", srch_text);
        play_list(srch_songs_, nsrch_songs_, h->arg, 0, "SEARCH", name);
        return P_NAV;
    }
    case A_MARKS: open_marks(h->arg); return P_NAV;
    case A_MARK: mark_play(h->arg); return P_NAV;
    case A_MARK_ADD: mark_add_here(); return P_NAV;
    case A_MARK_SCOPE: f->id = h->arg; f->page = 0; return P_NAV;
    case A_KB_DONE: {
        if (f->id != KB_PLAYLIST) {
            if (f->id == KB_SERVER) { if (!srv_named()) return P_UPDATE; }
            else if (f->id == KB_PRESET) preset_named(); else mark_named(f->id == KB_MARK_RENAME);
            pop();
            return P_NAV;
        }
        int pl = playlist_create(lib, kb_text);
        if (pl >= 0) {
            playlist_add(lib, pl, kb_tracks, kb_ntracks);
            toast("Made %s", lib->playlists[pl].name);
        } else toast("That name doesn't work");
        pop();
        return P_NAV;
    }
    case A_TAB:
        tab_ = h->arg;
        if (f->v == V_EMPTY) {   /* no music: radio and podcasts open the library anyway */
            cfg.tabs |= 1u << tab_;
            depth_ = 0;
            push(V_LIBRARY, 0);
        }
        if (tab_ == TAB_PODCASTS) podcasts_shown();
        if (tab_ == TAB_PLAYLISTS) library_refresh_auto(lib);
        return P_NAV;
    case A_OPEN_ALBUM: push(V_ALBUM, h->arg); return P_NAV;
    case A_OPEN_ARTIST: push(V_ARTIST, h->arg); return P_NAV;
    case A_OPEN_PLAYLIST:
        if (lib->playlists[h->arg].autok) library_refresh_auto(lib);
        push(V_PLAYLIST, h->arg);
        return P_NAV;
    case A_OPEN_GENRE: push(V_GENRE, h->arg); return P_NAV;
    case A_OPEN_PANEL: open_panel(); return P_NAV;
    case A_PLAY_SONG: play_list(lib->songs, lib->nsongs, h->arg, 0, "SONGS", "All songs"); return P_NAV;
    case A_SHUFFLE_SONGS: play_list(lib->songs, lib->nsongs, -1, 1, "SONGS", "All songs"); return P_NAV;
    case A_PLAY_IN_VIEW: case A_PLAY_VIEW: case A_SHUFFLE_VIEW: {
        const int *tr;
        int n;
        view_tracks(f, &tr, &n);
        const char *kind = f->v == V_ALBUM ? "ALBUM" : f->v == V_GENRE ? "GENRE" : "PLAYLIST";
        const char *name = f->v == V_ALBUM ? lib->albums[f->id].title : f->v == V_GENRE ? lib->genres[f->id].name
                                                                                       : lib->playlists[f->id].name;
        int start = h->act == A_PLAY_IN_VIEW ? h->arg : h->act == A_PLAY_VIEW ? 0 : -1;
        play_list(tr, n, start, h->act == A_SHUFFLE_VIEW, kind, name);
        return P_NAV;
    }
    case A_PAGE_PREV: page_turn(-1); return P_NAV;
    case A_PAGE_NEXT: page_turn(1); return P_NAV;
    case A_BACK: volpanel_ = 0; pop(); return P_NAV;
    case A_CLOSE: quit_ = 1; return P_UPDATE;
    case A_NOW: push(V_NOW, 0); return P_NAV;
    case A_TOGGLE: ipcf("TOGGLE"); break;
    case A_NEXT: ipcf("NEXT"); break;
    case A_PREV: ipcf("PREV"); break;
    case A_SHUFFLE: ipcf("SHUFFLE %d", !S.shuf); break;
    case A_REPEAT: ipcf("REPEAT %d", (S.rep + 1) % 3); break;
    case A_SEEK:
        if (S.dur > 0) {
            double t = CLAMP((double)(x - PADX) / CW, 0, 1) * S.dur;
            ipcf("SEEK %.1f", t);
            S.pos = seek_hold_pos_ = t;   /* the bar moves now, not when the seek lands */
            seek_hold_until_ = now_ms() + 10000;
            snprintf(seek_hold_path_, sizeof seek_hold_path_, "%s", S.path);
            return P_FAST;
        }
        break;
    case A_FAV: { int t = cur_track(); if (t >= 0) library_toggle_fav(lib, t); break; }
    case A_VOLPANEL: volpanel_ = 1; volpanel_at = now_ms(); break;
    case A_VOL_DOWN: ipcf("VOL %d", MAX(0, S.vol - 10)); volpanel_at = now_ms(); break;
    case A_VOL_UP: ipcf("VOL %d", MIN(100, S.vol + 10)); volpanel_at = now_ms(); break;
    case A_VOL_SET: ipcf("VOL %d", h->arg); volpanel_at = now_ms(); break;
    case A_QUEUE: {
        if (now_kind() == NK_SPOT) { toast("Up next is in the Spotify app"); return P_UPDATE; }
        load_order();
        push(V_QUEUE, 0);
        TOP.page = S.cur / Q_PER;
        return P_NAV;
    }
    case A_JUMP: ipcf("JUMP %d", h->arg); break;
    case A_GOTO_ALBUM: {
        char pk[12], pid[20];
        if (!pod_parse_path(S.path, pk, pid)) { open_show(pk); return P_NAV; }
        int t = cur_track();
        if (t >= 0) push(V_ALBUM, lib->tracks[t].alb);
        if (t >= 0) {
            const Album *al = &lib->albums[lib->tracks[t].alb];
            for (int i = 0; i < al->ntracks; i++) if (al->tracks[i] == t) TOP.page = i / TRACKS_PER;
        }
        return P_NAV;
    }
    case A_BT: open_bt_sheet(); return P_UPDATE;
    case A_RESCAN: reload_library(); return P_NAV;
    }
    status_refresh();
    return P_UPDATE;
}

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

int ui_main(int argc, char **argv)
{
    (void)argc; (void)argv;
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
    show(P_FLASH);
    servers_autosync();

    char sig[1400] = "", nsig[1400];
    last_touch_ = now_ms();
    int dragging = 0, swallow_up = 0;
    Hit drag_hit = { 0 };
    double drag_shown = 0;
    status_signature(sig, sizeof sig);
    int down = 0, dx0 = 0, dy0 = 0, long_fired = 0, long_checked = 0, moved_far = 0;
    double down_at = 0;
    Hit pressed;
    int have_pressed = 0;
    double next_tick = now_ms() + 1000;
    Hit key = { 0 };          /* the keyboard key under the finger */
    double repeat_at = 0;     /* delete held down: when it deletes again */
    int repeats = 0;

    while (!quit_) {
        struct pollfd fds[6];
        int nf = input_pollfds(fds, 4), iw = -1, ie = -1;
        if (watch_fd_ >= 0) { iw = nf; fds[nf++] = (struct pollfd){ watch_fd_, POLLIN, 0 }; }
        if (wait_fd_ >= 0) { ie = nf; fds[nf++] = (struct pollfd){ wait_fd_, POLLIN, 0 }; }
        int timeout = (int)MAX(0, next_tick - now_ms());
        if (down && !long_checked && !moved_far) timeout = MIN(timeout, 50);
        if (repeat_at > 0 && down) timeout = MIN(timeout, (int)MAX(0, repeat_at - now_ms()));
        if (toast_[0]) timeout = MIN(timeout, (int)MAX(0, toast_until - now_ms()) + 10);
        int got = poll(fds, nf, timeout);
        if (got > 0 && iw >= 0 && fds[iw].revents) { watch_read(); next_tick = MIN(next_tick, now_ms()); }
        int opened = got > 0 && ie >= 0 && fds[ie].revents;

        InputEvent ev[32];
        int n = input_read(ev, 32);
        if (opened && sleeping_ && n == 0) {   /* woken by its cover, not by our button */
            char b[128];
            if (read(wait_fd_, b, sizeof b) > 0) { last_touch_ = now_ms(); wake_up(); status_signature(sig, sizeof sig); }
            else wait_stop();
        }
        if (n > 0) {
            if (lazy()) next_tick = now_ms();
            last_touch_ = now_ms();
        }
        enum Present pending = -1;
        for (int i = 0; i < n; i++) {
            InputEvent *e = &ev[i];
            if (e->type == IN_POWER) {
                if (sleeping_) wake_up(); else go_to_sleep(0);
                next_tick = now_ms();
                down = 0; have_pressed = 0;
                continue;
            }
            if (sleeping_ && sleep_soft_ && e->type == IN_DOWN) { wake_up(); next_tick = now_ms(); down = 0; have_pressed = 0; swallow_up = 1; continue; }
            if (sleeping_) continue;
            if (swallow_up) { if (e->type == IN_UP) swallow_up = 0; continue; }   /* the tap that woke it does nothing else */
            if (sb_on()) e->y -= SB_H;   /* touches line up with the shifted page */
            if (e->type == IN_DOWN) {
                down = 1; dx0 = e->x; dy0 = e->y; down_at = now_ms();
                long_fired = long_checked = moved_far = 0;
                Hit *h = hit_at(e->x, e->y);
                key = h && h->act == A_KEY ? *h : (Hit){ 0 };
                repeat_at = 0;
                repeats = 0;
                have_pressed = 0;
                dragging = h && sheet_.kind == SH_NONE && is_draggable(h);
                if (dragging) { drag_hit = *h; long_checked = 1; }
                if (h && h->fb && h->r.w * h->r.h < 1300 * 200) {
                    pressed = *h;
                    have_pressed = 1;
                    screen_feedback(on_screen(h->r));
                }
            } else if (e->type == IN_MOVE && down) {
                if (abs(e->x - dx0) > 40 || abs(e->y - dy0) > 40) moved_far = 1;
                if (dragging && now_ms() - drag_shown > 120) {   /* e-ink can't keep up with every move */
                    enum Present p = drag_preview(&drag_hit, e->x, e->y);
                    if (p != (enum Present)-1) { show(p); status_signature(sig, sizeof sig); drag_shown = now_ms(); }
                }
            } else if (e->type == IN_UP && down && dragging) {
                down = 0;
                dragging = 0;
                drag_y_ = e->y;
                enum Present p = act(&drag_hit, e->x);
                pending = p != (enum Present)-1 ? p : P_UPDATE;
            } else if (e->type == IN_UP && down) {
                down = 0;
                int ddx = e->x - dx0, ddy = e->y - dy0;
                (void)down_at;
                enum Present p = -1;
                repeat_at = 0;
                if (long_fired) {
                    /* the press already opened its menu; lifting on an accent picks it */
                    Hit *h = kb_alt_[0] ? hit_at(e->x, e->y) : NULL;
                    if (h && h->act == A_KB_ALT) p = act(h, e->x);
                } else if (key.act == A_KEY && abs(ddx) < 130 && abs(ddy) < 130) {
                    p = act(&key, e->x);   /* a quick tap may slide: the key it landed on counts */
                } else if (sheet_.kind != SH_NONE || TOP.v == V_KEYBOARD) {
                    if (sheet_.kind != SH_NONE && ddy > 200 && ddy > 2 * abs(ddx)) { sheet_close(); p = P_UPDATE; }
                    else if (abs(ddx) < 40 && abs(ddy) < 40) { Hit *h = hit_at(dx0, dy0); if (h) p = act(h, e->x); }
                } else if (TOP.v == V_PANEL && TOP.id == 0 && ddy < -150 && -ddy > 2 * abs(ddx)) {
                    while (TOP.v == V_PANEL) depth_--;
                    p = P_NAV;   /* swipe up: the panel goes away */
                } else if (dy0 < 100 && ddy > 150 && ddy > 2 * abs(ddx) && TOP.v != V_PANEL) {
                    open_panel(); p = P_NAV;   /* swipe down from the top edge: the quick panel */
                } else if (depth_ > 1 && ((dx0 < 70 && ddx > 140) || (dx0 > W - 70 && ddx < -140)) && abs(ddx) > 2 * abs(ddy)) {
                    volpanel_ = 0; pop(); p = P_NAV;   /* swipe in from either side edge: back */
                } else if (dy0 > H - (sb_on() ? SB_H : 0) - 90 && ddy < -150 && -ddy > 2 * abs(ddx)) {
                    open_home_sheet(); p = P_UPDATE;   /* swipe up from the bottom edge: where to? */
                } else if (abs(ddx) > 140 && abs(ddx) > 2 * abs(ddy)) {
                    /* horizontal swipe: page through lists, change track on Now Playing */
                    if (TOP.v == V_NOW) { ipcf(ddx < 0 ? "NEXT" : "PREV"); status_refresh(); p = P_UPDATE; }
                    else { page_turn(ddx < 0 ? 1 : -1); p = P_NAV; }
                } else if (ddy > 200 && ddy > 2 * abs(ddx) && (TOP.v == V_NOW || TOP.v == V_QUEUE)) {
                    pop(); p = P_NAV;
                } else if (abs(ddx) < 40 && abs(ddy) < 40) {
                    Hit *h = hit_at(dx0, dy0);
                    if (h) p = act(h, e->x);
                }
                if (kb_alt_[0] && !long_fired && p == (enum Present)-1) { kb_alt_[0] = 0; p = P_FAST; }   /* a tap beside the accents */
                if (have_pressed) screen_mark_dirty(on_screen(pressed.r));
                have_pressed = 0;
                if (p == (enum Present)-1 && pending == (enum Present)-1) p = P_UPDATE; /* undo feedback */
                if (p != (enum Present)-1) pending = p;
            }
        }
        if (quit_) break;
        if (down && !long_checked && !moved_far && !sleeping_ && sheet_.kind == SH_NONE && (TOP.v != V_KEYBOARD || key.act == A_KEY) &&
            now_ms() - down_at > (key.act == A_KEY ? 420 : 550)) {
            long_checked = 1;
            Hit *h = key.act == A_KEY ? &key : hit_at(dx0, dy0);
            if (key.act == A_KEY && key.arg == KC_DEL) {
                long_fired = 1;
                repeat_at = now_ms();
            } else if (key.act == A_KEY ? kb_hold(h) : h && long_press(h)) {
                long_fired = 1;
                if (have_pressed) screen_mark_dirty(on_screen(pressed.r));
                have_pressed = 0;
                pending = key.act == A_KEY ? P_FAST : P_UPDATE;
            }
        }
        if (repeat_at > 0 && down && now_ms() >= repeat_at) {   /* letters first, then whole words */
            if (kb_delete(++repeats > 12)) { kb_changed(); pending = P_FAST; }
            repeat_at = now_ms() + (repeats > 12 ? 320 : 110);
        }
        if (toast_[0] && now_ms() >= toast_until) {
            toast_[0] = 0;
            if (pending == (enum Present)-1) pending = P_UPDATE;
        }
        if (pending != (enum Present)-1) {
            show(pending);
            status_signature(sig, sizeof sig);
        }

        if (volpanel_ && now_ms() - volpanel_at > 6000) {
            volpanel_ = 0;
            show(P_UPDATE);
            status_signature(sig, sizeof sig);
        }
        if (now_ms() >= next_tick) {
            status_refresh();
            power_tick();
            sound_follow();
            if (TOP.v == V_PANEL && !sleeping_ && now_ms() - pn_refreshed_ > 2500) panel_refresh();
            if (!sleeping_ && bt_sheet_tick()) { show(P_UPDATE); status_signature(sig, sizeof sig); }
            if (!sleeping_ && home_tick()) { show(P_UPDATE); status_signature(sig, sizeof sig); }
            if (!sleeping_ && sb_on()) {   /* the strip's clock: one quiet redraw a minute */
                static long shown_min = -1;
                long m = (long)(time(NULL) / 60);
                if (shown_min >= 0 && m != shown_min) { show(P_UPDATE); status_signature(sig, sizeof sig); }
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
            if (!sleeping_ && lookup_poll()) force = 1;
            if (!sleeping_ && lib_reload_if_dirty()) force = 1;
            status_signature(nsig, sizeof nsig);
            if (force || strcmp(nsig, sig)) {
                show(sleeping_ ? P_NAV : P_UPDATE);
                strcpy(sig, nsig);
            }
            int fast = !sleeping_ && ((TOP.v == V_NOW && (S.fetch >= 0 || (S.st == ST_PLAYING && cfg.progress_rate == PROGRESS_SECOND))) ||
                                     TOP.v == V_UPLOAD || TOP.v == V_SERVERS || TOP.v == V_SRV_ADD || on_server_page() || TOP.v == V_PANEL || online_busy() ||
                                     listen_busy() || lookup_waiting() || (TOP.v == V_NOW && S.live == 2));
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
                    status_signature(sig, sizeof sig);
                }
            }
            if (suspend_in() <= 0) {
                if (power_busy()) slept_at_ = now_ms() + 20000;
                else power_release();
            }
            next_tick = now_ms() + next_look(fast);
            if (redraw_at_) next_tick = MIN(next_tick, redraw_at_ + 10);
        }
    }

    logmsg("ui closing");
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
    return 0;
}

/* ===================================================================== */
/* Host build: render every screen to PNG for review without a device.     */
/* ===================================================================== */
#ifdef SLEEVE_HOST
static void snap(const char *dir, const char *name)
{
    char p[600];
    if (getenv("SLEEVE_SNAP_SB")) cfg.status_bar = 1;   /* every screen again, under the status bar */
    render();
    gfx_present(P_FLASH);
    snprintf(p, sizeof p, "%s/%s.png", dir, name);
    gfx_snapshot(p);
    printf("wrote %s\n", p);
}

/* The Library tile: a record half out of its sleeve, the name underneath. */
static int make_icon(const char *png)
{
    int w = 400, h = 600;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    cairo_t *cr = cairo_create(s);
    gray(cr, 0xff); cairo_paint(cr);
    double cs = 280, x = 22, y = 70;
    cairo_save(cr);
    cairo_translate(cr, x + cs * 0.36, y + 12);
    cairo_scale(cr, (cs - 24) / 760.0, (cs - 24) / 760.0);
    cairo_set_source_surface(cr, vinyl(), 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_set_source_surface(cr, art_drawn(5, "Sleeve", "Music", (int)cs, 0), x, y);
    cairo_paint(cr);
    gray(cr, 0); cairo_set_line_width(cr, 4);
    cairo_rectangle(cr, x + 2, y + 2, cs - 4, cs - 4); cairo_stroke(cr);
    Style big = { F_DISPLAY_IT, 112, -0.01, 0 }, sub = { F_INTER_MED, 26, 0.3, 0 };
    text(cr, &big, w / 2.0, 480, CENTER, w - 40, "Sleeve");
    gray(cr, 0x44);
    text(cr, &sub, w / 2.0, 540, CENTER, w - 40, "MUSIC PLAYER");
    cairo_destroy(cr);
    cairo_surface_write_to_png(s, png);
    cairo_surface_destroy(s);
    printf("wrote %s\n", png);
    return 0;
}

int ui_snapshot(const char *out)
{
    char fonts[600];
    snprintf(fonts, sizeof fonts, "%s/../assets/fonts", out);
    if (screen_open() || fonts_load(getenv("SLEEVE_FONTS") ? getenv("SLEEVE_FONTS") : fonts)) return 1;
    if (getenv("SLEEVE_ICON")) return make_icon(getenv("SLEEVE_ICON"));
    settings_load();
    apply_display();
    lib_gen_++;
    lib = library_load(NULL, NULL);
    folders_build();
    if (!lib->ntracks) { depth_ = 0; push(V_EMPTY, 0); snap(out, "empty"); return 0; }
    Album *al = &lib->albums[0];
    Track *t = &lib->tracks[al->tracks[0]];
    S = (Status){ .ok = 1, .st = ST_PLAYING, .cur = 0, .n = al->ntracks, .pos = 102, .dur = t->dur > 0 ? t->dur : 185,
                  .vol = 70, .speed = 100, .shuf = 0, .rep = 0, .qv = 1, .fetch = -1 };
    if (S.pos > S.dur) S.pos = S.dur * 0.55;
    snprintf(S.bt, sizeof S.bt, "Studio Headphones");
    snprintf(S.path, sizeof S.path, "%s", t->path);
    snprintf(ctx_kind, sizeof ctx_kind, "ALBUM");
    snprintf(ctx_name, sizeof ctx_name, "%s", al->title);
    order_ = al->tracks; norder_ = al->ntracks; order_qv = S.qv;

    static const char *tabs[] = { "library-albums", "library-artists", "library-songs", "library-playlists" };
    for (int i = 0; i < 4; i++) { depth_ = 0; push(V_LIBRARY, 0); tab_ = i; snap(out, tabs[i]); }
    depth_ = 0; push(V_LIBRARY, 0); push(V_ALBUM, 0); snap(out, "album");
    depth_ = 0; push(V_LIBRARY, 0); push(V_ARTIST, 0); snap(out, "artist");
    int own_pl = 0;   /* the first one made here, after Favourites and the automatic ones */
    for (int i = lib->nplaylists - 1; i > 0; i--) if (PLAYLIST_OWN(&lib->playlists[i])) own_pl = i;
    if (own_pl) { depth_ = 0; push(V_LIBRARY, 0); push(V_PLAYLIST, own_pl); snap(out, "playlist"); }
    for (int i = 1; i < 4; i++) { char nm[32]; snprintf(nm, sizeof nm, "playlist-auto%d", i); depth_ = 0; push(V_LIBRARY, 0); push(V_PLAYLIST, i); snap(out, nm); }
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); snap(out, "now");
    S.shuf = 1; S.rep = 2; S.st = ST_PAUSED; S.bt[0] = 0; volpanel_ = 1; snap(out, "now-volume");
    volpanel_ = 0; S.shuf = 0; S.rep = 0; S.st = ST_PLAYING;
    push(V_QUEUE, 0); snap(out, "queue");
    sleeping_ = 1; snap(out, "sleep"); sleeping_ = 0;

    /* new in 0.2 */
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 4; snap(out, "library-folders");
    push(V_FOLDER, folder_of(MUSIC_DIR "/Erik Satie")); snap(out, "folder");
    Hit h = { { 0 }, A_PLAY_SONG, 3, 1 };
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 2;
    long_press(&h); snap(out, "sheet-song");
    sheet_act(2); snap(out, "sheet-playlists");
    sheet_close();
    Hit hp = { { 0 }, A_OPEN_PLAYLIST, own_pl, 1 };
    long_press(&hp); snap(out, "sheet-playlist"); sheet_close();
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0);
    S.fetch = 300; snprintf(S.fnote, sizeof S.fnote, "Studio Mac: Cutting out the non-music parts");
    snap(out, "now-helper"); S.fetch = -1; S.fnote[0] = 0;
    S.sleep = 1380; snap(out, "now-sleep");
    open_sleep_sheet(); snap(out, "sheet-sleep"); sheet_close();
    kb_ntracks = 1; snprintf(kb_text, sizeof kb_text, "Rainy evening"); kb_shift = 0;
    push(V_KEYBOARD, 0); snap(out, "keyboard"); pop();
    srch_kb = 1; srch_text[0] = 0; search_run(); push(V_SEARCH, 0); snap(out, "search-empty");
    snprintf(srch_text, sizeof srch_text, "gn"); search_run(); snap(out, "search-typing");
    snprintf(srch_text, sizeof srch_text, "debussy"); search_run(); srch_kb = 0; snap(out, "search-results");
    snprintf(srch_text, sizeof srch_text, "zzq"); search_run(); srch_kb = 1; snap(out, "search-none"); pop();
    push(V_SEARCH, 0); srch_kb = 1; srch_text[0] = 0; kb_press('r', 0); kb_press('e', 0);
    for (int i = 0; i < nhits; i++) if (hits[i].act == A_KEY && hits[i].arg == 'e') { Hit e = hits[i]; kb_hold(&e); break; }
    snap(out, "kb-accents"); kb_alt_[0] = 0;
    kb_press(KC_SHIFT, 0); kb_press(KC_SHIFT, 0); snap(out, "kb-caps");
    kb_shift = 0; kb_sym = 1; snap(out, "kb-symbols"); kb_sym = 0;
    for (const char *p = "quiem in d minor the berlin philharmonic 1961"; *p; p++) kb_press(*p, 0);
    snap(out, "kb-long"); kb_caret_to(300); snap(out, "kb-caret"); pop();
    net_have_ = 1;   /* the offer to search the internet, drawn without a helper */
    snprintf(srch_text, sizeof srch_text, "clair"); search_run(); srch_kb = 0; push(V_SEARCH, 0); snap(out, "search-net-row"); pop();
    net_have_ = -1;
    if (!online_helper(NULL)) {   /* phase 2: internet search and radio, against a running helper */
        OnlineStatus os;
        depth_ = 0; push(V_LIBRARY, 0);
        snprintf(srch_text, sizeof srch_text, "daft punk"); net_have_ = -1; srch_kb = 0; search_run(); push(V_SEARCH, 0);
        snap(out, "search-net-offer");
        snprintf(net_q_, sizeof net_q_, "%s", srch_text);
        online_start(ON_SEARCH, NULL, srch_text, srch_text);
        snap(out, "search-net-busy");
        do { usleep(200000); online_status(&os); } while (os.busy);
        online_poll(); snap(out, "search-net-results");
        net_radio_wanted_ = 1;
        online_start(ON_RADIO, "", "Daft Punk Get Lucky", "Get Lucky");
        do { usleep(200000); online_status(&os); } while (os.busy);
        online_poll(); push(V_QUEUE, 0); load_order(); snap(out, "radio-queue");
        al = &lib->albums[0];   /* the library was loaded again */
        t = &lib->tracks[al->tracks[0]];
        (void)t;
    }
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RECENT; snap(out, "library-recent");
    push(V_NOW, 0); lyrics_on_ = 1; snap(out, "now-lyrics"); lyrics_on_ = 0; snap(out, "now-lyrics-off"); pop();
    push(V_SETTINGS, 0); open_servers(); snap(out, "servers"); snap_servers(out);
    open_add_server(); snprintf(add_text_[0], sizeof add_text_[0], "192.168.0.20:8096"); snprintf(add_text_[1], sizeof add_text_[1], "sam");
    snprintf(add_text_[2], sizeof add_text_[2], "hunter2"); add_field_ = 2; kb_sym = 1; snap(out, "srv-add");
    kb_sym = 0; add_type_ = SRV_PLEX; snap(out, "srv-add-plex");
    /* Sleeve Helper: find, type an address, type the code */
    {
        Browse *b;
        browse_lock(&b);
        b->nfound = remote_helper_discover(b->found, MAX_FOUND, 1500);
        browse_unlock();
    }
    add_type_ = SRV_HELPER; hlp_step_ = 0; snap(out, "helper-find");
    hlp_step_ = 1; snprintf(add_text_[0], sizeof add_text_[0], "192.168.0.20:4540"); add_field_ = 0; kb_sym = 0; snap(out, "helper-address");
    hlp_step_ = 2; snprintf(hlp_name_, sizeof hlp_name_, "Studio Mac"); snprintf(hlp_code_, sizeof hlp_code_, "482"); snap(out, "helper-code");
    {
        Browse *b;
        browse_lock(&b);
        snprintf(b->link.code, sizeof b->link.code, "BSDD-RBGM");
        snprintf(b->link.page, sizeof b->link.page, "https://music.example.com/link");
        snprintf(b->link.open, sizeof b->link.open, "https://music.example.com/link?code=BSDD-RBGM");
        b->kind = RQ_LINK; b->busy = 1;
        browse_unlock();
        hlp_step_ = 5; snap(out, "helper-link");
        cfg.theme = THEME_DARK; apply_display(); snap(out, "helper-link-dark"); cfg.theme = THEME_LIGHT; apply_display();
        browse_lock(&b); b->busy = 0; snprintf(b->err, sizeof b->err, "The code expired"); browse_unlock();
        snap(out, "helper-link-expired");
        browse_lock(&b); b->kind = RQ_FIND; snprintf(b->err, sizeof b->err, "That address needs https"); browse_unlock();
        hlp_step_ = 1; snap(out, "helper-address-error");
        browse_lock(&b); b->kind = RQ_NONE; b->err[0] = 0; browse_unlock();
        wifi_ok_ = 0; depth_--; snap(out, "servers-offline"); depth_++; wifi_ok_ = 1;
    }
    hlp_step_ = 0; hlp_code_[0] = 0; kb_sym = 0; add_type_ = SRV_JELLYFIN; pop(); pop();
    for (int a = 0; a < lib->nalbums; a++) if (lib->albums[a].remote && lib->albums[a].art_path) { push(V_ALBUM, a); snap(out, "album-remote"); pop(); break; }
    open_upload(); snap(out, "upload"); pop(); pop();
    /* new in 0.4 */
    static const char *pgs[] = { 0, "set-library", "set-sound", "set-playback", "set-display", "set-add", "set-storage", "set-spotify", "set-scrobble",
                                 "set-about" };
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT); snap(out, "settings");
    cfg.bass = 4; cfg.eq[3] = -2; cfg.balance = -3;
    for (int pg = 1; pg < NPAGES; pg++) { open_settings_page(pg); snap(out, pgs[pg]); pop(); }
    cfg.bass = cfg.eq[3] = cfg.balance = 0;
    depth_ = 0; push(V_LIBRARY, 0); push(V_SETTINGS, PG_ROOT); open_settings_page(PG_DISPLAY); open_choice(SET_TIMEOUT); snap(out, "choice"); sheet_close();
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_GENRES; snap(out, "library-genres");
    if (lib->ngenres) { push(V_GENRE, 0); snap(out, "genre"); }
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; open_choice(CH_SORT + TAB_ALBUMS); snap(out, "sort-sheet");
    sheet_act(2); snap(out, "albums-newest"); sort_[TAB_ALBUMS] = 0; ord_gen_ = -1;
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); open_bt_sheet(); snap(out, "bt-sheet"); sheet_close();
    sleep_soft_ = 1; sleeping_ = 1; snap(out, "sleep-soft"); sleeping_ = 0; sleep_soft_ = 0;
    cfg.status_bar = 1; depth_ = 0; push(V_LIBRARY, 0); snap(out, "statusbar-library");
    push(V_ALBUM, 0); open_home_sheet(); snap(out, "home-sheet"); sheet_close();
    push(V_NOW, 0); S.st = ST_PLAYING; snap(out, "statusbar-now"); cfg.status_bar = 0;
    depth_ = 0; push(V_LIBRARY, 0); open_panel(); snap(out, "panel"); push(V_PANEL, 1); snap(out, "panel-bt");
    depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); open_panel(); snap(out, "panel-now");
    depth_ = 0; push(V_LIBRARY, 0); push(V_INFO, al->tracks[0]); snap(out, "info");
    for (int i = 0; i < lib->ntracks; i++) if (lib->tracks[i].ralbum) { push(V_INFO, i); snap(out, "info-remote"); pop(); break; }
    cfg.theme = THEME_DARK; cfg.text_large = 1; apply_display();
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 0; snap(out, "dark-library"); push(V_NOW, 0); snap(out, "dark-now");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = 2; snap(out, "large-songs");
    cfg.theme = THEME_LIGHT; cfg.text_large = 0; apply_display();
    toast("Added to Evening"); depth_ = 0; push(V_LIBRARY, 0); tab_ = 3; snap(out, "toast");
    depth_ = 0; push(V_EMPTY, 0); snap(out, "empty");

    /* new in 0.5: podcasts and radio (sample data in the test folder) */
    toast_[0] = 0;
    cfg.tabs = (1u << NTAB_KINDS) - 1 & ~(1u << TAB_GENRES);
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_PODCASTS; snap(out, "library-podcasts");
    tab_ = TAB_RADIO; snap(out, "library-radio");
    feeds_reload();
    eps_reload(nfeeds_ ? feeds_[0].key : "");
    if (nfeeds_) { open_show(feeds_[0].key); snap(out, "podcast-show"); }
    {
        PodStatus *ps;
        pod_status_lock(&ps);
        static PodHit ph[] = { { "The Daily", "The New York Times", "https://feeds.simplecast.com/54nAGcIl", "News", 2500 },
                               { "Radiolab", "WNYC Studios", "https://feeds.simplecast.com/EmVW7VGp", "Science", 600 },
                               { "99% Invisible", "Roman Mars", "https://feeds.simplecast.com/BqbsxVfO", "Design", 600 },
                               { "In Our Time", "BBC Radio 4", "https://podcasts.files.bbci.co.uk/b006qykl.rss", "History", 1000 } };
        ps->hits = ph;
        ps->nhits = (int)ARRAY_LEN(ph);
        pod_status_unlock();
        RadioStatus *rs;
        radio_status_lock(&rs);
        static Station rh[] = { { "Radio Swiss Jazz", "http://stream.srg-ssr.ch/m/rsj/mp3_128", "", "jazz,smooth jazz", "CH", "MP3", "", 128 },
                                { "FIP", "https://icecast.radiofrance.fr/fip-hifi.aac", "", "eclectic,jazz", "FR", "AAC", "", 192 },
                                { "SomaFM Groove Salad", "https://ice1.somafm.com/groovesalad-128-mp3", "", "ambient,chillout", "US", "MP3", "", 128 },
                                { "BBC World Service", "http://stream.live.vc.bbcmedia.co.uk/bbc_world_service", "", "news,talk", "GB", "MP3", "", 56 } };
        rs->hits = rh;
        rs->nhits = (int)ARRAY_LEN(rh);
        radio_status_unlock();
        depth_ = 0; push(V_LIBRARY, 0); find_text_[0] = 0; find_kb_ = 0; push(V_POD_FIND, 0); snap(out, "podcast-find");
        snprintf(find_text_, sizeof find_text_, "history"); find_kb_ = 1; snap(out, "podcast-find-kb");
        depth_ = 0; push(V_LIBRARY, 0); find_text_[0] = 0; find_kb_ = 0; rchip_ = 1; push(V_RAD_FIND, 0); snap(out, "radio-find");
        pod_status_lock(&ps); ps->hits = NULL; ps->nhits = 0; pod_status_unlock();
        radio_status_lock(&rs); rs->hits = NULL; rs->nhits = 0; radio_status_unlock();
    }
    stations_reload();
    memset(&S, 0, sizeof S);
    S.ok = 1; S.st = ST_PLAYING; S.n = 3; S.fetch = -1; S.live = 1;
    snprintf(S.path, sizeof S.path, "%s", nstations_ ? stations_[0].url : "http://stream.example.com/live");
    snprintf(S.ltitle, sizeof S.ltitle, "Miles Davis - So What");
    snprintf(ctx_kind, sizeof ctx_kind, "RADIO"); snprintf(ctx_name, sizeof ctx_name, "Your stations");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RADIO; snap(out, "library-radio-playing");
    push(V_NOW, 0); snap(out, "now-radio");
    S.live = 2; S.ltitle[0] = 0; snap(out, "now-radio-connecting");
    if (nfeeds_ && neps_) {
        S.live = 0;
        pod_path(feeds_[0].key, eps_[0].id, S.path, sizeof S.path);
        S.pos = 754; S.dur = 2890;
        snprintf(ctx_kind, sizeof ctx_kind, "PODCAST"); snprintf(ctx_name, sizeof ctx_name, "%s", feeds_[0].title);
        snap(out, "now-podcast");
        S.speed = cfg.pod_speed = 125; open_choice(SET_POD_SPEED); snap(out, "speed-sheet"); sheet_close(); snap(out, "now-podcast-fast");
        S.sleep = 1800; snap(out, "now-podcast-sleep"); S.sleep = 0;
        int m = MIN(neps_, 6);
        order_ = xcalloc(m, sizeof(int)); order_path_ = xcalloc(m, sizeof(char *)); norder_ = m; order_qv = S.qv;
        for (int i = 0; i < m; i++) {
            char p[64];
            pod_path(feeds_[0].key, eps_[i].id, p, sizeof p);
            order_[i] = -1; order_path_[i] = xstrdup(p);
        }
        push(V_QUEUE, 0); snap(out, "queue-podcast"); pop();
        S.speed = cfg.pod_speed = 100;
        S.fetch = 42; S.pos = 0; S.dur = 0; snap(out, "now-podcast-downloading"); S.fetch = -1;
        sleeping_ = 1; snap(out, "sleep-podcast"); sleeping_ = 0;
    }
    /* bookmarks, headphone sounds, lookup: 0.6 */
    for (int i = 0; i < lib->ntracks; i++) {
        if (!is_book(&lib->tracks[i])) continue;
        const Track *bk = &lib->tracks[i];
        memset(&S, 0, sizeof S);
        S.ok = 1; S.st = ST_PLAYING; S.fetch = -1; S.speed = 100; S.vol = 60; S.pos = 754; S.dur = bk->dur;
        snprintf(S.path, sizeof S.path, "%s", bk->path);
        snprintf(S.bt, sizeof S.bt, "Studio Headphones");
        snprintf(ctx_kind, sizeof ctx_kind, "ALBUM"); snprintf(ctx_name, sizeof ctx_name, "%s", lib->albums[bk->alb].title);
        depth_ = 0; push(V_LIBRARY, 0); push(V_NOW, 0); snap(out, "now-book");
        open_marks(0); snap(out, "marks");
        mark_new_pos_ = 754; kb_text[0] = 0; push(V_KEYBOARD, KB_MARK); snap(out, "mark-new"); pop();
        Hit hm = { { 0 }, A_MARK, 0, 1 };
        if (nmarks_ && long_press(&hm)) { snap(out, "mark-sheet"); sheet_close(); }
        TOP.id = 1; snap(out, "marks-all");
        depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_RECENT; snap(out, "recent-marks");
        snprintf(S.sdev, sizeof S.sdev, "%s", S.bt);
        open_settings_page(PG_SOUND); TOP.page = 1; snap(out, "set-sound-2");
        TOP.page = 0; open_choice(SET_PRESET); snap(out, "preset-sheet"); sheet_close();
        depth_ = 0; push(V_LIBRARY, 0); open_settings_page(PG_LIBRARY); TOP.page = 1; snap(out, "set-library-2");
        break;
    }
    for (int i = 0; i < lib->nalbums; i++)
        if (cover_wanted(&lib->albums[i])) {
            Hit ha = { { 0 }, A_OPEN_ALBUM, i, 1 };
            depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; long_press(&ha); snap(out, "sheet-album-nocover"); sheet_close();
            break;
        }
    /* Spotify Connect */
    memset(&S, 0, sizeof S);
    S.ok = 1; S.st = ST_PLAYING; S.fetch = -1; S.speed = 100; S.spot = CONNECT_ONLINE; S.pos = 83; S.dur = 241; S.vol = 60;
    snprintf(S.path, sizeof S.path, "spotify:track:0000000000000000000000");
    snprintf(S.title, sizeof S.title, "Harbour Lights"); snprintf(S.artist, sizeof S.artist, "The Test Band");
    snprintf(S.salbum, sizeof S.salbum, "Sample Album"); snprintf(S.lname, sizeof S.lname, "Phone");
    snprintf(S.suser, sizeof S.suser, "listener");
    depth_ = 0; push(V_LIBRARY, 0); tab_ = TAB_ALBUMS; snap(out, "library-spotify"); push(V_NOW, 0); snap(out, "now-spotify");
    cfg.spotify = 1; open_settings_page(PG_SPOTIFY); snap(out, "set-spotify-on"); cfg.spotify = 0;
    return 0;
}
#endif
