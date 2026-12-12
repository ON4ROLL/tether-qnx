#include "ml.h"
#include "ml_weights_chb01.h"
#include "ml_weights_chb03.h"
#include "ml_weights_chb05.h"
#include "ml_weights_chb08.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(ML_WARMUP <= DET_MAX_WARMUP && ML_PERSIST_chb01 <= DET_MAX_PERSIST &&
               ML_PERSIST_chb03 <= DET_MAX_PERSIST && ML_PERSIST_chb05 <= DET_MAX_PERSIST &&
               ML_PERSIST_chb08 <= DET_MAX_PERSIST,
               "the guardian would trust this detector before it is ready");

static const struct ml_model *const MODELS[] = { &ML_MODEL_chb01, &ML_MODEL_chb03, &ML_MODEL_chb05, &ML_MODEL_chb08 };

#define BASE_TAU_S 120.0
#define BASE_STEP  0.7        /* limits how fast a seizure can pull the baseline */

/* 4th-order Butterworth band-pass at 256 Hz as two biquads {b0,b1,b2,a1,a2}:
 * scipy.signal.butter(2, [lo, hi], 'bandpass', fs=256, output='sos'). */
static const double SOS[ML_BANDS][2][5] = {
    {{ 0.0012877837245820242, 0.0025755674491640484, 0.0012877837245820242, -1.9171359634707388, 0.9243136685300225 },
     { 1, -2, 1, -1.9741260822444817, 0.97489432799053177 }},
    {{ 0.0022515826568466316, 0.0045031653136932632, 0.0022515826568466316, -1.8863009417185073, 0.91699885174524765 },
     { 1, -2, 1, -1.9378731864318928, 0.94914783786257884 }},
    {{ 0.0034606847613782533, 0.0069213695227565066, 0.0034606847613782533, -1.8194012944310902, 0.90346240015119472 },
     { 1, -2, 1, -1.8880332558077908, 0.93050452341881718 }},
    {{ 0.033341229996559779, 0.066682459993119558, 0.033341229996559779, -1.3243425329304959, 0.68484988527724411 },
     { 1, -2, 1, -1.6969755679089358, 0.80973431561413634 }}
};

void ml_init(struct ml_state *m) { memset(m, 0, sizeof *m); m->model = MODELS[0]; }

int ml_select(struct ml_state *m, const char *patient)
{
    size_t i;
    for (i = 0; i < sizeof MODELS / sizeof MODELS[0]; i++)
        if (strcmp(MODELS[i]->name, patient) == 0) { m->model = MODELS[i]; return 1; }
    return 0;
}

int ml_features(struct ml_state *m, const struct eeg_block *b)
{
    float *row = m->hist[m->hist_i];
    int ch, k, s, i, j, f;

    for (ch = 0; ch < EEG_NCH; ch++) {
        double ll = 0.0;
        int prev = m->have_last ? m->last[ch] : b->uv[0][ch];
        for (i = 0; i < EEG_BLOCK; i++) { ll += abs(b->uv[i][ch] - prev); prev = b->uv[i][ch]; }
        m->last[ch] = (int16_t)prev;
        row[ch * (ML_BANDS + 1)] = (float)(ll / EEG_BLOCK);
        for (k = 0; k < ML_BANDS; k++) {
            double p = 0.0;
            for (i = 0; i < EEG_BLOCK; i++) {
                double x = b->uv[i][ch];
                for (s = 0; s < 2; s++) {
                    const double *c = SOS[k][s];
                    double *z = m->z[ch][k][s], y = c[0] * x + z[0];
                    z[0] = c[1] * x - c[3] * y + z[1];
                    z[1] = c[2] * x - c[4] * y;
                    x = y;
                }
                p += x * x;
            }
            row[ch * (ML_BANDS + 1) + 1 + k] = (float)(p / EEG_BLOCK);
        }
    }
    m->have_last = 1;
    m->hist_i = (m->hist_i + 1) % ML_HIST;
    if (m->hist_n < ML_HIST) m->hist_n++;
    m->blocks++;

    for (f = 0; f < ML_RAW; f++) {
        double sum = 0.0, sum_short = 0.0, s2, s6, d;
        int n = m->hist_n < ML_SHORT ? m->hist_n : ML_SHORT;
        /* Power is squared amplitude, so halve its log to match line length. */
        int half = f % (ML_BANDS + 1) ? 2 : 1;
        for (j = 0; j < m->hist_n; j++) {
            sum += m->hist[(m->hist_i - 1 - j + 2 * ML_HIST) % ML_HIST][f];
            if (j == n - 1) sum_short = sum;
        }
        s2 = log(sum_short / n + 0.01) / half;
        s6 = log(sum / m->hist_n + 0.01) / half;
        if (m->blocks <= ML_WARMUP) {
            m->base[f] += (s2 - m->base[f]) / m->blocks;
        } else {
            d = s2 - m->base[f];
            if (d > BASE_STEP) d = BASE_STEP;
            if (d < -BASE_STEP) d = -BASE_STEP;
            m->base[f] += (EEG_BLOCK_MS / 1000.0) / BASE_TAU_S * d;
        }
        m->feat[f] = (float)(s2 - m->base[f]);
        m->feat[ML_RAW + f] = (float)(s6 - m->base[f]);
    }
    return m->blocks > ML_WARMUP;
}

static float net(const struct ml_model *w, const float *x)
{
    float out = w->b2;
    int h, f;
    for (h = 0; h < ML_HIDDEN; h++) {
        float a = w->b1[h];
        for (f = 0; f < ML_FEATS; f++) a += w->w1[h][f] * (x[f] - w->mean[f]) * w->istd[f];
        out += w->w2[h] * tanhf(a);
    }
    return 1.0f / (1.0f + expf(-out));
}

int ml_push(struct ml_state *m, const struct eeg_block *b)
{
    if (!ml_features(m, b)) { m->score = 0.0f; m->early = 0; return 0; }
    m->score = net(m->model, m->feat);
    m->early = m->score > ML_EARLY;
    if (m->score > m->model->threshold) { m->above++; m->below = 0; }
    else                                { m->below++; m->above = 0; }
    if (!m->active && m->above >= m->model->persist) m->active = 1;
    if (m->active && m->below >= m->model->release) m->active = 0;
    return m->active;
}
