/* The phone page's podcast, radio and scrobbling calls, served by the upload
 * server (upload.c) while the Upload screen is open. */
#ifndef SLEEVE_PHONE_H
#define SLEEVE_PHONE_H

#include <stddef.h>

/* Handles /api/<target> for those features. Returns the HTTP status and a
 * malloc'd JSON body in *out, or 0 when the target isn't one of these. */
int phone_api(const char *method, const char *target, const char *body, size_t len, char **out);
int phone_take_changed(void);   /* 1 once after podcasts or stations changed */

#endif
