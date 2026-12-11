/* Host-side replay: run the detector and the guardian rules over a .teeg
 * recording in simulated time, with no QNX involved. Use it to tune the
 * detector thresholds on real recordings before deploying.
 *
 *   make sim && ./build/host/sim_host data/chb01_03.teeg [k_ll k_area]
 *
 * This checks the logic only. Timing, isolation and restart behaviour are
 * properties of the QNX build and are measured on the target.
 */
#include "../common/rules.h"
#include "../common/features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    struct teeg_header h;
    struct det_config cfg;
    struct det_state det;
    struct g_limits lim;
    struct g_state st;
    struct eeg_block b;
    FILE *f;
    uint32_t seq = 0, i;
    int was = 0, episode = 0, events = 0, hits = 0, false_events = 0;
    int64_t last_req = -1000000;

    if (argc < 2) { fprintf(stderr, "usage: sim_host file.teeg [k_ll k_area]\n"); return 2; }
    f = fopen(argv[1], "rb");
    if (!f || fread(&h, sizeof h, 1, f) != 1 || h.magic != TEEG_MAGIC || h.nch != EEG_NCH) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 1;
    }
    det_config_default(&cfg);
    if (argc >= 4) { cfg.k_ll = atof(argv[2]); cfg.k_area = atof(argv[3]); }
    det_init(&det, &cfg);
    g_limits_default(&lim);
    g_state_init(&st);
    printf("%s: %.0f s, %u annotated seizure(s), k_ll=%.2f k_area=%.2f\n", argv[1],
           (double)h.nsamples / EEG_FS, h.nseizures, cfg.k_ll, cfg.k_area);
    for (i = 0; i < h.nseizures; i++)
        printf("  annotated seizure %u: %.1f s to %.1f s\n", i + 1,
               (double)h.seizure[i][0] / EEG_FS, (double)h.seizure[i][1] / EEG_FS);

    memset(&b, 0, sizeof b);
    while (fread(b.uv, sizeof b.uv, 1, f) == 1) {
        double t = (double)(seq + 1) * EEG_BLOCK / EEG_FS;      /* end of block */
        int64_t now = (int64_t)(t * 1000);
        int active, in_sz = 0;
        uint32_t s0 = seq * EEG_BLOCK;

        for (i = 0; i < h.nseizures; i++)
            /* count a detection up to 10 s after the annotated end as a hit */
            if (s0 + EEG_BLOCK > h.seizure[i][0] && s0 < h.seizure[i][1] + 10 * EEG_FS) in_sz = 1;
        b.seq = seq++;
        active = det_push(&det, &b);
        if (active && !was) {
            double onset = -1;
            for (i = 0; i < h.nseizures; i++)
                if (s0 + EEG_BLOCK > h.seizure[i][0] && s0 < h.seizure[i][1] + 10 * EEG_FS)
                    onset = (double)h.seizure[i][0] / EEG_FS;
            events++;
            episode = 0;
            if (in_sz) { hits++; printf("  DETECT at %.2f s (%.2f s after annotated onset), ll=%.1fx area=%.1fx\n",
                                        t, t - onset, det.ll_ratio, det.area_ratio); }
            else { false_events++; printf("  detect at %.2f s OUTSIDE any annotated seizure, ll=%.1fx area=%.1fx\n",
                                          t, det.ll_ratio, det.area_ratio); }
        }
        if (!active && was) printf("  event ends at %.2f s\n", t);
        was = active;
        if (active && episode < 5 && now - last_req >= 2100) {
            struct stim_params p = { 1000, 160, 200, 100 }, out;
            enum tether_reason r;
            enum tether_verdict v = g_evaluate(&lim, &st, &p, 0, now, &out, &r);
            printf("    request at %.2f s -> %s (%s)\n", t, tether_verdict_str(v), tether_reason_str(r));
            last_req = now;
            episode++;
        }
    }
    fclose(f);
    printf("summary: %d event(s), %d on annotated seizures, %d outside; %u pulse(s) granted, %u rejected\n",
           events, hits, false_events, st.n_accept + st.n_clip, st.n_reject);
    return 0;
}
