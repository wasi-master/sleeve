/* Sound shaping in the player: equalizer, bass, treble, balance, mono. */
#ifndef SLEEVE_DSP_H
#define SLEEVE_DSP_H
#include <stdint.h>

void dsp_configure(void);                       /* from cfg; call after settings change */
void dsp_process(int16_t *pcm, long frames);    /* stereo S16 at OUT_RATE, in place */

#endif
