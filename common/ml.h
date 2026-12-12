/* Small learned seizure detector: band power and line length per channel,
 * each relative to its own slow baseline, fed to a tiny neural network.
 * Used only by the UNTRUSTED detector process. The guardian never depends on
 * it; its backup stays the fixed rule in features.c.
 *
 * tools/train_ml.py calls this same file for its features, so what is trained
 * on is exactly what runs on the target. Weights live in ml_weights.h. */
#ifndef TETHER_ML_H
#define TETHER_ML_H

#include "tether.h"

#define ML_BANDS   4                          /* 1-4, 4-8, 8-13, 13-30 Hz */
#define ML_RAW     (EEG_NCH * (ML_BANDS + 1)) /* bands + line length      */
#define ML_FEATS   (ML_RAW * 2)               /* 2 s and 6 s windows      */
#define ML_HIST    48                         /* blocks in the long window */
#define ML_SHORT   16
#define ML_WARMUP  80                         /* same as the rule: 10 s   */
#define ML_HIDDEN  8

struct ml_state {
    double  z[EEG_NCH][ML_BANDS][2][2];       /* biquad memory */
    float   hist[ML_HIST][ML_RAW];
    int     hist_n, hist_i, blocks;
    double  base[ML_RAW];
    int16_t last[EEG_NCH];
    int     have_last;
    float   feat[ML_FEATS];
    float   score;                            /* 0..1, latest block */
    int     above, below, active;
};

void ml_init(struct ml_state *m);
/* Update feat[]. Returns 1 once warmed up, 0 before. */
int  ml_features(struct ml_state *m, const struct eeg_block *b);
/* Feed one block. Returns 1 while a seizure event is active. */
int  ml_push(struct ml_state *m, const struct eeg_block *b);

#endif
