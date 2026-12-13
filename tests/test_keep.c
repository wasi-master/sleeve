/* Play counts, bookmarks' helpers and kept sounds: the files behind them.
 * With "net" as its argument it also asks the real services. */
#include "../src/common.h"
#include "../src/lookup.h"
#include "../src/plays.h"
#include "../src/sound.h"
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

static void add(const char *line) { FILE *f = fopen(PLAYS_FILE, "a"); fputs(line, f); fclose(f); }

int main(int argc, char **argv)
{
    mkdir_p(DATA_DIR);
    PlayCount *p;
    add("1\t100\t/m/a.mp3\n1\t200\t/m/b.mp3\n1\t300\t/m/a.mp3\nrubbish\n1\t5");
    int n = plays_load(&p);
    CHECK(n == 2 && !strcmp(p[0].path, "/m/a.mp3") && p[0].count == 2 && p[0].last == 300 && p[1].count == 1);
    plays_free(p, n);
    add("\n");
    for (int i = 0; i < 9000; i++) add("1\t400\t/m/c.mp3\n");
    plays_compact();
    n = plays_load(&p);
    CHECK(n == 3 && p[2].count == 9000 && p[0].count == 2);
    plays_free(p, n);

    Sound a, b;
    sound_simple(&a, 5, (int[]){ 1, 2, 3, 4, 5 }, -3);
    a.balance = 2; a.mono = 1;
    char names[MAX_PRESETS][48];
    Sound v[MAX_PRESETS];
    CHECK(!sound_device("Buds", &b) && !sound_shared(&b) && !sound_device("", &b));
    CHECK(!sound_device_set("Bu\tds \xc3\xa9", &a));
    CHECK(sound_device("Bu\tds \xc3\xa9", &b) && !memcmp(&a, &b, sizeof a));
    CHECK(!sound_shared_set(&a) && sound_shared(&b));
    for (int i = 0; i < MAX_PRESETS; i++) { char nm[16]; snprintf(nm, sizeof nm, "P%d", i); a.bass = i; CHECK(!sound_preset_save(nm, &a)); }
    CHECK(sound_preset_save("one more", &a) == -1);
    a.bass = 9;
    CHECK(!sound_preset_save("P2", &a));   /* replacing is fine when full */
    CHECK(sound_presets(names, v, MAX_PRESETS) == MAX_PRESETS && v[2].bass == 9 && !strcmp(names[2], "P2"));
    CHECK(!sound_preset_delete("P0") && sound_presets(names, v, MAX_PRESETS) == MAX_PRESETS - 1);
    CHECK(!sound_device_set("Bu\tds \xc3\xa9", NULL) && !sound_device("Bu\tds \xc3\xa9", &b) && sound_shared(&b));

    CHECK(lookup_match("Beyonc\xc3\xa9", "beyonce") == 2);
    CHECK(lookup_match("Don't Stop", "Don\xe2\x80\x99t stop") == 2);
    CHECK(lookup_match("The Wall", "Wall") == 2);
    CHECK(lookup_match("Simon & Garfunkel", "Simon and Garfunkel") == 2);
    CHECK(lookup_match("Abbey Road", "Abbey Road (Remastered)") == 1);
    CHECK(lookup_match("Get Lucky - Single", "Get Lucky") == 1);
    CHECK(!lookup_match("Greatest Hits", "Greatest Hits II"));
    CHECK(!lookup_match("", "") && !lookup_match("(Live)", "(Demo)"));
    CHECK(lookup_match("\xe5\xa4\x9c\xe3\x81\xab", "\xe5\xa4\x9c\xe3\x81\xab") == 2);

    if (argc > 1) {
        LookDone d;
        lookup_cover(1, "Daft Punk", "Random Access Memories", 1);
        lookup_cover(2, "Nobody Qwv", "Nothing Xqz", 1);
        lookup_lyrics("/m/a.mp3", "Daft Punk feat. Pharrell Williams", "Get Lucky", "Random Access Memories", 369, 1);
        lookup_lyrics("/m/b.mp3", "Nobody Qwv", "Zzyx Qqq", "Nothing Xqz", 100, 1);
        for (int got = 0, t = 0; got < 4 && t < 900; t++) {
            if (!lookup_next(&d)) { usleep(100000); continue; }
            got++;
            printf("%s %-24s -> %s %s\n", d.kind == LOOK_COVER ? "cover " : "lyrics", d.name,
                   d.result == LOOK_FOUND ? "found" : d.result == LOOK_NONE ? "none" : "failed", d.err);
            CHECK(d.result == (d.key == 1 || strstr(d.path, "a.mp3") ? LOOK_FOUND : LOOK_NONE));
        }
        char f[300];
        lookup_cover_path(2, f, sizeof f);
        CHECK(lookup_missed(f));
        system("ls -la " FOUND_DIR "/covers " FOUND_DIR "/lyrics; file " FOUND_DIR "/covers/*.jpg; head -c 120 " FOUND_DIR "/lyrics/*.lrc");
    }
    printf("%s\n", fails ? "FAILED" : "ok    plays, sounds, matching");
    return fails != 0;
}
