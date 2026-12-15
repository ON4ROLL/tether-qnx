/* Small learned seizure detector: band power and line length per channel,
 * each relative to its own slow baseline, fed to a tiny neural network.
 * Used only by the UNTRUSTED detector process. The guardian never depends on
 * it; its backup stays the fixed rule in features.c.
 *
 * tools/train_ml.py calls this same file for its features, so what is trained
 * on is exactly what runs on the target. Each patient has their own weights,
 * in ml_weights_<patient>.h, because a model trained on one person does not
 * carry over to another. */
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
/* The fast alarm fires on any single block scoring above this. It is quick
 * and often wrong, so the guardian lets it buy one early pulse and no more. */
#define ML_EARLY   0.5f

struct ml_model {
    const char *name;                         /* the patient it was trained on */
    float threshold;
    int   persist, release;                   /* blocks */
    float mean[ML_FEATS], istd[ML_FEATS];
    float w1[ML_HIDDEN][ML_FEATS], b1[ML_HIDDEN], w2[ML_HIDDEN], b2;
};

struct ml_state {
    const struct ml_model *model;
    double  z[EEG_NCH][ML_BANDS][2][2];       /* biquad memory */
    float   hist[ML_HIST][ML_RAW];
    int     hist_n, hist_i, blocks;
    double  base[ML_RAW];
    int16_t last[EEG_NCH];
    int     have_last;
    float   feat[ML_FEATS];
    float   score;                            /* 0..1, latest block */
    int     above, below, active;
    int     early;                            /* fast alarm: this block's score alone */
};

/* Starts with the first model. ml_select() switches to the one trained on the
 * named patient and returns 1, or returns 0 and changes nothing. */
void ml_init(struct ml_state *m);
int  ml_select(struct ml_state *m, const char *patient);
/* Update feat[]. Returns 1 once warmed up, 0 before. */
int  ml_features(struct ml_state *m, const struct eeg_block *b);
/* Feed one block. Returns 1 while a seizure event is active (the careful
 * alarm) and sets early. */
int  ml_push(struct ml_state *m, const struct eeg_block *b);

#endif
