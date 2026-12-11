#include "features.h"
#include <string.h>
#include <stdlib.h>

void det_config_default(struct det_config *c)
{
    c->k_ll = 2.2;
    c->k_area = 1.8;
    c->persist = 8;        /* 1 s */
    c->release = 24;       /* 3 s */
    c->warmup = 80;        /* 10 s */
    c->trend_tau_s = 120.0;
}

void det_config_backup(struct det_config *c)
{
    det_config_default(c);
    c->k_ll = 2.8;
    c->k_area = 2.2;
    c->persist = 12;       /* 1.5 s */
}

void det_init(struct det_state *d, const struct det_config *c)
{
    memset(d, 0, sizeof *d);
    d->cfg = *c;
}

int det_push(struct det_state *d, const struct eeg_block *b)
{
    double ll = 0.0, area = 0.0, ll_s = 0.0, area_s = 0.0;
    int ch, i, start = 0;

    /* Per-block features, averaged over channels. */
    for (ch = 0; ch < EEG_NCH; ch++) {
        int prev;
        if (d->have_last) { prev = d->last[ch]; start = 0; }
        else              { prev = b->uv[0][ch]; start = 1; }
        for (i = start; i < EEG_BLOCK; i++) {
            ll += abs(b->uv[i][ch] - prev);
            prev = b->uv[i][ch];
        }
        for (i = 0; i < EEG_BLOCK; i++)
            area += abs(b->uv[i][ch]);
        d->last[ch] = b->uv[EEG_BLOCK - 1][ch];
    }
    d->have_last = 1;
    ll /= EEG_NCH;
    area /= EEG_NCH;

    /* Short-term window. */
    d->ll_hist[d->hist_i] = ll;
    d->area_hist[d->hist_i] = area;
    d->hist_i = (d->hist_i + 1) % DET_SHORT_BLOCKS;
    if (d->hist_n < DET_SHORT_BLOCKS) d->hist_n++;
    for (i = 0; i < d->hist_n; i++) { ll_s += d->ll_hist[i]; area_s += d->area_hist[i]; }
    ll_s /= d->hist_n;
    area_s /= d->hist_n;

    d->blocks++;

    /* Warm-up: learn the first trend as a plain running mean. */
    if (d->blocks <= d->cfg.warmup) {
        d->ll_trend += (ll - d->ll_trend) / d->blocks;
        d->area_trend += (area - d->area_trend) / d->blocks;
        d->ll_ratio = d->area_ratio = 1.0;
        return 0;
    }

    d->ll_ratio = d->ll_trend > 1e-9 ? ll_s / d->ll_trend : 0.0;
    d->area_ratio = d->area_trend > 1e-9 ? area_s / d->area_trend : 0.0;

    if (d->ll_ratio > d->cfg.k_ll && d->area_ratio > d->cfg.k_area) {
        d->above++;
        d->below = 0;
    } else {
        d->below++;
        d->above = 0;
        /* The trend follows the background only, never the seizure. */
        if (!d->active) {
            double a = (EEG_BLOCK_MS / 1000.0) / d->cfg.trend_tau_s;
            d->ll_trend += a * (ll - d->ll_trend);
            d->area_trend += a * (area - d->area_trend);
        }
    }

    if (!d->active && d->above >= d->cfg.persist) d->active = 1;
    if (d->active && d->below >= d->cfg.release) d->active = 0;
    return d->active;
}
