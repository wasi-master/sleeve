/* Included by ui.c: what Sleeve does to spare the battery.
 *
 * The Kindle only rests when its processor is suspended. Sleeve holds the
 * Kindle awake while its screen is in use or music plays. With the sleep
 * screen up and nothing playing it lets go, and the Kindle's own power
 * service (powerd) suspends it. The power button wakes it. */
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>

#define BLANKET_FILE "/var/tmp/sleeve-blanket"   /* launch.sh reads it too, should the UI crash */
#define LAZY_MS 30000.0          /* untouched this long: redraw less */
#define SUSPEND_MS 8000.0        /* the sleep screen is up and nothing plays */
#define HEADPHONE_MS 300000.0    /* after a pause, so the button on the headphones still works for a while */

static int suspended_;           /* powerd has been told it may suspend */
static double slept_at_, quiet_at_;
static int wait_fd_ = -1;        /* says when the Kindle woke by itself, for example by its cover */
static pid_t wait_pid_ = -1;
static int watch_fd_ = -1;       /* the player writes here when something changes */
static int screen_told_ = -1;

static int lazy(void)
{
    if (TOP.v == V_NOW && lyrics_on_ && S.st == ST_PLAYING) return 0;   /* read without touching */
    return !sleeping_ && now_ms() - last_touch_ > LAZY_MS;
}

/* Work that must not be cut off by a suspend. */
static int power_busy(void)
{
    if (S.fetch >= 0 || lookup_waiting()) return 1;
    UploadStatus u;
    upload_status(&u);
    if (u.running) return 1;
    if (!net_up()) return 0;   /* the rest waits for Wi-Fi, which may never come */
    SyncStatus ss;
    sync_status(&ss);
    DownloadStatus d;
    download_status(&d);
    PodStatus *ps;
    pod_status_lock(&ps);
    int pod = ps->busy || ps->dl_queued;
    pod_status_unlock();
    return ss.running || d.queued || pod || online_busy();
}

static void powerd_state(char *out, size_t n)
{
    out[0] = 0;
    run_cmd("lipc-get-prop com.lab126.powerd state 2>/dev/null", out, n);
}

/* Presses the power button in software until powerd is (or isn't) active. */
static int powerd_go(int active)
{
    char st[32];
    for (int i = 0; i < 3; i++) {
        powerd_state(st, sizeof st);
        if (!st[0]) return -1;
        if ((strcmp(st, "active") == 0) == active) return 0;
        run_cmd("lipc-set-prop com.lab126.powerd powerButton 1 2>/dev/null", NULL, 0);
        for (int k = 0; k < 10; k++) {
            usleep(150000);
            powerd_state(st, sizeof st);
            if ((strcmp(st, "active") == 0) == active) return 0;
        }
    }
    logmsg("power: still %s", st);
    return -1;
}

static void wait_stop(void)
{
    if (wait_pid_ > 0) { kill(wait_pid_, SIGTERM); waitpid(wait_pid_, NULL, 0); }
    if (wait_fd_ >= 0) close(wait_fd_);
    wait_pid_ = -1;
    wait_fd_ = -1;
}

static void wait_start(void)
{
    int fd[2];
    if (pipe(fd)) return;
    pid_t p = fork();
    if (p == 0) {
        dup2(fd[1], 1);
        for (int k = 3; k < 64; k++) close(k);
        int nul = open("/dev/null", O_WRONLY);
        if (nul >= 0) dup2(nul, 2);
        execlp("lipc-wait-event", "lipc-wait-event", "com.lab126.powerd", "outOfScreenSaver", (char *)NULL);
        _exit(127);
    }
    close(fd[1]);
    if (p < 0) { close(fd[0]); return; }
    fcntl(fd[0], F_SETFD, FD_CLOEXEC);
    wait_pid_ = p;
    wait_fd_ = fd[0];
}

/* Amazon's screensaver would draw over ours: it is unloaded for the while. */
static void blanket(int on)
{
    static const char *mods[] = { "ad_screensaver", "screensaver" };
    char have[300] = "", cmd[160];
    if (!on) {
        run_cmd("lipc-get-prop com.lab126.blanket load 2>/dev/null", have, sizeof have);
        FILE *f = fopen(BLANKET_FILE, "w");
        for (int i = 0; i < 2; i++) {
            char *at = strstr(have, mods[i]);
            if (!at || (at > have && at[-1] != ' ')) continue;
            if (f) fprintf(f, "%s\n", mods[i]);
            snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.blanket unload %s 2>/dev/null", mods[i]);
            run_cmd(cmd, NULL, 0);
        }
        if (f) fclose(f);
        return;
    }
    char *d;
    if (read_file(BLANKET_FILE, &d, NULL)) return;
    for (int i = 0; i < 2; i++) {
        char *at = strstr(d, mods[i]);
        if (!at || (at > d && at[-1] != '\n')) continue;
        snprintf(cmd, sizeof cmd, "lipc-set-prop com.lab126.blanket load %s 2>/dev/null", mods[i]);
        run_cmd(cmd, NULL, 0);
    }
    free(d);
    unlink(BLANKET_FILE);
}

static void power_release(void)
{
    if (suspended_) return;
    logmsg("power: letting the Kindle suspend");
    local_helper_stop();   /* started again when a song needs it */
    blanket(0);
    run_cmd("lipc-set-prop com.lab126.powerd preventScreenSaver 0 2>/dev/null", NULL, 0);
    suspended_ = 1;
    run_cmd("lipc-set-prop com.lab126.powerd flIntensity 0 2>/dev/null", NULL, 0);
    if (powerd_go(0)) logmsg("power: the Kindle didn't go to sleep");
    wait_start();
}

static void power_hold(void)
{
    if (!suspended_) return;
    suspended_ = 0;
    wait_stop();
    usleep(400000);   /* powerd may have seen the button as well: let it finish */
    powerd_go(1);
    run_cmd("lipc-set-prop com.lab126.powerd preventScreenSaver 1 2>/dev/null", NULL, 0);
    blanket(1);
    logmsg("power: awake again");
}

/* ---------- the player tells us ---------- */

static void watch_open(void)
{
#ifndef SLEEVE_WEB
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (watch_fd_ >= 0 || ipc_fd < 0) return;
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    snprintf(a.sun_path, sizeof a.sun_path, "%s", SOCK_PATH);
    if (s < 0) return;
    if (connect(s, (struct sockaddr *)&a, sizeof a) || write(s, "WATCH\n", 6) != 6) { close(s); return; }
    fcntl(s, F_SETFL, O_NONBLOCK);
    watch_fd_ = s;
#endif
}

static void watch_read(void)
{
    char b[256];
    ssize_t r;
    while ((r = read(watch_fd_, b, sizeof b)) > 0) {}
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {   /* the player ended */
        close(watch_fd_);
        watch_fd_ = -1;
        screen_told_ = -1;
    }
}

static void tell_screen(void)
{
    if (screen_told_ != !sleeping_) { screen_told_ = !sleeping_; ipcf("SCREEN %d", screen_told_); }
}

/* Every tick, after status_refresh(). */
static void power_tick(void)
{
    if (S.st == ST_PLAYING || !quiet_at_) quiet_at_ = now_ms();
    if (watch_fd_ < 0) { watch_open(); screen_told_ = -1; }
    tell_screen();
}

/* Milliseconds until the Kindle may suspend; a huge number while it may not. */
static double suspend_in(void)
{
    if (!sleeping_ || suspended_ || S.st == ST_PLAYING) return 1e9;
    double at = slept_at_ + SUSPEND_MS;
    if (S.bt[0]) at = MAX(at, quiet_at_ + HEADPHONE_MS);
    return MAX(0, at - now_ms());
}

/* Milliseconds until the sleep screen comes on by itself. */
static double sleep_in(void)
{
    if (sleeping_) return 1e9;
    int m = cfg.screen_timeout;
    double since = last_touch_;
    if (S.st != ST_PLAYING) {
        if (cfg.idle_sleep && (!m || cfg.idle_sleep < m)) m = cfg.idle_sleep;
        since = MAX(since, quiet_at_);
    }
    if (TOP.v == V_UPLOAD) m = m ? MAX(m, 30) : 0;
    return m ? MAX(0, since + m * 60000.0 - now_ms()) : 1e9;
}

/* How long the main loop may sleep before it looks around again. */
static double next_look(int fast)
{
    if (sleeping_) return MIN(S.st == ST_PLAYING ? 60000 : 600000, suspend_in() + 20);
    double ms = fast || sheet_.kind != SH_NONE ? 1000 : 3000;
    if (lazy() && sheet_.kind == SH_NONE && !power_busy() && !listen_busy() && !(S.live == 2))
        ms = S.st == ST_PLAYING ? 10000 : 30000;
    if (sb_on()) {   /* its clock turns on the minute */
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ms = MIN(ms, (60 - ts.tv_sec % 60) * 1000.0 - ts.tv_nsec / 1e6 + 30);
    }
    return MIN(ms, sleep_in() + 20);
}
