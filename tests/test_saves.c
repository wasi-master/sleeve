/* A full drive must not cost anyone their podcasts, stations, sign-ins or
 * unsent plays. RLIMIT_FSIZE makes every write fail, as a full drive does. */
#include "../src/podcast.c"
#include "../src/radio.h"
#define STATIONS_FILE DATA_DIR "/radio/stations.tsv"
#include "../src/scrobble.h"
#include "../src/library.h"
#include <signal.h>
#include <sys/resource.h>

int tags_read(const char *path, TagInfo *ti) { (void)path; (void)ti; return -1; }   /* not needed here */

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

static void full(int on)
{
    struct rlimit r;
    getrlimit(RLIMIT_FSIZE, &r);
    r.rlim_cur = on ? 0 : r.rlim_max;
    CHECK(!setrlimit(RLIMIT_FSIZE, &r));
}

int main(void)
{
    signal(SIGXFSZ, SIG_IGN);
    mkdir_p(POD_DIR);
    PodFeed f = { 0 }, *fs;
    snprintf(f.key, sizeof f.key, "abc"); snprintf(f.url, sizeof f.url, "http://x/feed"); snprintf(f.title, sizeof f.title, "Show");
    PodEp e = { 0 }, *es;
    snprintf(e.id, sizeof e.id, "e1"); snprintf(e.title, sizeof e.title, "One");
    Station s = { 0 }, *ss;
    snprintf(s.name, sizeof s.name, "Jazz"); snprintf(s.url, sizeof s.url, "http://x/jazz");
    ScrobbleCfg c = { 0 }, c2;
    snprintf(c.lb_token, sizeof c.lb_token, "token");
    CHECK(!save_feeds(&f, 1));
    save_episodes("abc", &e, 1);
    pod_set_played("pod:abc/e1", 1);
    pod_set_played("pod:abc/e2", 1);
    CHECK(!radio_save(&s));
    scrobble_cfg_save(&c);

    full(1);
    CHECK(save_feeds(&f, 1) != 0);
    save_episodes("abc", &e, 1);
    pod_set_played("pod:abc/e1", 0);
    snprintf(s.url, sizeof s.url, "http://x/other");
    CHECK(radio_save(&s) != 0);
    memset(&c, 0, sizeof c);
    scrobble_cfg_save(&c);
    full(0);

    CHECK(pod_feeds(&fs) == 1 && !strcmp(fs[0].title, "Show"));
    CHECK(pod_episodes("abc", &es) == 1 && !strcmp(es[0].title, "One"));
    CHECK(pod_played("pod:abc/e1") && pod_played("pod:abc/e2"));
    CHECK(radio_saved(&ss) == 1 && !strcmp(ss[0].name, "Jazz"));
    scrobble_cfg_load(&c2);
    CHECK(!strcmp(c2.lb_token, "token"));
    CHECK(access(FEEDS_FILE ".tmp", F_OK) && access(STATIONS_FILE ".tmp", F_OK));
    printf("%s\n", fails ? "FAILED" : "ok    full drive: podcasts, stations, sign-ins");
    return fails != 0;
}
