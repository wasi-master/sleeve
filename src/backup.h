/* Backups: one ordinary zip with the settings, favourites, playlists, history,
 * podcasts and stations in it, kept where a computer can see it. */
#ifndef SLEEVE_BACKUP_H
#define SLEEVE_BACKUP_H

#include <stddef.h>

#ifndef BACKUP_DIR
#ifdef SLEEVE_HOST
#define BACKUP_DIR DATA_DIR "/../Sleeve backups"
#else
#define BACKUP_DIR "/mnt/us/Sleeve backups"
#endif
#endif
#define BACKUP_MAX (32 << 20)

typedef struct {
    char name[128];       /* the file's name in BACKUP_DIR */
    long long size;
    long made;            /* when, from the note inside */
    char version[16];     /* the Sleeve that made it */
    int signins;          /* holds passwords */
} Backup;

/* Makes one in BACKUP_DIR. what starts the file's name. 0 on success, with
 * the file's name in name. */
int backup_make(const char *what, int signins, char *name, size_t cap);
/* The same as bytes, for the phone page. Free it. */
int backup_bytes(int signins, unsigned char **out, size_t *len);
/* Those in BACKUP_DIR, newest first; returns how many. */
int backup_list(Backup *out, int max);
/* Checks bytes from elsewhere and keeps them in BACKUP_DIR. NULL when it did,
 * or what is wrong with them. */
const char *backup_keep(const unsigned char *d, size_t n, char *name, size_t cap);
/* Puts everything in a backup back; what it doesn't hold stays. Reads and
 * checks all of it first. The player must not be running, as it saves its own
 * files when it stops. Returns NULL, or what went wrong. */
const char *backup_restore(const char *name);

#endif
