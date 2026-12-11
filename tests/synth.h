/* Synthetic EEG for host tests: background noise plus a rhythmic,
 * high-amplitude burst standing in for a seizure. */
#ifndef TETHER_SYNTH_H
#define TETHER_SYNTH_H
#include "../common/tether.h"
#include <math.h>
#include <stdlib.h>

static inline double synth_noise(void)
{
    /* sum of uniforms: roughly Gaussian, unit-ish variance */
    double s = 0; int i;
    for (i = 0; i < 6; i++) s += (double)rand() / RAND_MAX - 0.5;
    return s * 1.41;
}

/* Fill block number `seq`; seizure covers [sz_start_s, sz_end_s). */
static inline void synth_block(struct eeg_block *b, uint32_t seq,
                               double sz_start_s, double sz_end_s)
{
    int i, ch;
    b->seq = seq;
    b->first_sample = seq * EEG_BLOCK;
    b->label = 0;
    for (i = 0; i < EEG_BLOCK; i++) {
        double t = (double)(seq * EEG_BLOCK + i) / EEG_FS;
        int in_sz = t >= sz_start_s && t < sz_end_s;
        if (in_sz) b->label = 1;
        for (ch = 0; ch < EEG_NCH; ch++) {
            double v = 20.0 * synth_noise() + 15.0 * sin(2 * M_PI * 10.0 * t + ch);
            if (in_sz)
                v += 180.0 * sin(2 * M_PI * 6.0 * t + 0.4 * ch)
                   + 90.0 * sin(2 * M_PI * 14.0 * t) + 60.0 * synth_noise();
            b->uv[i][ch] = (int16_t)v;
        }
    }
}
#endif
