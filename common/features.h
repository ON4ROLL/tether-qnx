/* Rule-based seizure detector: line length and area, each compared with
 * its own slow trend. This mirrors the style of detector used in today's
 * responsive neurostimulators. Pure C, shared by the untrusted detector
 * process and the guardian's small backup detector. */
#ifndef TETHER_FEATURES_H
#define TETHER_FEATURES_H

#include "tether.h"

#define DET_SHORT_BLOCKS 16      /* 2 s short-term window */

/* The rule reads the first four channels only (the two temporal pairs on
 * each side), which is what its thresholds were set on. The learned model in
 * ml.c reads all of them. */
#define DET_NCH 4

struct det_config {
    double k_ll;          /* line length must exceed k_ll * trend     */
    double k_area;        /* area must exceed k_area * trend          */
    int    persist;       /* blocks above threshold before detecting  */
    int    release;       /* blocks below threshold that end an event */
    int    warmup;        /* blocks used to learn the first trend     */
    double trend_tau_s;   /* time constant of the slow trend          */
};

struct det_state {
    struct det_config cfg;
    double ll_hist[DET_SHORT_BLOCKS], area_hist[DET_SHORT_BLOCKS];
    int    hist_n, hist_i;
    double ll_trend, area_trend;
    int16_t last[DET_NCH];
    int    have_last;
    int    blocks;        /* blocks seen */
    int    above, below;
    int    active;        /* 1 while an event is in progress */
    double ll_ratio, area_ratio;   /* latest values, for telemetry */
};

void det_config_default(struct det_config *c);
void det_config_backup(struct det_config *c);   /* stricter: fewer false alarms */
void det_init(struct det_state *d, const struct det_config *c);

/* Feed one block. Returns 1 while a seizure event is active. */
int det_push(struct det_state *d, const struct eeg_block *b);

#endif
