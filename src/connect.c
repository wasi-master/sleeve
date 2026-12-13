#include "common.h"
#include "connect.h"
#include "settings.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CREDENTIALS SPOTIFY_DIR "/credentials.json"
#define EVENT_FD 3   /* as the receiver sees it */

static pthread_mutex_t CM = PTHREAD_MUTEX_INITIALIZER;   /* the descriptors below */
static int cmd_fd_ = -1, pcm_fd_ = -1;
static pthread_t th_;
static int started_;
static volatile int stop_, restart_, state_ = CONNECT_OFF;
static ConnectEvent on_event_;
static int (*volume_)(void);

int connect_state(void) { return state_; }
int connect_signed_in(void) { return access(CREDENTIALS, F_OK) == 0; }

void connect_send(const char *fmt, ...)
{
    char line[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0 || n >= (int)sizeof line - 1) return;
    line[n++] = '\n';
    pthread_mutex_lock(&CM);
    if (cmd_fd_ >= 0 && write(cmd_fd_, line, (size_t)n) < 0) logmsg("spotify: command: %s", strerror(errno));
    pthread_mutex_unlock(&CM);
}

long connect_read(void *buf, size_t n, int ms)
{
    long r = 0;
    pthread_mutex_lock(&CM);   /* held while waiting, so the pipe can't be closed under us */
    struct pollfd p = { pcm_fd_, POLLIN, 0 };
    if (pcm_fd_ >= 0 && poll(&p, 1, ms) > 0 && (p.revents & POLLIN)) r = read(pcm_fd_, buf, n);
    else r = -1;
    pthread_mutex_unlock(&CM);
    if (r > 0) return r;
    usleep(5000);   /* no receiver, or a closed pipe: don't spin, and let others have the lock */
    return 0;
}

void connect_drain(void)
{
    char b[4096];
    pthread_mutex_lock(&CM);
    for (int i = 0; i < 64 && pcm_fd_ >= 0 && read(pcm_fd_, b, sizeof b) > 0; i++) {}
    pthread_mutex_unlock(&CM);
}

static int wlan_ip(char *out, size_t cap)
{
    struct ifaddrs *ifs, *i;
    int found = 0;
    if (getifaddrs(&ifs)) return 0;
    for (i = ifs; i && !found; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || strncmp(i->ifa_name, "wlan", 4)) continue;
        found = inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr, out, (socklen_t)cap) != NULL;
    }
    freeifaddrs(ifs);
    return found;
}

/* The Kindle's firewall drops what it doesn't know on some firmwares: let in
 * the app's sign-in (TCP) and the questions "who can play?" (mDNS). */
static void firewall(int open)
{
    static const char *const rules[] = { "-p tcp --dport 4543", "-p udp --dport 5353" };
    for (int i = 0; i < 2; i++) {
        char cmd[256];
        if (open) snprintf(cmd, sizeof cmd, "iptables -C INPUT -i wlan0 %s -j ACCEPT 2>/dev/null || "
                                            "iptables -I INPUT -i wlan0 %s -j ACCEPT 2>/dev/null", rules[i], rules[i]);
        else snprintf(cmd, sizeof cmd, "iptables -D INPUT -i wlan0 %s -j ACCEPT 2>/dev/null", rules[i]);
        if (system(cmd)) { /* no such rule, or no iptables: nothing to do */ }
    }
}

/* Runs from a copy in RAM, as the daemon does (see exec_daemon): replacing a
 * running program on /mnt/us, as an update does, would kill it. */
#define PROGRAM "/var/tmp/sleeve-connect"
#define LOG_FILE "/var/tmp/sleeve-connect.log"

static int program(void)
{
    char src[600];
    snprintf(src, sizeof src, "%s/bin/sleeve-connect", app_dir());
    struct stat a, b;
    if (stat(src, &a)) return access(PROGRAM, X_OK);   /* the drive is away, perhaps: an earlier copy will do */
    if (!stat(PROGRAM, &b) && a.st_size == b.st_size && a.st_mtime <= b.st_mtime) return access(PROGRAM, X_OK);
    int in = open(src, O_RDONLY | O_CLOEXEC), out = open(PROGRAM ".new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    int ok = in >= 0 && out >= 0;
    char buf[65536];
    ssize_t n;
    while (ok && (n = read(in, buf, sizeof buf)) != 0) ok = n > 0 && write(out, buf, (size_t)n) == n;
    if (in >= 0) close(in);
    if (out >= 0 && close(out)) ok = 0;
    if (!ok || rename(PROGRAM ".new", PROGRAM)) { unlink(PROGRAM ".new"); logmsg("spotify: can't copy the receiver"); return -1; }
    return access(PROGRAM, X_OK);
}

/* The supervisor sleeps on this pipe, so it costs nothing while it waits. */
static int wake_[2] = { -1, -1 };

void connect_wake(void)
{
    if (wake_[1] >= 0 && write(wake_[1], "w", 1) < 0) { /* full: it is waking already */ }
}

static void nap(int ms)
{
    struct pollfd p = { wake_[0], POLLIN, 0 };
    char b[32];
    if (stop_) return;
    if (poll(&p, 1, ms) > 0) while (read(wake_[0], b, sizeof b) > 0) {}
}

static const char *levelling(void) { return cfg.levelling == 0 ? "off" : cfg.levelling == 2 ? "album" : "track"; }

static void event_line(char *line)
{
    char *f[10];
    int n = 0;
    for (char *p = line; p && n < 10;) {
        f[n++] = p;
        p = strchr(p, '\t');
        if (p) *p++ = 0;
    }
    if (!strcmp(f[0], "ready")) state_ = connect_signed_in() ? CONNECT_STARTING : CONNECT_WAITING;
    else if (!strcmp(f[0], "online")) state_ = CONNECT_ONLINE;
    else if (!strcmp(f[0], "offline")) state_ = CONNECT_OFFLINE;
    else if (!strcmp(f[0], "signin")) state_ = CONNECT_WAITING;
    else if (!strcmp(f[0], "error")) logmsg("spotify: %s", n > 1 ? f[1] : "?");
    on_event_(f, n);
}

/* Runs the receiver until it ends, or has to be stopped. */
static void run(const char *ip)
{
    int in[2], pcm[2], ev[2];
    if (pipe2(in, O_CLOEXEC)) return;
    if (pipe2(pcm, O_CLOEXEC)) { close(in[0]); close(in[1]); return; }
    if (pipe2(ev, O_CLOEXEC)) { close(in[0]); close(in[1]); close(pcm[0]); close(pcm[1]); return; }
    char port[8], rate[8], vol[8], seed[64] = "sleeve", level[8], evfd[24];
    char *id;
    if (!read_file(DATA_DIR "/client-id", &id, NULL)) { snprintf(seed, sizeof seed, "%.*s", (int)strcspn(id, "\r\n"), id); free(id); }
    snprintf(port, sizeof port, "%d", CONNECT_PORT);
    int rate0 = cfg.spotify_rate, level0 = cfg.levelling;
    snprintf(rate, sizeof rate, "%d", rate0);
    snprintf(vol, sizeof vol, "%d", volume_() * 65535 / 100);
    snprintf(level, sizeof level, "%s", levelling());
    snprintf(evfd, sizeof evfd, "SLEEVE_EVENT_FD=%d", EVENT_FD);
    char *const argv[] = { "sleeve-connect", "Kindle", SPOTIFY_DIR, port, rate, vol, level, seed, NULL };
    char *const envp[] = { evfd, "PATH=/usr/bin:/bin", NULL };
    mkdir_p(SPOTIFY_DIR);
    int logfd = open(LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    firewall(1);
    restart_ = 0;
    pid_t p = fork();
    if (p == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        signal(SIGPIPE, SIG_DFL);
        dup2(in[0], 0);
        dup2(pcm[1], 1);
        if (logfd >= 0) dup2(logfd, 2);
        if (ev[1] == EVENT_FD) fcntl(EVENT_FD, F_SETFD, 0);
        else dup2(ev[1], EVENT_FD);
        execve(PROGRAM, argv, envp);
        _exit(127);
    }
    close(in[0]); close(pcm[1]); close(ev[1]);
    if (logfd >= 0) close(logfd);
    if (p < 0) { close(in[1]); close(pcm[0]); close(ev[0]); return; }
    fcntl(pcm[0], F_SETFL, O_NONBLOCK);
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    pthread_mutex_lock(&CM);
    cmd_fd_ = in[1];
    pcm_fd_ = pcm[0];
    pthread_mutex_unlock(&CM);
    state_ = CONNECT_STARTING;
    logmsg("spotify: receiver started on %s", ip);

    char buf[4096];
    size_t len = 0;
    double checked = now_ms();
    for (;;) {
        if (stop_ || restart_) break;
        if (!cfg.spotify || cfg.spotify_rate != rate0 || cfg.levelling != level0) {
            usleep(300000);   /* settings_load passes through the defaults: only a change that stays counts */
            if (!cfg.spotify || cfg.spotify_rate != rate0 || cfg.levelling != level0) break;
        }
        if (now_ms() - checked > 14000) {
            char now[64];
            checked = now_ms();
            /* a new address needs a new announcement; losing it doesn't end a song that is buffered */
            if (wlan_ip(now, sizeof now) && strcmp(now, ip)) { logmsg("spotify: the address changed"); break; }
        }
        struct pollfd pf[2] = { { ev[0], POLLIN, 0 }, { wake_[0], POLLIN, 0 } };
        if (poll(pf, 2, 15000) <= 0) continue;
        if (pf[1].revents) nap(0);
        if (!pf[0].revents) continue;
        ssize_t r = read(ev[0], buf + len, sizeof buf - 1 - len);
        if (r <= 0) break;   /* it ended */
        len += (size_t)r;
        buf[len] = 0;
        char *nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            event_line(buf);
            len -= (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, len + 1);
        }
        if (len >= sizeof buf - 1) len = 0;
    }
    connect_send("quit");
    pthread_mutex_lock(&CM);
    cmd_fd_ = pcm_fd_ = -1;
    pthread_mutex_unlock(&CM);
    close(in[1]); close(pcm[0]); close(ev[0]);
    int st = 0, gone = 0;
    for (int i = 0; i < 40 && !gone; i++) { gone = waitpid(p, &st, WNOHANG) == p; if (!gone) usleep(100000); }
    if (!gone) { kill(p, SIGKILL); waitpid(p, &st, 0); }
    firewall(0);
    logmsg("spotify: receiver ended (%d)", st);
    char *f[1] = { "gone" };
    on_event_(f, 1);
}

static void *supervisor(void *arg)
{
    (void)arg;
    int quick = 0;
    while (!stop_) {
        char ip[64];
        if (!cfg.spotify) { state_ = CONNECT_OFF; nap(-1); continue; }
        if (program()) { state_ = CONNECT_MISSING; nap(30000); continue; }
        if (!wlan_ip(ip, sizeof ip)) { state_ = CONNECT_NO_WIFI; nap(10000); continue; }
        double t0 = now_ms();
        run(ip);
        state_ = cfg.spotify ? CONNECT_STARTING : CONNECT_OFF;
        quick = now_ms() - t0 < 10000 && !restart_ ? MIN(quick + 1, 6) : 0;
        if (quick && cfg.spotify) nap(quick * quick * 2000);
    }
    return NULL;
}

void connect_start(ConnectEvent on_event, int (*volume)(void))
{
    on_event_ = on_event;
    volume_ = volume;
    if (pipe2(wake_, O_CLOEXEC | O_NONBLOCK)) return;
    started_ = !pthread_create(&th_, NULL, supervisor, NULL);
}

void connect_stop(void)
{
    stop_ = 1;
    connect_wake();
    if (started_) pthread_join(th_, NULL);
    started_ = 0;
}

void connect_forget(void)
{
    unlink(CREDENTIALS);
    restart_ = 1;
    connect_wake();
}
