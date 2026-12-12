/* Guardian safety rules. Pure C, no OS calls: time is passed in, so the
 * same code runs on QNX and in the unit tests on any host. */
#ifndef TETHER_RULES_H
#define TETHER_RULES_H

#include "tether.h"

struct g_limits {
    uint32_t amp_max_ua;        /* hard amplitude ceiling                 */
    uint32_t pw_min_us, pw_max_us;
    uint32_t freq_min_hz, freq_max_hz;
    uint32_t dur_max_ms;        /* longest burst                          */
    uint64_t charge_max_pc;     /* charge per phase = amp_ua * pw_us (pC) */
    uint32_t min_gap_ms;        /* between therapy starts                 */
    uint32_t episode_max;       /* therapies per episode                  */
    uint32_t episode_reset_ms;  /* quiet time that ends an episode        */
    uint32_t day_max;           /* therapies per 24 h                     */
    uint32_t stale_ms;          /* oldest EEG a request may rest on       */
    uint64_t batt_full_pc;      /* charge a full battery can deliver (pC) */
    uint32_t batt_low_pct;      /* at or below this, save energy          */
    uint32_t episode_max_low;   /* therapies per episode on a low battery */
    uint32_t unconfirmed_gap_ms;/* between early, unconfirmed therapies   */
};

struct g_state {
    int64_t  last_therapy_ms;   /* last confirmed therapy; -1 = none yet  */
    int64_t  last_pulse_ms;     /* last therapy of either kind            */
    int64_t  last_unconfirmed_ms;
    uint32_t episode_count;
    int64_t  day_start_ms;      /* -1 = window not started */
    uint32_t day_count;
    uint64_t batt_used_pc;      /* charge delivered so far; 0 = full      */
    /* statistics */
    uint32_t n_accept, n_clip, n_reject, n_unconfirmed;
    uint32_t n_reason[R_REASON_COUNT];
};

/* Illustrative limits for the simulation. They are NOT clinical values. */
void g_limits_default(struct g_limits *l);
void g_state_init(struct g_state *s);

/* Checks one request. On V_ACCEPT or V_CLIP, *out holds the parameters to
 * deliver and the state is updated. On V_REJECT nothing is delivered.
 * age_ms is how old the EEG behind the request is. */
enum tether_verdict g_evaluate(const struct g_limits *l, struct g_state *s,
                               const struct stim_params *req, int64_t age_ms,
                               int64_t now_ms, struct stim_params *out,
                               enum tether_reason *reason);

/* The same, for a request that may be unconfirmed: it rests on the detector's
 * fast alarm only. One such early therapy is allowed every
 * unconfirmed_gap_ms, so a false alarm costs a single pulse. It does not use
 * up the episode's budget, which stays reserved for a confirmed seizure. */
enum tether_verdict g_evaluate_req(const struct g_limits *l, struct g_state *s,
                                   const struct stim_params *req, int confirmed,
                                   int64_t age_ms, int64_t now_ms,
                                   struct stim_params *out, enum tether_reason *reason);

/* Simulated implant battery. A low battery never costs a seizure its first
 * therapy: it only trims the follow-up therapies in the same episode. */
void g_battery_set(const struct g_limits *l, struct g_state *s, uint32_t pct);
uint32_t g_battery_permille(const struct g_limits *l, const struct g_state *s);
int g_battery_low(const struct g_limits *l, const struct g_state *s);

/* True if every field of p is inside the limits. Used by tests to prove
 * that nothing unsafe is ever delivered. */
int g_params_safe(const struct g_limits *l, const struct stim_params *p);

#endif
