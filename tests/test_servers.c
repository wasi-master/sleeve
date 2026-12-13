/* Adds, changes and removes media servers by tapping the real screens,
 * against the stand-ins in fake_servers.py. Run with tests/run-servers.sh. */
#include "../src/ui.c"

static int fails, port;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("    FAILED line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int tap(int a, int arg)
{
    render();
    for (int i = 0; i < nhits; i++)
        if (hits[i].act == a && hits[i].arg == arg) { Hit h = hits[i]; act(&h, h.r.x + 1); return 1; }
    return 0;
}
static int row(int id, int arg)
{
    for (TOP.page = 0; TOP.page < 3; TOP.page++) {
        int pg = TOP.page;
        if (tap(A_SET, id << 8 | arg)) return 1;
        TOP.page = pg;
        render();
        if (TOP.page != pg) break;
    }
    return 0;
}
static int pick(const char *label)
{
    for (int i = 0; i < sheet_.n; i++) if (!strcmp(sheet_.items[i].label, label)) { sheet_act(i); return 1; }
    return 0;
}
static void settle(void)
{
    for (int i = 0; i < 200; i++) {
        usleep(50000);
        srv_poll();
        Browse *b;
        browse_lock(&b);
        int busy = b->busy;
        browse_unlock();
        SyncStatus ss;
        sync_status(&ss);
        if (!busy && !ss.running) { srv_poll(); return; }
    }
    CHECK(0, "still busy after ten seconds");
}
static void form(const char *addr, const char *user, const char *pw)
{
    if (addr) snprintf(add_text_[0], sizeof add_text_[0], "%s", addr);
    if (user) snprintf(add_text_[1], sizeof add_text_[1], "%s", user);
    if (pw) snprintf(add_text_[2], sizeof add_text_[2], "%s", pw);
    CHECK(tap(A_SRV_SIGNIN, 0), "no Save button");
    settle();
}
static char *seen(void)   /* everything the server was asked */
{
    static char *d;
    char u[80], err[200];
    snprintf(u, sizeof u, "http://127.0.0.1:%d/log", port);
    if (net_download(u, DATA_DIR "/log", NULL, NULL, err, sizeof err)) return "";
    free(d);
    d = NULL;
    read_file(DATA_DIR "/log", &d, NULL);
    return d ? d : "";
}
static void fetch(const char *key, const char *id)
{
    char p[100], out[600], err[200] = "";
    volatile int cancel = 0, pct = 0;
    snprintf(p, sizeof p, "srv:%s/%s", key, id);
    CHECK(!remote_fetch(p, out, sizeof out, &cancel, &pct, err, sizeof err), "fetch %s: %s", p, err);
}

static void t_password_server(int type, const char *lib2, const char *quality)
{
    char a[40], b[40], key[12], k2[12];
    snprintf(a, sizeof a, "127.0.0.1:%d", port);
    snprintf(b, sizeof b, "127.0.0.1:%d", port + 1);
    depth_ = 0;
    push(V_LIBRARY, 0);
    open_servers();
    CHECK(tap(A_SRV_ADD, 0), "no Add a server");
    CHECK(tap(A_SRV_TYPE, type), "no such kind");
    form(a, "ann", "one");
    CHECK(nsrv_ == 1 && TOP.v == V_SERVERS, "not added");
    if (nsrv_ != 1) return;
    CHECK(srv_songs_[0] == 3, "%d songs, not 3", srv_songs_[0]);
    remote_server_key(&srv_[0], key);

    CHECK(tap(A_SRV_MORE, 0) && on_server_page(), "tapping it doesn't open its page");
    row(SET_SRV_NAME, 0);
    snprintf(kb_text, sizeof kb_text, "Shelf");
    tap(A_KB_DONE, 0);
    CHECK(!strcmp(srv_[0].name, "Shelf") && srv_[0].dir[0] && strcmp(srv_[0].dir, "Shelf"), "renaming: %s, folder %s", srv_[0].name, srv_[0].dir);

    row(SET_SRV_LIB, 0);
    settle();
    CHECK(sheet_.kind == SH_CHOICE && sheet_.n == 3, "libraries: %d rows", sheet_.n);
    CHECK(pick(lib2), "no library %s", lib2);
    settle();
    CHECK(srv_songs_[0] == 1, "one library: %d songs, not 1", srv_songs_[0]);
    row(SET_SRV_LIB, 0);
    settle();
    pick("All");
    settle();
    CHECK(srv_songs_[0] == 3, "all libraries again: %d songs", srv_songs_[0]);

    row(SET_SRV_RATE, 0);
    CHECK(pick("192 kbps"), "no quality");
    row(SET_SRV_EVERY, 0);
    CHECK(pick("Never"), "no interval");
    fetch(key, "s1");
    CHECK(strstr(seen(), quality) != NULL, "didn't ask for 192 kbps");

    /* another address, same sign-in */
    row(SET_SRV_ADDR, 0);
    form("127.0.0.1:1", NULL, NULL);
    CHECK(TOP.v == V_SRV_ADD, "a dead address was taken");
    form(b, NULL, NULL);
    CHECK(on_server_page() && strstr(srv_[0].url, b), "not moved: %s", srv_[0].url);
    /* another account */
    row(SET_SRV_LOGIN, 0);
    form(NULL, "bob", "wrong");
    CHECK(TOP.v == V_SRV_ADD && !strcmp(srv_[0].user, "ann"), "a wrong password was taken");
    form(NULL, "bob", "two");
    CHECK(on_server_page() && !strcmp(srv_[0].user, "bob"), "account not changed");

    nsrv_ = 0;
    servers_reload();
    remote_server_key(&srv_[0], k2);
    CHECK(nsrv_ == 1 && !strcmp(key, k2), "its songs lost it: %s, %s", key, k2);
    CHECK(!strcmp(srv_[0].name, "Shelf") && srv_[0].rate == 192 && srv_[0].every == -1, "choices lost: %s %d %d", srv_[0].name, srv_[0].rate, srv_[0].every);
    fetch(key, "s2");

    /* the first account again, as a second server */
    pop();
    tap(A_SRV_ADD, 0);
    tap(A_SRV_TYPE, type);
    form(a, "ann", "one");
    CHECK(nsrv_ == 2, "%d servers, not 2", nsrv_);
    remote_server_key(&srv_[1], k2);
    CHECK(strcmp(key, k2), "two servers share one key");
    tap(A_SRV_MORE, 1);
    row(SET_SRV_ADDR, 0);
    form(b, "bob", "two");
    CHECK(TOP.v == V_SRV_ADD && nsrv_ == 2 && !strcmp(srv_[1].user, "ann"), "made the same as the other one");
    pop();
    row(SET_SRV_ON, 0);
    CHECK(srv_[1].off && !srv_[0].off, "switch");

    /* removing takes a second tap, and leaves nothing behind */
    pop();
    tap(A_SRV_MORE, 0);
    row(SET_SRV_REMOVE, 0);
    CHECK(nsrv_ == 2, "gone at the first tap");
    row(SET_SRV_REMOVE, 0);
    char p[400];
    snprintf(p, sizeof p, "%s/%s.tsv", REMOTE_DIR, key);
    CHECK(nsrv_ == 1 && TOP.v == V_SERVERS && access(p, F_OK), "not removed");
    snprintf(p, sizeof p, "%s/cache/%s", REMOTE_DIR, key);
    CHECK(access(p, F_OK), "its songs are still here");
    tap(A_SRV_MORE, 0);
    row(SET_SRV_REMOVE, 0);
    row(SET_SRV_REMOVE, 0);
    CHECK(!nsrv_, "second one not removed");
}

static void t_plex(void)
{
    char b[40];
    snprintf(b, sizeof b, "127.0.0.1:%d", port + 1);
    Server sv = { .type = SRV_PLEX, .name = "Den", .token = "ptok", .uid = "3" };
    snprintf(sv.url, sizeof sv.url, "http://127.0.0.1:%d", port);
    servers_save(&sv, 1);
    depth_ = 0;
    push(V_LIBRARY, 0);
    open_servers();
    tap(A_SRV_MORE, 0);
    CHECK(!row(SET_SRV_RATE, 0), "Plex can't convert, but offers it");
    row(SET_SRV_ADDR, 0);
    form(b, NULL, NULL);
    CHECK(strstr(srv_[0].url, b) && !strcmp(srv_[0].uid, "3"), "not moved: %s", srv_[0].url);
    CHECK(srv_songs_[0] == 2, "%d songs", srv_songs_[0]);
    row(SET_SRV_LIB, 0);
    settle();
    CHECK(sheet_.n == 2 && pick("Live"), "libraries");
    settle();
    CHECK(srv_songs_[0] == 1, "other library: %d songs", srv_songs_[0]);
    servers_save(NULL, 0);
    servers_reload();
}

static void ask_online(int kind, const char *id)
{
    OnlineStatus os;
    online_start(kind, id, "found", "found");
    for (int i = 0; i < 400; i++) {
        usleep(50000);
        online_status(&os);
        if (!os.busy) break;
    }
    CHECK(!os.busy && os.ok && os.n == 1, "%s: %s", kind == ON_SEARCH ? "search" : "radio", os.err);
}

/* A computer that is off must not stop the next helper from being asked. */
static void t_several_helpers(void)
{
    Server sv[2] = { { .type = SRV_HELPER, .name = "Off", .url = "http://127.0.0.1:1", .user = "a", .token = "t", .salt = "s" },
                     { .type = SRV_HELPER, .name = "On", .user = "a", .token = "t", .salt = "s" } };
    snprintf(sv[1].url, sizeof sv[1].url, "http://127.0.0.1:%d", port);
    servers_save(sv, 2);
    char key[12], id[40];
    ask_online(ON_SEARCH, NULL);
    remote_server_key(&sv[0], key);   /* a song of the one that is off goes by name */
    snprintf(id, sizeof id, "%s/zz1", key);
    ask_online(ON_RADIO, id);
    CHECK(strstr(seen(), "/sleeve/radio") && !strstr(seen(), "id=zz1"), "asked for another helper's song id");
    remote_server_key(&sv[1], key);
    snprintf(id, sizeof id, "%s/zz2", key);
    ask_online(ON_RADIO, id);
    CHECK(strstr(seen(), "id=zz2") != NULL, "didn't use its own song id");
    servers_save(NULL, 0);
}

/* argv: port [helper address and pairing code] */
static void t_helper(const char *addr, const char *code)
{
    Server sv;
    char err[200] = "", key[12], k2[12];
    CHECK(!remote_helper_pair(addr, code, &sv, err, sizeof err), "pair: %s", err);
    if (err[0]) return;
    servers_save(&sv, 1);
    depth_ = 0;
    push(V_LIBRARY, 0);
    open_servers();
    remote_server_key(&srv_[0], key);
    tap(A_SRV_MORE, 0);
    row(SET_SRV_OPTS, 0);
    settle();
    CHECK(srv_opts_.n >= 4, "helper settings: %d, %s", srv_opts_.n, srv_opts_err_);
    int was = srv_opts_.opt[1].on;
    row(SET_SRV_OPT, 1);
    settle();
    row(SET_SRV_HOURS, 0);
    CHECK(pick("Every 12 hours"), "no interval");
    settle();
    pop();
    srv_opts_.n = 0;
    row(SET_SRV_OPTS, 0);
    settle();
    CHECK(srv_opts_.opt[1].on == !was && srv_opts_.hours == 12, "the helper didn't keep it: %d %d", srv_opts_.opt[1].on, srv_opts_.hours);
    pop();
    /* the same helper under another name for the same computer */
    char to[80];
    snprintf(to, sizeof to, "localhost%s", strrchr(addr, ':'));
    row(SET_SRV_ADDR, 0);
    snprintf(add_text_[0], sizeof add_text_[0], "%s", to);
    CHECK(tap(A_HLP_NEXT, 0), "no Next");
    settle();
    remote_server_key(&srv_[0], k2);
    CHECK(on_server_page() && nsrv_ == 1 && strstr(srv_[0].url, "localhost") && !strcmp(key, k2), "not moved: %s", srv_[0].url);
    servers_save(NULL, 0);
}

int main(int argc, char **argv)
{
    port = atoi(argv[1]);
    mkdir_p(DATA_DIR);
    mkdir_p(MUSIC_DIR);
    if (screen_open() || fonts_load(getenv("SLEEVE_FONTS"))) return 1;
    settings_load();
    lib = library_load(NULL, NULL);
    folders_build();
    t_password_server(SRV_JELLYFIN, "Audiobooks", "AudioBitRate=192000");
    printf("%s  Jellyfin\n", fails ? "FAIL" : "ok  ");
    int f = fails;
    t_password_server(SRV_SUBSONIC, "Books", "maxBitRate=192");
    printf("%s  Subsonic\n", fails > f ? "FAIL" : "ok  ");
    f = fails;
    t_plex();
    printf("%s  Plex\n", fails > f ? "FAIL" : "ok  ");
    f = fails;
    t_several_helpers();
    printf("%s  several helpers, one off\n", fails > f ? "FAIL" : "ok  ");
    f = fails;
    if (argc > 3) { t_helper(argv[2], argv[3]); printf("%s  Sleeve Helper\n", fails > f ? "FAIL" : "ok  "); }
    printf("%d failed\n", fails);
    return fails != 0;
}
