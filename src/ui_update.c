/* Updates: a newer Sleeve-<version>.zip on the drive, sent from the upload
 * page or copied over USB. About & reset offers it; launch.sh puts it in place
 * once the screen is closed (package/install.sh) and opens Sleeve again. */

#ifdef SLEEVE_HOST
#define DRIVE DATA_DIR "/.."
#else
#define DRIVE "/mnt/us"
#endif
#define UPDATE_FILE DATA_DIR "/update"                 /* the zip to install, for launch.sh */
#define UPDATE_FAILED_FILE DATA_DIR "/update-failed"   /* what went wrong, from launch.sh */
#define UPDATE_CODE 42                                 /* what Sleeve exits with to ask for it */

static char upd_zip_[320], upd_ver_[16];

static long version_number(const char *s)
{
    int a = 0, b = 0, c = 0;
    if (sscanf(s, "%3d.%3d.%3d", &a, &b, &c) < 2) return 0;
    return a * 1000000L + b * 1000 + c;
}

/* The newest one that is newer than this. */
static void update_look(void)
{
    long best = version_number(SLEEVE_VERSION);
    upd_zip_[0] = upd_ver_[0] = 0;
    DIR *d = opendir(DRIVE);
    if (!d) return;
    for (struct dirent *e; (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        if (strncmp(e->d_name, "Sleeve-", 7) || !dot || strcasecmp(dot, ".zip")) continue;
        long v = version_number(e->d_name + 7);
        if (v <= best || strlen(e->d_name) > 200) continue;
        best = v;
        snprintf(upd_zip_, sizeof upd_zip_, "%s/%s", DRIVE, e->d_name);
        snprintf(upd_ver_, sizeof upd_ver_, "%ld.%ld.%ld", v / 1000000, v / 1000 % 1000, v % 1000);
    }
    closedir(d);
}

/* As Sleeve opens: how the last one went, or that one is waiting. */
static void update_greet(void)
{
    char *d;
    if (!read_file(UPDATE_FAILED_FILE, &d, NULL)) {
        unlink(UPDATE_FAILED_FILE);
        d[strcspn(d, "\n")] = 0;
        if (d[0]) toast("%s", d);
        free(d);
        return;
    }
    update_look();
    if (upd_zip_[0]) toast("Sleeve %s is ready to install in Settings, About", upd_ver_);
}

static int update_start(void)
{
    if (access(upd_zip_, F_OK)) { update_look(); toast("The update isn't on the Kindle any more"); return 0; }
    FILE *f = fopen(UPDATE_FILE ".tmp", "w");
    if (f) fputs(upd_zip_, f);
    if (!f || commit_file(f, UPDATE_FILE ".tmp", UPDATE_FILE)) { toast("The Kindle is full"); return 0; }
    player_quit();
    exit_code_ = UPDATE_CODE;
    quit_ = 1;
    return 1;
}
