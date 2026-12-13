/* Backups: make, list, put back, and refuse what is damaged or not ours. */
#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb/stb_image.h"
#include "../src/backup.c"
#include "../src/settings.h"
#include <signal.h>
#include <sys/resource.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

static void wr(const char *p, const char *s)
{
    char *d = path_dir(p);
    mkdir_p(d);
    free(d);
    FILE *f = fopen(p, "wb");
    fputs(s, f);
    fclose(f);
}
static int is(const char *p, const char *want)
{
    char *d;
    if (read_file(p, &d, NULL)) return !want;
    int same = want && !strcmp(d, want);
    if (!same) printf("    %s: %s\n", p, d);
    free(d);
    return same;
}

#define FEEDS "k\thttp://x/f\tShow\tBy\timg\t100\t200\t300\t4\nk2\thttp://y\tTwo\t\t\t1\t2\t3\t4"
#define FEEDS_BACK "k\thttp://x/f\tShow\tBy\timg\t100\t0\t300\t4\nk2\thttp://y\tTwo\t\t\t1\t0\t3\t4"

int main(void)
{
    char name[160], cmd[2000];
    Backup b[20];
    CHECK(!backup_list(b, 20));
    settings_reset();
    cfg.bass = 5; cfg.theme = THEME_DARK;
    settings_save();
    wr(FAV_FILE, "one.mp3\n");
    wr(DATA_DIR "/podcasts/feeds.tsv", FEEDS);
    wr(DATA_DIR "/servers.conf", "password=hunter2\n");
    wr(DATA_DIR "/daemon.log", "not this\n");
    wr(MUSIC_DIR "/Playlists/Été \xe2\x80\x94 mix.m3u", "a.mp3\n");
    wr(DATA_DIR "/history.tsv", "");
    CHECK(!backup_make("Sleeve", 0, name, sizeof name));
    CHECK(backup_list(b, 20) == 1 && !strcmp(b[0].version, SLEEVE_VERSION) && !b[0].signins && b[0].made > 1700000000);
    snprintf(cmd, sizeof cmd, "cd '%s' && unzip -tq '%s' >/dev/null && ! unzip -p '%s' | grep -q 'hunter2\\|not this'", BACKUP_DIR, name, name);
    CHECK(!system(cmd));

    /* changed, then put back; what the backup doesn't hold stays */
    cfg.bass = -3; cfg.theme = THEME_LIGHT;
    settings_save();
    wr(FAV_FILE, "two.mp3\n");
    unlink(MUSIC_DIR "/Playlists/Été \xe2\x80\x94 mix.m3u");
    wr(MUSIC_DIR "/Playlists/Later.m3u", "b.mp3\n");
    const char *err = backup_restore(name);
    CHECK(!err);
    if (err) printf("    %s\n", err);
    settings_load();
    CHECK(cfg.bass == 5 && cfg.theme == THEME_DARK);
    CHECK(is(FAV_FILE, "one.mp3\n") && is(MUSIC_DIR "/Playlists/Été \xe2\x80\x94 mix.m3u", "a.mp3\n") && is(MUSIC_DIR "/Playlists/Later.m3u", "b.mp3\n"));
    CHECK(is(DATA_DIR "/podcasts/feeds.tsv", FEEDS_BACK) && is(DATA_DIR "/servers.conf", "password=hunter2\n"));
    CHECK(access(FAV_FILE ".back", F_OK));

    /* the one it made first undoes it, sign-ins too */
    CHECK(backup_list(b, 20) == 2);
    int i = strncmp(b[0].name, "Before", 6) ? 1 : 0;
    CHECK(!strncmp(b[i].name, "Before restoring", 16) && b[i].signins);
    CHECK(!backup_restore(b[i].name) && is(FAV_FILE, "two.mp3\n"));

    /* zipped again by a computer: compressed, in a folder, with extras */
    snprintf(cmd, sizeof cmd, "cd '%s' && python3 -c 'import zipfile,sys\na=zipfile.ZipFile(sys.argv[1]); b=zipfile.ZipFile(\"again.zip\",\"w\",zipfile.ZIP_DEFLATED)\n"
             "for n in a.namelist(): b.writestr(\"out/\"+n,a.read(n))\nb.writestr(\"out/other.txt\",\"hi\"); b.close()' '%s'", BACKUP_DIR, name);
    CHECK(!system(cmd));
    CHECK(!backup_restore("again.zip") && is(FAV_FILE, "one.mp3\n") && access(DATA_DIR "/other.txt", F_OK));

    /* damage anywhere changes nothing */
    char *d;
    size_t n;
    if (read_file(BACKUP_DIR "/again.zip", &d, &n)) { printf("FAILED no zip\n"); return 1; }
    wr(FAV_FILE, "mine\n");
    srand(7);
    int taken = 0;
    for (int k = 0; k < 3000; k++) {
        Pack p;
        unsigned char *c = malloc(n);   /* its own block, so reading past the end shows */
        memcpy(c, d, n);
        size_t cut = k % 3 ? n : (size_t)rand() % n;
        for (int j = 0; j < 1 + k % 4; j++) c[rand() % n] = (unsigned char)rand();
        c = realloc(c, cut + !cut);
        if (!pack_read(&p, c, cut)) {
            taken++;
            for (int j = 0; j < p.n; j++) CHECK(!strstr(p.e[j].name, "..") );
        }
        pack_free(&p);
        free(c);
    }
    CHECK(taken < 1500);
    CHECK(backup_keep((unsigned char *)"hello", 5, name, sizeof name) && is(FAV_FILE, "mine\n"));
    int before = backup_list(b, 20);
    CHECK(!backup_keep((unsigned char *)d, n, name, sizeof name) && backup_list(b, 20) == before + 1);
    free(d);

    /* names that lead elsewhere are not taken */
    Zip z = { 0 };
    const char *note = "Sleeve backup\nformat=1\n";
    zip_add(&z, NOTE, note, strlen(note));
    zip_add(&z, "Playlists/../../evil.m3u", "x", 1);
    zip_add(&z, "Playlists/ok.m3u", "x", 1);
    uint32_t at = (uint32_t)z.out.n;
    put(&z.out, z.dir.d, z.dir.n);
    put32(&z.out, 0x06054b50); put32(&z.out, 0); put16(&z.out, 3); put16(&z.out, 3); put32(&z.out, (uint32_t)z.dir.n); put32(&z.out, at); put16(&z.out, 0);
    Pack p;
    CHECK(!pack_read(&p, z.out.d, z.out.n) && p.n == 2 && entry(&p, "Playlists/ok.m3u"));
    pack_free(&p);

    /* a full drive */
    signal(SIGXFSZ, SIG_IGN);
    struct rlimit r;
    getrlimit(RLIMIT_FSIZE, &r);
    r.rlim_cur = 0;
    setrlimit(RLIMIT_FSIZE, &r);
    err = backup_restore("again.zip");
    CHECK(err && strstr(err, "nothing was changed") && is(FAV_FILE, "mine\n"));
    r.rlim_cur = r.rlim_max;
    setrlimit(RLIMIT_FSIZE, &r);
    printf("%s\n", fails ? "FAILED" : "ok    backups: make, put back, damaged, full drive");
    return fails != 0;
}
