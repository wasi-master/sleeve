/* Named sound presets, and a sound of its own for each pair of headphones.
 *
 * The sound in use is always the one in settings.conf (cfg). SOUND_FILE holds
 * the others. Headphones are known by their Bluetooth name. Once a pair has
 * its own sound, the player puts it on when that pair connects, and goes back
 * to the shared sound for any other. The UI writes SOUND_FILE; the player only
 * reads it. */
#ifndef SLEEVE_SOUND_H
#define SLEEVE_SOUND_H

#include "settings.h"

#define SOUND_FILE DATA_DIR "/sound.tsv"
#define MAX_PRESETS 6   /* saved ones: what fits in the menu */

typedef struct { int bass, treble, balance, mono, pre, nband; EqBand band[EQ_MAX]; } Sound;

void sound_now(Sound *s);          /* from cfg */
/* One with the five usual bands, gains in whole dB: how presets were kept
 * before bands could move, and how the built-in ones are written. */
void sound_simple(Sound *s, int bass, const int eq[5], int treble);
int  sound_use(const Sound *s);    /* into cfg; 1 if that changed anything */
int  sound_same_tone(const Sound *a, const Sound *b);   /* equalizer, bass and treble only */

int  sound_presets(char names[][48], Sound *s, int max);
int  sound_preset_save(const char *name, const Sound *s);   /* replaces one of that name; -1 when full or unwritable */
int  sound_preset_delete(const char *name);

int  sound_device(const char *name, Sound *s);       /* 1 when these headphones have their own */
int  sound_device_set(const char *name, const Sound *s);   /* s NULL: they go back to the shared sound */
int  sound_shared(Sound *s);                         /* 1 when one is stored */
int  sound_shared_set(const Sound *s);

#endif
