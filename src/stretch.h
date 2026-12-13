/* Playback speed without changing the pitch (WSOLA), for speech. */
#ifndef SLEEVE_STRETCH_H
#define SLEEVE_STRETCH_H
#include <stdint.h>

#define STRETCH_IN  4096                  /* most frames stretch_run takes at once */
#define STRETCH_OUT (STRETCH_IN * 4)      /* room either call needs for its output */

void stretch_reset(double rate);          /* new file or place; rate 2.0 is twice as fast */
double stretch_rate(double rate);         /* changes it mid-file; frames taken in but not played yet */
long stretch_run(const int16_t *in, long n, int16_t *out);   /* stereo; frames written, can be 0 */
long stretch_flush(int16_t *out);         /* the tail, once the file has ended; then 0 */

#endif
