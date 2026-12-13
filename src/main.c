#include "common.h"
#include "library.h"

#include "gfx.h"
#include "decode.h"
#include "upload.h"
#include "remote.h"
#include "podcast.h"
#include "radio.h"
#include "scrobble.h"
#include "stream.h"
#include "backup.h"
#include <limits.h>
#include <signal.h>
#include <math.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int try_connect(void)
{
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
    if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) return s;
    close(s);
    return -1;
}

/* sleeve ctl <COMMAND...>: send one command to the daemon, starting it
 * first if needed (it picks up the last queue), except for STATUS/QUIT. */
static int ctl_main(int argc, char **argv)
{
    char cmd[1024] = "";
    for (int i = 1; i < argc; i++) {
        strncat(cmd, argv[i], sizeof cmd - strlen(cmd) - 2);
        if (i + 1 < argc) strcat(cmd, " ");
    }
    strcat(cmd, "\n");
    int s = try_connect();
    if (s < 0 && argc > 1 && strcmp(argv[1], "STATUS") && strcmp(argv[1], "QUIT")) {
        pid_t p = fork();
        if (p == 0) {
            setsid();
            if (fork() == 0) {
                int nul = open("/dev/null", O_RDWR);
                dup2(nul, 0); dup2(nul, 1); dup2(nul, 2);
                exec_daemon();
            }
            _exit(0);
        }
        if (p > 0) waitpid(p, NULL, 0);
        for (int i = 0; i < 40 && s < 0; i++) { usleep(100000); s = try_connect(); }
    }
    if (s < 0) { fprintf(stderr, "daemon not running\n"); return 1; }
    if (write(s, cmd, strlen(cmd)) < 0) return 1;
    char r[4096];
    struct pollfd pf = { s, POLLIN, 0 };
    if (poll(&pf, 1, 3000) > 0) {
        ssize_t n = read(s, r, sizeof r - 1);
        if (n > 0) { r[n] = 0; fputs(r, stdout); }
    }
    close(s);
    return 0;
}

static int scan_main(void)
{
    Library *lib = library_load(NULL, NULL);
    printf("%d tracks, %d albums, %d artists, %d playlists\n", lib->ntracks, lib->nalbums, lib->nartists,
           lib->nplaylists - 4);
    for (int a = 0; a < lib->nalbums; a++) {
        Album *al = &lib->albums[a];
        printf("  %s / %s (%d) %d tracks, %.0f s, art: %s\n", al->artist, al->title, al->year, al->ntracks, al->dur,
               al->art_path ? al->art_path : "drawn");
        for (int k = 0; k < al->ntracks; k++) {
            Track *t = &lib->tracks[al->tracks[k]];
            printf("    %2d. %s  [%.1f s]\n", t->track, track_title(t), t->dur);
        }
    }
    library_free(lib);
    return 0;
}

/* sleeve genres [-v]: each genre with its track count (-v: and the tracks) */
static int genres_main(int verbose)
{
    Library *lib = library_load(NULL, NULL);
    printf("%d genres\n", lib->ngenres);
    for (int g = 0; g < lib->ngenres; g++) {
        Genre *ge = &lib->genres[g];
        printf("  %s: %d\n", ge->name, ge->ntracks);
        for (int k = 0; verbose && k < ge->ntracks; k++) {
            Track *t = &lib->tracks[ge->tracks[k]];
            printf("    %s / %s / %d-%02d %s\n", lib->albums[t->alb].artist, lib->albums[t->alb].title, t->disc, t->track,
                   track_title(t));
        }
    }
    library_free(lib);
    return 0;
}

/* sleeve probe <file>: tags, length, full decode and a seek, for testing codecs */
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static int probe_main(const char *path)
{
    TagInfo ti;
    if (tags_read(path, &ti)) { printf("cannot read %s\n", path); return 1; }
    uint8_t *art = NULL; size_t artlen = 0;
    tags_art(path, &art, &artlen);
    printf("title=%s artist=%s album=%s track=%d year=%d genre=%s tagdur=%.2f art=%zu\n",
           ti.title, ti.artist, ti.album, ti.track, ti.year, ti.genre, ti.dur, artlen);
    free(art);
    char *ly = tags_lyrics(path);
    if (ly) { printf("lyrics: %.60s\n", ly); free(ly); }
    if (ti.has_rg) printf("replaygain track=%.2f album=%.2f tpeak=%.3f apeak=%.3f\n", ti.rg_track, ti.rg_album, ti.rg_tpeak, ti.rg_apeak);
    double t0 = now_s();
    Decoder *d = decoder_open(path);
    if (!d) { printf("decode: cannot open\n"); return 1; }
    double len = decoder_length(d);
    static int16_t pcm[4096 * OUT_CH];
    long total = 0, n;
    double sq = 0;
    while ((n = decoder_read(d, pcm, 4096)) > 0) {
        for (long i = 0; i < n * OUT_CH; i++) sq += (double)pcm[i] * pcm[i];
        total += n;
    }
    double t1 = now_s();
    printf("length=%.2f decoded=%.2f rms=%.0f speed=%.0fx\n", len, (double)total / OUT_RATE,
           total ? sqrt(sq / (total * OUT_CH)) : 0, (double)total / OUT_RATE / (t1 - t0));
    if (len > 4) {
        double at = len / 2;
        if (decoder_seek(d, at)) { printf("seek failed\n"); decoder_close(d); return 1; }
        long rest = 0;
        while ((n = decoder_read(d, pcm, 4096)) > 0) rest += n;
        printf("seek to %.2f -> %.2f left (expect %.2f)\n", at, (double)rest / OUT_RATE, len - at);
    }
    decoder_close(d);
    return n < 0;
}

/* sleeve upload [port] [nocode]: the Wi-Fi upload server alone, for testing */
static volatile sig_atomic_t up_quit;
static void up_sig(int s) { (void)s; up_quit = 1; }
static int upload_main(int argc, char **argv)
{
    int port = argc > 2 ? atoi(argv[2]) : 8080;
    if (upload_start(port, !(argc > 3 && !strcmp(argv[3], "nocode")))) return 1;
    UploadStatus u;
    upload_status(&u);
    printf("http://%s:%d code=%s\n", u.ip, u.port, u.code[0] ? u.code : "(none)");
    fflush(stdout);
    signal(SIGINT, up_sig);
    signal(SIGTERM, up_sig);
    while (!up_quit) usleep(200000);
    upload_stop();
    return 0;
}

/* sleeve remote ...: the media server client alone, for testing.
 *   login <jellyfin|emby|subsonic> <url> <user> <password>
 *   plex                     (prints a code for plex.tv/link, waits)
 *   albums <n> [query] [offset]
 *   tracks <n> <album id>
 *   get <n> <album id>       (downloads the album, waits)
 *   find                     (Sleeve Helpers on the Wi-Fi)
 *   pair <url> <code>        (connects a Sleeve Helper)
 *   connect <address>        (a helper on the internet: shows a code, waits for a yes)
 *   local                    (starts the on-Kindle helper and pairs with it)
 *   local-stop               (stops the on-Kindle helper)
 *   search <words>           (internet search through the first helper)
 *   radio <words>            (song radio through the first helper)
 *   sync <n>                 (syncs server n)
 *   fetch <n> <song id>      (fetches one server song into the cache)
 *   playlist <n> <id>        (downloads a server playlist, waits) */
static int remote_main(int argc, char **argv)
{
    Server sv[MAX_SERVERS];
    int ns = servers_load(sv, MAX_SERVERS);
    char err[200] = "";
    const char *cmd = argc > 2 ? argv[2] : "";
    if (!strcmp(cmd, "login") && argc > 6) {
        Server s = { .type = -1 };
        s.type = !strcasecmp(argv[3], "jellyfin") ? SRV_JELLYFIN : !strcasecmp(argv[3], "emby") ? SRV_EMBY : !strcasecmp(argv[3], "subsonic") ? SRV_SUBSONIC : -1;
        if (s.type < 0 || s.type == SRV_PLEX) { fprintf(stderr, "type?\n"); return 2; }
        snprintf(s.url, sizeof s.url, "%s", argv[4]);
        snprintf(s.user, sizeof s.user, "%s", argv[5]);
        if (remote_login(&s, argv[6], err, sizeof err)) { fprintf(stderr, "login: %s\n", err); return 1; }
        if (ns < MAX_SERVERS) sv[ns++] = s;
        servers_save(sv, ns);
        printf("signed in to %s (%s) as server %d\n", s.name, s.url, ns - 1);
        return 0;
    }
    if (!strcmp(cmd, "find")) {
        HelperFound f[MAX_FOUND];
        int n = remote_helper_discover(f, MAX_FOUND, 2500);
        for (int k = 0; k < n; k++) printf("%s\t%s\t%s\n", f[k].url, f[k].name, f[k].version);
        if (!n) printf("no helper answered\n");
        return 0;
    }
    if (!strcmp(cmd, "local")) {   /* Sleeve Helper on this Kindle: start it and pair */
        Server s;
        if (local_helper_pair(&s, err, sizeof err)) { fprintf(stderr, "local: %s\n", err); return 1; }
        if (ns < MAX_SERVERS) sv[ns++] = s;
        servers_save(sv, ns);
        printf("paired with %s (%s) as server %d\n", s.name, s.url, ns - 1);
        return 0;
    }
    if (!strcmp(cmd, "local-stop")) { local_helper_stop(); return 0; }
    if ((!strcmp(cmd, "search") || !strcmp(cmd, "radio")) && argc > 3) {   /* through the first helper */
        int radio = !strcmp(cmd, "radio");
        online_start(radio ? ON_RADIO : ON_SEARCH, NULL, argv[3], argv[3]);
        OnlineStatus os;
        do { usleep(300000); online_status(&os); } while (os.busy);
        if (!os.ok) { fprintf(stderr, "%s: %s\n", cmd, os.err); return 1; }
        static char paths[50][300];
        int n = online_results(paths, 50);
        for (int k = 0; k < n; k++) printf("%s\n", paths[k]);
        return 0;
    }
    if (!strcmp(cmd, "pair") && argc > 4) {
        Server s;
        if (remote_helper_pair(argv[3], argv[4], &s, err, sizeof err)) { fprintf(stderr, "pair: %s\n", err); return 1; }
        if (ns < MAX_SERVERS) sv[ns++] = s;
        servers_save(sv, ns);
        printf("paired with %s (%s) as server %d\n", s.name, s.url, ns - 1);
        return 0;
    }
    if (!strcmp(cmd, "connect") && argc > 3) {
        HelperFound h;
        LinkCode c;
        Server s;
        if (remote_helper_find(argv[3], &h, err, sizeof err)) { fprintf(stderr, "connect: %s\n", err); return 1; }
        if (!h.link) { printf("%s (%s) uses a code: sleeve remote pair %s <code>\n", h.name, h.url, h.url); return 0; }
        if (remote_helper_link_start(&h, &c, err, sizeof err)) { fprintf(stderr, "connect: %s\n", err); return 1; }
        printf("%s\n%s\n", c.code, c.open);
        fflush(stdout);
        int rc = 0;
        while (!rc) { sleep((unsigned)c.interval); rc = remote_helper_link_poll(&h, &c, &s, err, sizeof err); }
        if (rc < 0) { fprintf(stderr, "connect: %s\n", err); return 1; }
        if (ns < MAX_SERVERS) sv[ns++] = s;
        servers_save(sv, ns);
        printf("connected to %s (%s) as server %d\n", s.name, s.url, ns - 1);
        return 0;
    }
    if (!strcmp(cmd, "plex")) {
        char code[16];
        long long id;
        if (remote_plex_pin(code, sizeof code, &id, err, sizeof err)) { fprintf(stderr, "plex: %s\n", err); return 1; }
        printf("go to plex.tv/link and type %s\n", code);
        fflush(stdout);
        Server s;
        for (int i = 0; i < 150; i++) {
            sleep(2);
            int c = remote_plex_claim(id, &s, err, sizeof err);
            if (c < 0) { fprintf(stderr, "plex: %s\n", err); return 1; }
            if (c == 1) {
                if (ns < MAX_SERVERS) sv[ns++] = s;
                servers_save(sv, ns);
                printf("linked %s at %s\n", s.name, s.url);
                return 0;
            }
        }
        return 1;
    }
    int i = argc > 3 ? atoi(argv[3]) : 0;
    if (i < 0 || i >= ns) { fprintf(stderr, "no server %d (have %d)\n", i, ns); return 2; }
    if (!strcmp(cmd, "sync")) {
        double t0 = now_ms();
        SyncStatus ss;
        sync_start(&sv[i]);
        do { usleep(100000); sync_status(&ss); } while (ss.running);
        if (ss.err[0]) { fprintf(stderr, "sync: %s\n", ss.err); return 1; }
        printf("synced in %.1f s\n", (now_ms() - t0) / 1000);
        return 0;
    }
    if (!strcmp(cmd, "playlist") && argc > 4) {
        download_playlist(&sv[i], argv[4], argv[4]);
        DownloadStatus d;
        do { sleep(1); download_status(&d); if (d.note[0]) printf("  %s\n", d.note); } while (d.queued);
        printf("%d failed%s%s\n", d.failed, d.err[0] ? ": " : "", d.err);
        return d.failed ? 1 : 0;
    }
    if (!strcmp(cmd, "fetch") && argc > 4) {
        char key[12], out[600];
        remote_server_key(&sv[i], key);
        char path[300];
        snprintf(path, sizeof path, "srv:%s/%s", key, argv[4]);
        volatile int pct = 0;
        if (remote_fetch(path, out, sizeof out, NULL, &pct, err, sizeof err)) { fprintf(stderr, "fetch: %s\n", err); return 1; }
        printf("%s -> %s\n", path, out);
        return 0;
    }
    if (!strcmp(cmd, "albums")) {
        RAlbum al[50];
        int n, total;
        if (remote_albums(&sv[i], argc > 4 ? argv[4] : "", argc > 5 ? atoi(argv[5]) : 0, 50, al, &n, &total, err, sizeof err)) {
            fprintf(stderr, "albums: %s\n", err);
            return 1;
        }
        printf("%d of %d\n", n, total);
        for (int k = 0; k < n; k++)
            printf("%s\t%s\t%s\t%d\t%d songs\t%s\n", al[k].id, al[k].title, al[k].artist, al[k].year, al[k].ntracks,
                   remote_album_state(&sv[i], &al[k]) == 2 ? "downloaded" : "");
        return 0;
    }
    if ((!strcmp(cmd, "tracks") || !strcmp(cmd, "get")) && argc > 4) {
        RAlbum a = { 0 };
        snprintf(a.id, sizeof a.id, "%s", argv[4]);
        RAlbum al[50];
        int n, total, off = 0;
        /* find its title and artist for the folder name */
        while (!a.title[0] && !remote_albums(&sv[i], "", off, 50, al, &n, &total, err, sizeof err) && n) {
            for (int k = 0; k < n; k++) if (!strcmp(al[k].id, a.id)) a = al[k];
            off += n;
            if (off >= total) break;
        }
        if (!strcmp(cmd, "tracks")) {
            RTrack t[300];
            if (remote_tracks(&sv[i], &a, t, 300, &n, err, sizeof err)) { fprintf(stderr, "tracks: %s\n", err); return 1; }
            for (int k = 0; k < n; k++)
                printf("%d-%02d\t%s\t%s\t%.0fs\t.%s%s%s\n", t[k].disc, t[k].track, t[k].title, t[k].artist, t[k].dur, t[k].ext,
                       t[k].transcode ? " (converted)" : "", t[k].playable ? "" : " (can't play)");
            return 0;
        }
        download_album(&sv[i], &a);
        DownloadStatus d;
        do {
            usleep(500000);
            download_status(&d);
            printf("\r%s: %d/%d  %lld/%lld KB   ", d.album, d.track, d.ntracks, d.bytes >> 10, d.total >> 10);
            fflush(stdout);
        } while (d.queued);
        char dir[900];
        remote_album_dir(&sv[i], &a, dir, sizeof dir);
        printf("\ndone: %d failed, %d skipped%s%s -> %s\n", d.failed, d.skipped, d.err[0] ? ", last error: " : "", d.err, dir);
        return d.failed ? 1 : 0;
    }
    fprintf(stderr, "usage: sleeve remote login|plex|albums|tracks|get ...\n");
    return 2;
}

/* Podcasts, radio and streams from the command line, for testing:
 *   sleeve pod search <words> | top | sub <url> | list | eps <key> | get <pod:path> | refresh
 *   sleeve radio <words> | tag <tag>
 *   sleeve stream <url> [seconds]      decode a station for a while, print what it says
 *   sleeve scrobble                    accounts and queue */
static int listen_main(int argc, char **argv)
{
    const char *mode = argv[1], *cmd = argc > 2 ? argv[2] : "";
    char err[200] = "";
    if (!strcmp(mode, "pod")) {
        if (!strcmp(cmd, "search") || !strcmp(cmd, "top")) {
            pod_search(!strcmp(cmd, "top") || argc < 4 ? "" : argv[3]);
            for (int i = 0; i < 300; i++) {
                PodStatus *ps;
                pod_status_lock(&ps);
                int busy = ps->busy;
                if (!busy) {
                    for (int k = 0; k < ps->nhits; k++)
                        printf("%-40.40s  %-24.24s  %s\n", ps->hits[k].title, ps->hits[k].author, ps->hits[k].url);
                    if (ps->err[0]) printf("error: %s\n", ps->err);
                }
                pod_status_unlock();
                if (!busy) return 0;
                usleep(100000);
            }
            return 1;
        }
        if (!strcmp(cmd, "sub") && argc > 3) {
            char key[12];
            if (pod_subscribe(argv[3], key, err, sizeof err)) { printf("error: %s\n", err); return 1; }
            PodFeed f;
            pod_feed(key, &f);
            printf("%s  %s (%d episodes)\n", key, f.title, f.nep);
            return 0;
        }
        if (!strcmp(cmd, "list")) {
            PodFeed *f;
            int n = pod_feeds(&f);
            for (int i = 0; i < n; i++) printf("%s  %-40.40s  %d episodes  %s\n", f[i].key, f[i].title, f[i].nep, f[i].url);
            free(f);
            return 0;
        }
        if (!strcmp(cmd, "eps") && argc > 3) {
            PodEp *e;
            int n = pod_episodes(argv[3], &e);
            for (int i = 0; i < n; i++) {
                char d[32];
                time_t t = e[i].date;
                strftime(d, sizeof d, "%Y-%m-%d", localtime(&t));
                printf("pod:%s/%s  %s  %5d s  %-4s %.60s\n", argv[3], e[i].id, d, e[i].dur, e[i].ext, e[i].title);
            }
            free(e);
            return 0;
        }
        if (!strcmp(cmd, "get") && argc > 3) {
            char file[400];
            volatile int pct = 0, never = 0;
            if (pod_fetch(argv[3], file, sizeof file, &never, &pct, err, sizeof err)) { printf("error: %s\n", err); return 1; }
            printf("%s\n", file);
            return 0;
        }
        if (!strcmp(cmd, "refresh")) {
            PodFeed *f;
            int n = pod_feeds(&f);
            for (int i = 0; i < n; i++) printf("%s: %d new\n", f[i].title, pod_refresh(f[i].key, err, sizeof err));
            free(f);
            return 0;
        }
    }
    if (!strcmp(mode, "radio") && argc > 2) {
        int tag = !strcmp(cmd, "tag") && argc > 3;
        radio_search(tag ? RQ_RADIO_TAG : RQ_RADIO_NAME, tag ? argv[3] : cmd);
        for (int i = 0; i < 300; i++) {
            usleep(100000);
            RadioStatus *rs;
            radio_status_lock(&rs);
            int busy = rs->busy;
            if (!busy) {
                for (int k = 0; k < rs->nhits; k++) {
                    char d[200];
                    radio_describe(&rs->hits[k], d, sizeof d);
                    printf("%-32.32s  %-40.40s  %s\n", rs->hits[k].name, d, rs->hits[k].url);
                }
                if (rs->err[0]) printf("error: %s\n", rs->err);
            }
            radio_status_unlock();
            if (!busy) return 0;
        }
        return 1;
    }
    if (!strcmp(mode, "stream") && argc > 2) {
        double secs = argc > 3 ? atof(argv[3]) : 10;
        Decoder *d = decoder_open_ex(argv[2], NULL, err, sizeof err);
        if (!d) { printf("error: %s\n", err); return 1; }
        static int16_t pcm[4096 * OUT_CH];
        long total = 0, waits = 0;
        double t0 = now_ms();
        while (total < secs * OUT_RATE && now_ms() - t0 < (secs + 30) * 1000) {
            long n = decoder_read(d, pcm, 4096);
            if (n == DEC_WAIT) { waits++; continue; }
            if (n <= 0) break;
            total += n;
        }
        DecoderLive li;
        decoder_live_info(&li);
        printf("decoded %.1f s in %.1f s (%ld waits); name \"%s\", title \"%s\", %s %d kbps%s%s\n", (double)total / OUT_RATE,
               (now_ms() - t0) / 1000, waits, li.name, li.title, li.ctype, li.bitrate, li.err[0] ? "; error: " : "", li.err);
        decoder_close(d);
        return total > 0 ? 0 : 1;
    }
    if (!strcmp(mode, "scrobble")) {
        ScrobbleCfg c;
        scrobble_cfg_load(&c);
        ScrobbleStatus st;
        scrobble_status(&st);
        printf("ListenBrainz: %s\nLast.fm: %s (key %s)\nwaiting %d / %d, sent %d\n%s%s\n", c.lb_user[0] ? c.lb_user : "-",
               c.lfm_user[0] ? c.lfm_user : "-", scrobble_lfm_has_key(&c) ? "set" : "missing", st.queued_lb, st.queued_lfm, st.sent,
               st.err_lb, st.err_lfm);
        return 0;
    }
    fprintf(stderr, "usage: sleeve pod|radio|stream|scrobble ...\n");
    return 2;
}

/* sleeve backup [signins] | sleeve restore <file name in the backups folder> */
static int backup_main(int argc, char **argv)
{
    if (!strcmp(argv[1], "backup")) {
        char name[160];
        if (backup_make("Sleeve", argc > 2 && !strcmp(argv[2], "signins"), name, sizeof name)) { fprintf(stderr, "couldn't back up\n"); return 1; }
        printf("%s/%s\n", BACKUP_DIR, name);
        return 0;
    }
    if (argc < 3) {
        Backup b[50];
        int n = backup_list(b, 50);
        for (int i = 0; i < n; i++) printf("%s\n", b[i].name);
        return n ? 0 : 1;
    }
    int s = try_connect();
    if (s >= 0) { close(s); fprintf(stderr, "stop the player first: sleeve ctl QUIT\n"); return 1; }
    const char *err = backup_restore(argv[2]);
    if (err) fprintf(stderr, "%s\n", err);
    return err != NULL;
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "ui";
    if (!strcmp(mode, "daemon")) return daemon_main(argc - 1, argv + 1);
    if (!strcmp(mode, "scan")) return scan_main();
    if (!strcmp(mode, "genres")) return genres_main(argc > 2 && !strcmp(argv[2], "-v"));
    if (!strcmp(mode, "probe") && argc > 2) return probe_main(argv[2]);
    if (!strcmp(mode, "tag") && argc > 2) {
        static char full[PATH_MAX];   /* a name without its folder would be taken for a server's song */
        if (realpath(argv[2], full)) argv[2] = full;
        return tags_main(argc, argv);
    }
    if (!strcmp(mode, "upload")) return upload_main(argc, argv);
    if (!strcmp(mode, "backup") || !strcmp(mode, "restore")) return backup_main(argc, argv);
    if (!strcmp(mode, "remote")) return remote_main(argc, argv);
    if (!strcmp(mode, "ctl")) return ctl_main(argc - 1, argv + 1);
    if (!strcmp(mode, "pod") || !strcmp(mode, "radio") || !strcmp(mode, "stream") || !strcmp(mode, "scrobble"))
        return listen_main(argc, argv);
    if (!strcmp(mode, "flash")) { if (screen_open()) return 1; screen_flash(); screen_close(); return 0; }
#ifdef SLEEVE_HOST
    if (!strcmp(mode, "snapshot")) return ui_snapshot(argc > 2 ? argv[2] : ".");
#endif
    if (!strcmp(mode, "version")) { printf("sleeve %s\n", SLEEVE_VERSION); return 0; }
    return ui_main(argc - 1, argv + 1);
}
