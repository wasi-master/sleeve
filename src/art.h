/* Album art: real covers dithered to 16 grays, or drawn sleeves when there is none. */
#ifndef SLEEVE_ART_H
#define SLEEVE_ART_H

#include <cairo.h>
#include "library.h"

/* Square cover for an album at size x size. Cached; do not destroy. */
cairo_surface_t *art_album(Library *lib, int album, int size);
/* A drawn sleeve for anything without art (playlists, untagged albums). Cached. */
cairo_surface_t *art_drawn(uint32_t key, const char *title, const char *artist, int size, int label);
/* A picture file (a podcast's cover, a station's logo), cropped square. Falls
 * back to a drawn sleeve while the file is missing or unreadable. Cached. */
cairo_surface_t *art_image(const char *file, const char *title, const char *sub, int size);
/* Drops cached covers: call when memory matters or the library changes. */
void art_flush(void);
/* The same for one album, and its dithered copies on disk: its cover changed. */
void art_forget(uint32_t key);

#endif
