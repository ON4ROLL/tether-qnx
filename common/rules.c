#include "rules.h"
#include <string.h>

#define DAY_MS (24LL * 60 * 60 * 1000)

void g_limits_default(struct g_limits *l)
{
    l->amp_max_ua       = 6000;      /* 6 mA                    */
    l->pw_min_us        = 40;
    l->pw_max_us        = 1000;
    l->freq_min_hz      = 1;
    l->freq_max_hz      = 333;
    l->dur_max_ms       = 5000;
    l->charge_max_pc    = 1200000;   /* 1.2 uC per phase        */
    l->min_gap_ms       = 2000;
    l->episode_max      = 5;
    l->episode_reset_ms = 30000;
    l->day_max          = 1000;
    l->stale_ms         = 250;
}

void g_state_init(struct g_state *s)
{
    memset(s, 0, sizeof *s);
    s->last_therapy_ms = -1;
    s->day_start_ms = -1;
}

int g_params_safe(const struct g_limits *l, const struct stim_params *p)
{
    if (p->amp_ua == 0 || p->amp_ua > l->amp_max_ua) return 0;
    if (p->pw_us < l->pw_min_us || p->pw_us > l->pw_max_us) return 0;
    if (p->freq_hz < l->freq_min_hz || p->freq_hz > l->freq_max_hz) return 0;
    if (p->dur_ms == 0 || p->dur_ms > l->dur_max_ms) return 0;
    if ((uint64_t)p->amp_ua * p->pw_us > l->charge_max_pc) return 0;
    return 1;
}

static enum tether_verdict reject(struct g_state *s, enum tether_reason r,
                                  enum tether_reason *reason)
{
    s->n_reject++;
    s->n_reason[r]++;
    *reason = r;
    return V_REJECT;
}

enum tether_verdict g_evaluate(const struct g_limits *l, struct g_state *s,
                               const struct stim_params *req, int64_t age_ms,
                               int64_t now_ms, struct stim_params *out,
                               enum tether_reason *reason)
{
    struct stim_params p = *req;
    enum tether_reason clip = R_NONE;

    memset(out, 0, sizeof *out);

    /* 1. Requests that make no sense are refused outright. */
    if (p.amp_ua == 0 || p.dur_ms == 0 ||
        p.pw_us < l->pw_min_us || p.pw_us > l->pw_max_us ||
        p.freq_hz < l->freq_min_hz || p.freq_hz > l->freq_max_hz)
        return reject(s, R_BAD_PARAMS, reason);

    /* 2. The decision must rest on fresh EEG. A negative age means the
     *    timestamp is in the future, which is just as untrustworthy. */
    if (age_ms < 0 || age_ms > (int64_t)l->stale_ms)
        return reject(s, R_STALE, reason);

    /* 3. Rate limits. */
    if (s->last_therapy_ms >= 0) {
        int64_t since = now_ms - s->last_therapy_ms;
        if (since >= (int64_t)l->episode_reset_ms)
            s->episode_count = 0;
        if (since < (int64_t)l->min_gap_ms)
            return reject(s, R_MIN_GAP, reason);
    }
    if (s->episode_count >= l->episode_max)
        return reject(s, R_EPISODE_CAP, reason);
    if (s->day_start_ms < 0 || now_ms - s->day_start_ms >= DAY_MS) {
        s->day_start_ms = now_ms;
        s->day_count = 0;
    }
    if (s->day_count >= l->day_max)
        return reject(s, R_DAILY_CAP, reason);

    /* 4. Strength limits: deliver a weaker pulse, never a stronger one. */
    if (p.amp_ua > l->amp_max_ua) {
        p.amp_ua = l->amp_max_ua;
        clip = R_CLIP_AMPLITUDE;
    }
    if ((uint64_t)p.amp_ua * p.pw_us > l->charge_max_pc) {
        p.pw_us = (uint32_t)(l->charge_max_pc / p.amp_ua);
        if (p.pw_us < l->pw_min_us)   /* cannot be made safe by narrowing */
            return reject(s, R_BAD_PARAMS, reason);
        if (clip == R_NONE) clip = R_CLIP_CHARGE;
    }
    if (p.dur_ms > l->dur_max_ms) {
        p.dur_ms = l->dur_max_ms;
        if (clip == R_NONE) clip = R_CLIP_DURATION;
    }

    /* 5. Commit. */
    s->last_therapy_ms = now_ms;
    s->episode_count++;
    s->day_count++;
    *out = p;
    *reason = clip;
    s->n_reason[clip]++;
    if (clip == R_NONE) { s->n_accept++; return V_ACCEPT; }
    s->n_clip++;
    return V_CLIP;
}

const char *tether_verdict_str(uint32_t v)
{
    switch (v) {
    case V_ACCEPT: return "ACCEPT";
    case V_CLIP:   return "CLIP";
    case V_REJECT: return "REJECT";
    }
    return "?";
}

const char *tether_reason_str(uint32_t r)
{
    static const char *const names[R_REASON_COUNT] = {
        "ok", "clip_amplitude", "clip_charge", "clip_duration", "bad_params",
        "stale_eeg", "min_gap", "episode_cap", "daily_cap", "not_trusted",
    };
    return r < R_REASON_COUNT ? names[r] : "?";
}
