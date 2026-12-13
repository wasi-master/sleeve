/* The Kindle around Sleeve, as far as the browser demo needs one: a front
 * light, a battery, Wi-Fi and Bluetooth that answer the same commands. */
#include <errno.h>
#include <ifaddrs.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <strings.h>
#include "cairo.h"
#include "common.h"

void   web_light(int level, int amber) JS(web_light);
double web_zone(double t) JS(web_zone);   /* seconds east of UTC then */

/* ---------- threads ---------- */

int web_waited_;
static struct { WebThread fn; void *arg; int due; } th_[16];
static int nth_;

int web_thread(WebThread fn, void *arg)
{
    for (int i = 0; i < nth_; i++) if (!th_[i].fn) { th_[i].fn = fn; th_[i].arg = arg; th_[i].due = 1; return 0; }
    if (nth_ == 16) return 11;
    th_[nth_].fn = fn;
    th_[nth_].arg = arg;
    th_[nth_++].due = 1;
    return 0;
}
void web_wake(void) { for (int i = 0; i < nth_; i++) th_[i].due = 1; }

/* 1 when something ran, so the screen looks again soon. */
int web_threads_run(void)
{
    int ran = 0;
    for (int i = 0; i < nth_; i++) {
        if (!th_[i].fn || !th_[i].due) continue;
        WebThread fn = th_[i].fn;
        th_[i].due = web_waited_ = 0;
        ran = 1;
        fn(th_[i].arg);
        if (!web_waited_) th_[i].fn = NULL;   /* it returned for good */
        else th_[i].due = 0;
    }
    return ran;
}

/* ---------- lipc ---------- */

static int light_ = 12, amber_ = 4, wifi_ = 1, bt_on_ = 1, scan_;
static double scan_at_;
static struct { const char *name, *addr; int paired, connected; } dev_[] = {
    { "Studio Headphones", "AA:00:00:00:00:01", 1, 1 },
    { "Kitchen Speaker", "AA:00:00:00:00:02", 1, 0 },
    { "Pocket Earbuds", "AA:00:00:00:00:03", 0, 0 },
};
const char *web_headphones(void)
{
    for (size_t i = 0; bt_on_ && i < ARRAY_LEN(dev_); i++) if (dev_[i].connected) return dev_[i].name;
    return "";
}

FILE *web_popen(const char *cmd)
{
    char out[2000] = "";
    size_t n = 0;
    const char *v = strstr(cmd, " 2>");
    int last = 0;
    if (v) { const char *e = v; while (e > cmd && e[-1] != ' ') e--; last = atoi(*e == '\'' ? e + 1 : e); }
#define SAY(...) n += (size_t)snprintf(out + n, sizeof out - n, __VA_ARGS__)
    int set = !strncmp(cmd, "lipc-set-prop", 13);
    if (strstr(cmd, "flIntensity")) { if (set) light_ = last; else SAY("%d\n", light_); }
    else if (strstr(cmd, "currentAmberLevel")) { if (set) amber_ = last; else SAY("%d\n", amber_); }
    else if (strstr(cmd, "wirelessEnable")) { if (set) wifi_ = last; else SAY("%d\n", wifi_); }
    else if (strstr(cmd, "GetDeviceName")) SAY("Demo Kindle\n");
    else if (strstr(cmd, "battLevel")) SAY("76\n");
    else if (strstr(cmd, "isCharging")) SAY("0\n");
    else if (strstr(cmd, "powerd state")) SAY("active\n");
    else if (strstr(cmd, "currentEssid")) { if (wifi_) SAY("\tessid = \"Demo\" \n\tconnected = \"yes\"\n"); }
    else if (strstr(cmd, "BTstate")) SAY("%d\n", !bt_on_ ? 0 : *web_headphones() ? 2 : 1);
    else if (strstr(cmd, "BTenable")) bt_on_ = last;
    else if (strstr(cmd, "triggerBTscan")) { scan_ = 1; scan_at_ = now_ms(); }
    else if (strstr(cmd, "ListPaired") || strstr(cmd, "ListDiscovered")) {
        int found = strstr(cmd, "ListDiscovered") != NULL, k = 0;
        for (size_t i = 0; i < ARRAY_LEN(dev_); i++) {
            if (found ? !scan_ || now_ms() - scan_at_ < 2500 : !dev_[i].paired) continue;
            SAY("Hash Index: %d\n\tbd_name = \"%s\" \n\tbd_address = \"%s\"\n\tis_connected = (%d)\n\tis_paired = (%d)\n", k++,
                dev_[i].name, dev_[i].addr, dev_[i].connected, dev_[i].paired);
        }
    } else if (strstr(cmd, "btfd"))
        for (size_t i = 0; i < ARRAY_LEN(dev_); i++) {
            if (!strstr(cmd, dev_[i].addr)) continue;
            int on = !strstr(cmd, "Disconnect");
            for (size_t k = 0; k < ARRAY_LEN(dev_); k++) if (on) dev_[k].connected = 0;
            dev_[i].connected = on;
            dev_[i].paired = 1;
        }
#undef SAY
    web_light(light_, amber_);
    FILE *f = fopen("/tmp/said", "w");
    if (f) { fwrite(out, 1, n, f); fclose(f); }
    return fopen("/tmp/said", "r");
}
int web_pclose(FILE *f) { return fclose(f); }
int system(const char *cmd) { FILE *f = web_popen(cmd); if (f) fclose(f); return 0; }
int execl(const char *p, const char *a, ...) { return -1; }
int execlp(const char *p, const char *a, ...) { return -1; }
int execv(const char *p, char *const a[]) { return -1; }
pid_t waitpid(pid_t p, int *st, int o) { return -1; }

/* ---------- time ---------- */

#undef localtime
#undef localtime_r
struct tm *web_localtime_r(const time_t *t, struct tm *out)
{
    time_t u = *t + (time_t)web_zone((double)*t);
    return gmtime_r(&u, out);
}
struct tm *web_localtime(const time_t *t) { static struct tm tm; return web_localtime_r(t, &tm); }

/* ---------- network: connected, but nothing answers ---------- */

int getifaddrs(struct ifaddrs **out)
{
    static struct sockaddr_in a = { .sin_family = AF_INET };
    static struct ifaddrs i = { .ifa_name = "wlan0", .ifa_flags = IFF_UP | IFF_RUNNING, .ifa_addr = (struct sockaddr *)&a };
    a.sin_addr.s_addr = htonl(0xc0a80018);   /* 192.168.0.24 */
    *out = wifi_ ? &i : NULL;
    return 0;
}
void freeifaddrs(struct ifaddrs *i) {}
int socket(int a, int b, int c) { errno = ENOSYS; return -1; }
int connect(int s, const struct sockaddr *a, socklen_t n) { return -1; }
int bind(int s, const struct sockaddr *a, socklen_t n) { return -1; }
int listen(int s, int n) { return -1; }
int setsockopt(int s, int l, int o, const void *v, socklen_t n) { return -1; }
ssize_t sendto(int s, const void *b, size_t n, int f, const struct sockaddr *a, socklen_t l) { return -1; }
ssize_t recvfrom(int s, void *b, size_t n, int f, struct sockaddr *a, socklen_t *l) { return -1; }
void *dlopen(const char *n, int f) { return NULL; }
void *dlsym(void *h, const char *n) { return NULL; }
char *dlerror(void) { return "this is the browser demo"; }

/* ---------- Wi-Fi upload: the screen, with nobody at the other end ---------- */

#include "upload.h"
static UploadStatus up_;
int upload_start(int port, int with_code)
{
    up_ = (UploadStatus){ .running = 1, .port = port };
    if (wifi_) snprintf(up_.ip, sizeof up_.ip, "demo.kindle");
    if (with_code) snprintf(up_.code, sizeof up_.code, "%04d", rand() % 10000);
    return 0;
}
void upload_stop(void) { up_.running = 0; }
void upload_status(UploadStatus *out) { *out = up_; }
int  upload_take_changed(void) { return 0; }
int  upload_take_backup(void) { return 0; }
int  upload_take_update(void) { return 0; }

/* ---------- left out of the demo: M4A files and decoding ---------- */

#include <faam.h>
faam_status faam_io_init(faam_io *io, uint32_t n) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_open(const faam_demuxer_config *c, const faam_io *io, faam_demuxer **out) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_close(faam_demuxer **d) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_get_num_tracks(const faam_demuxer *d, uint32_t *a, uint32_t *b) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_get_track_info(const faam_demuxer *d, uint32_t i, faam_track_info *o) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_get_num_metadata(const faam_demuxer *d, uint32_t *n) { return FAAM_ERR_NOT_BUILT; }
faam_status faam_demuxer_get_metadata_entry(const faam_demuxer *d, uint32_t i, faam_metadata_entry *o) { return FAAM_ERR_NOT_BUILT; }
double decode_duration(const char *path) { return 0; }
int gethostname(char *n, size_t cap) { snprintf(n, cap, "kindle"); return 0; }
char *inet_ntoa(struct in_addr a) { return "0.0.0.0"; }

int web_statvfs(const char *p, struct statvfs *v)
{
    memset(v, 0, sizeof *v);
    v->f_bsize = v->f_frsize = 4096;
    v->f_blocks = 3400000;
    v->f_bavail = v->f_bfree = 2300000;   /* 9 GB of 13 free */
    return 0;
}
