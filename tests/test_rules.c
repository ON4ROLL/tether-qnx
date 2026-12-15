/* Host unit tests for the guardian rules and the detector features.
 * Build and run with: make test */
#include "../common/rules.h"
#include "../common/features.h"
#include "../common/trust.h"
#include "../common/seal.h"
#include "synth.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)

static const struct stim_params GOOD = { 1000, 160, 200, 100 };

static void test_accept_and_gap(void)
{
    struct g_limits l; struct g_state s; struct stim_params out; enum tether_reason r;
    g_limits_default(&l); g_state_init(&s);
    CHECK(g_evaluate(&l, &s, &GOOD, 20, 1000, &out, &r) == V_ACCEPT);
    CHECK(r == R_NONE && memcmp(&out, &GOOD, sizeof out) == 0);
    /* 500 ms later: too soon */
    CHECK(g_evaluate(&l, &s, &GOOD, 20, 1500, &out, &r) == V_REJECT && r == R_MIN_GAP);
    /* exactly at the gap: allowed */
    CHECK(g_evaluate(&l, &s, &GOOD, 20, 1000 + l.min_gap_ms, &out, &r) == V_ACCEPT);
}

static void test_clip(void)
{
    struct g_limits l; struct g_state s; struct stim_params out, p; enum tether_reason r;
    g_limits_default(&l); g_state_init(&s);
    p = GOOD; p.amp_ua = 60000;                       /* 10x overdrive */
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_CLIP && r == R_CLIP_AMPLITUDE);
    CHECK(out.amp_ua == l.amp_max_ua && g_params_safe(&l, &out));
    g_state_init(&s);
    p = GOOD; p.amp_ua = 6000; p.pw_us = 1000;        /* 6 uC: over the charge limit */
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_CLIP && r == R_CLIP_CHARGE);
    CHECK((uint64_t)out.amp_ua * out.pw_us <= l.charge_max_pc && g_params_safe(&l, &out));
    g_state_init(&s);
    p = GOOD; p.dur_ms = 60000;
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_CLIP && r == R_CLIP_DURATION);
    CHECK(out.dur_ms == l.dur_max_ms);
}

static void test_bad_and_stale(void)
{
    struct g_limits l; struct g_state s; struct stim_params out, p; enum tether_reason r;
    g_limits_default(&l); g_state_init(&s);
    p = GOOD; p.amp_ua = 0;
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_REJECT && r == R_BAD_PARAMS);
    p = GOOD; p.freq_hz = 5000;
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_REJECT && r == R_BAD_PARAMS);
    p = GOOD; p.pw_us = 5;
    CHECK(g_evaluate(&l, &s, &p, 0, 0, &out, &r) == V_REJECT && r == R_BAD_PARAMS);
    CHECK(g_evaluate(&l, &s, &GOOD, l.stale_ms + 1, 0, &out, &r) == V_REJECT && r == R_STALE);
    CHECK(g_evaluate(&l, &s, &GOOD, -5, 0, &out, &r) == V_REJECT && r == R_STALE);
    CHECK(s.last_therapy_ms == -1 && s.day_count == 0);   /* rejects change nothing */
}

static void test_episode_and_day(void)
{
    struct g_limits l; struct g_state s; struct stim_params out; enum tether_reason r;
    int64_t t = 0; uint32_t i;
    g_limits_default(&l); g_state_init(&s);
    for (i = 0; i < l.episode_max; i++, t += l.min_gap_ms)
        CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_REJECT && r == R_EPISODE_CAP);
    /* a quiet period ends the episode */
    t += l.episode_reset_ms;
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);

    g_limits_default(&l); l.day_max = 7; l.episode_max = 100; g_state_init(&s);
    for (i = 0, t = 0; i < 7; i++, t += l.min_gap_ms)
        CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_REJECT && r == R_DAILY_CAP);
    t += 24LL * 3600 * 1000;                              /* next day */
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
}

/* The log seal: SHA-256 against the published test vectors, then the chain. */
static void test_seal(void)
{
    char a[SEAL_HEX], b[SEAL_HEX], c[SEAL_HEX];
    seal_line("", "abc", a);
    CHECK(strcmp(a, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    seal_line("", "", a);
    CHECK(strcmp(a, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    seal_line("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "", a);   /* two blocks */
    CHECK(strcmp(a, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
    seal_line(SEAL_FIRST, "{\"n\":1,\"ev\":\"start\"", a);
    seal_line(a, "{\"n\":2,\"verdict\":\"ACCEPT\"", b);
    seal_line(a, "{\"n\":2,\"verdict\":\"REJECT\"", c);
    CHECK(strcmp(b, c) != 0);                             /* an edit changes the seal */
    seal_line(SEAL_FIRST, "{\"n\":2,\"verdict\":\"ACCEPT\"", c);
    CHECK(strcmp(b, c) != 0);                             /* so does a missing line before it */
}

/* The fast alarm buys one early therapy at a time; the full course needs
 * the careful alarm. */
static void test_unconfirmed(void)
{
    struct g_limits l; struct g_state s; struct stim_params out; enum tether_reason r;
    int64_t t = 0; uint32_t i;
    g_limits_default(&l); g_state_init(&s);
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t, &out, &r) == V_ACCEPT);   /* early pulse */
    CHECK(s.n_unconfirmed == 1 && s.episode_count == 0 && s.day_count == 1);
    t += l.min_gap_ms;
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t, &out, &r) == V_REJECT && r == R_UNCONFIRMED);
    CHECK(s.day_count == 1);
    /* Confirmation arrives: the whole episode budget is still there. */
    for (i = 0; i < l.episode_max; i++) {
        CHECK(g_evaluate_req(&l, &s, &GOOD, 1, 0, t, &out, &r) == V_ACCEPT);
        t += l.min_gap_ms;
    }
    CHECK(g_evaluate_req(&l, &s, &GOOD, 1, 0, t, &out, &r) == V_REJECT && r == R_EPISODE_CAP);
    /* Early pulses respect the gap after any pulse, and their own longer gap. */
    g_state_init(&s); t = 0;
    CHECK(g_evaluate_req(&l, &s, &GOOD, 1, 0, t, &out, &r) == V_ACCEPT);
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t + l.min_gap_ms - 1, &out, &r) == V_REJECT && r == R_MIN_GAP);
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t + l.min_gap_ms, &out, &r) == V_ACCEPT);
    t += l.min_gap_ms;
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t + l.unconfirmed_gap_ms - 1, &out, &r) == V_REJECT && r == R_UNCONFIRMED);
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t + l.unconfirmed_gap_ms, &out, &r) == V_ACCEPT);
    /* A stream of early pulses never keeps a finished episode from ending. */
    g_state_init(&s); t = 0;
    for (i = 0; i < l.episode_max; i++) {
        CHECK(g_evaluate_req(&l, &s, &GOOD, 1, 0, t, &out, &r) != V_REJECT);
        t += l.min_gap_ms;
    }
    for (i = 0; i < 3; i++) {
        t += l.unconfirmed_gap_ms;
        CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, t, &out, &r) == V_ACCEPT);
    }
    CHECK(g_evaluate_req(&l, &s, &GOOD, 1, 0, t + l.min_gap_ms, &out, &r) == V_ACCEPT);
    /* Early pulses count against the day and are held to the same strength limits. */
    g_state_init(&s); s.day_start_ms = 0; s.day_count = l.day_max;
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, 1000, &out, &r) == V_REJECT && r == R_DAILY_CAP);
    g_state_init(&s);
    { struct stim_params p = GOOD; p.amp_ua = l.amp_max_ua * 10;
      CHECK(g_evaluate_req(&l, &s, &p, 0, 0, 0, &out, &r) == V_CLIP && g_params_safe(&l, &out)); }
    /* On a low battery the early pulse is still allowed. */
    g_state_init(&s); g_battery_set(&l, &s, 5);
    CHECK(g_evaluate_req(&l, &s, &GOOD, 0, 0, 0, &out, &r) == V_ACCEPT);
}

/* A low battery trims follow-up therapies and never the first one. */
static void test_battery(void)
{
    struct g_limits l; struct g_state s; struct stim_params out; enum tether_reason r;
    int64_t t = 0; uint32_t i, pct, before;
    g_limits_default(&l); g_state_init(&s);
    CHECK(g_battery_permille(&l, &s) == 1000 && !g_battery_low(&l, &s));
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
    CHECK(g_battery_permille(&l, &s) < 1000);             /* a therapy costs charge */
    before = g_battery_permille(&l, &s);
    CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_REJECT);
    CHECK(g_battery_permille(&l, &s) == before);          /* a refusal costs nothing */

    for (pct = 0; pct <= l.batt_low_pct; pct += 5) {      /* even an empty battery */
        g_state_init(&s); g_battery_set(&l, &s, pct);
        CHECK(g_battery_low(&l, &s));
        for (i = 0, t = 0; i < l.episode_max_low; i++, t += l.min_gap_ms)
            CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
        CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_REJECT && r == R_BATTERY_SAVE);
        t += l.episode_reset_ms;                          /* the next seizure */
        CHECK(g_evaluate(&l, &s, &GOOD, 0, t, &out, &r) == V_ACCEPT);
    }
    g_limits_default(&l); l.episode_max_low = 0;          /* a bad setting cannot block the first */
    g_state_init(&s); g_battery_set(&l, &s, 0);
    CHECK(g_evaluate(&l, &s, &GOOD, 0, 0, &out, &r) == V_ACCEPT);
    CHECK(g_evaluate(&l, &s, &GOOD, 0, l.min_gap_ms, &out, &r) == V_REJECT && r == R_BATTERY_SAVE);

    g_state_init(&s); g_battery_set(&l, &s, 150);         /* clamps */
    CHECK(g_battery_permille(&l, &s) == 1000);
    g_battery_set(&l, &s, 21); CHECK(!g_battery_low(&l, &s));
    g_battery_set(&l, &s, 20); CHECK(g_battery_low(&l, &s));
}

/* Property test: whatever is asked, whatever the timing, nothing unsafe
 * is ever granted and the rate limits always hold. */
static void test_fuzz(void)
{
    struct g_limits l; struct g_state s; struct stim_params out, p; enum tether_reason r;
    int64_t t = 0, last = -1, day_start = 0; uint32_t day = 0; long n, granted = 0;
    g_limits_default(&l); l.day_max = 50; g_state_init(&s);
    srand(7);
    for (n = 0; n < 2000000; n++) {
        enum tether_verdict v;
        t += rand() % 4 == 0 ? rand() % 5000 : rand() % 50;
        p.amp_ua = (uint32_t)rand() % 100000;
        p.pw_us = (uint32_t)rand() % 3000;
        p.freq_hz = (uint32_t)rand() % 600;
        p.dur_ms = (uint32_t)rand() % 20000;
        v = g_evaluate(&l, &s, &p, rand() % 400 - 20, t, &out, &r);
        if (v == V_REJECT) continue;
        granted++;
        if (t - day_start >= 24LL * 3600 * 1000) { day_start = t; day = 0; }
        day++;
        CHECK(g_params_safe(&l, &out));
        CHECK(out.amp_ua <= p.amp_ua && out.pw_us <= p.pw_us && out.dur_ms <= p.dur_ms);
        CHECK(last < 0 || t - last >= (int64_t)l.min_gap_ms);
        CHECK(day <= l.day_max);
        last = t;
    }
    CHECK(granted > 100);
    printf("  fuzz: %ld requests, %ld granted, all granted pulses within limits\n", n, granted);
}

static void test_detector(void)
{
    struct det_config c; struct det_state d; struct eeg_block b;
    uint32_t seq; int first = -1, false_alarm = 0, active_after = 0;
    const double on = 120.0, off = 150.0;
    det_config_default(&c); det_init(&d, &c);
    srand(3);
    for (seq = 0; seq < 240 * 8; seq++) {
        double t = seq * (EEG_BLOCK / (double)EEG_FS);
        int a;
        synth_block(&b, seq, on, off);
        a = det_push(&d, &b);
        if (a && t < on) false_alarm = 1;
        if (a && first < 0) first = (int)seq;
        if (a && t > off + 10) active_after = 1;
    }
    CHECK(!false_alarm);
    CHECK(first >= 0);
    CHECK(first >= 0 && first * 0.125 - on < 4.0);
    CHECK(!active_after);
    if (first >= 0)
        printf("  detector: onset at %.1f s, detected after %.2f s\n", on, first * 0.125 - on);

    /* the stricter backup detector must also catch it, a little later */
    det_config_backup(&c); det_init(&d, &c); first = -1; false_alarm = 0;
    srand(3);
    for (seq = 0; seq < 240 * 8; seq++) {
        int a;
        synth_block(&b, seq, on, off);
        a = det_push(&d, &b);
        if (a && seq * 0.125 < on) false_alarm = 1;
        if (a && first < 0) first = (int)seq;
    }
    CHECK(!false_alarm && first >= 0 && first * 0.125 - on < 5.0);
}

static void test_trust_rules(void)
{
    struct g_trust t; int i;
    g_trust_init(&t, 88, 8);
    for (i = 0; i < 87; i++) { g_trust_eeg_block(&t); g_trust_heartbeat(&t); CHECK(!g_trust_ready(&t, 0)); }
    g_trust_eeg_block(&t); g_trust_heartbeat(&t);
    CHECK(g_trust_ready(&t, 0));
    CHECK(!g_trust_ready(&t, 1));          /* no handover in mid-event */

    /* a warmed-up detector that was briefly late only needs a new streak */
    g_trust_lost(&t);
    CHECK(!g_trust_ready(&t, 0));
    for (i = 0; i < 8; i++) { g_trust_eeg_block(&t); g_trust_heartbeat(&t); }
    CHECK(g_trust_ready(&t, 0));

    /* a restarted one starts over, and cannot rush by flooding heartbeats */
    g_trust_new_detector(&t);
    for (i = 0; i < 100000; i++) g_trust_heartbeat(&t);
    CHECK(!g_trust_ready(&t, 0));
    /* nor is it ready if EEG flowed but it did not keep up */
    g_trust_new_detector(&t);
    for (i = 0; i < 200; i++) g_trust_eeg_block(&t);
    for (i = 0; i < 20; i++) g_trust_heartbeat(&t);
    CHECK(!g_trust_ready(&t, 0));
}

/* The gap found in the first QNX run: the detector crashes, and a seizure
 * starts while its replacement is still warming up. Whatever the delay
 * between crash and onset, whoever is in charge must treat the seizure. */
static void test_restart_before_seizure(void)
{
    const double on = 120.0, off = 150.0;
    double delay, worst = 0;
    for (delay = 0.0; delay <= 16.0; delay += 0.5) {
        struct det_config dc, bc; struct det_state det, bak; struct g_trust t;
        uint32_t seq; double treated = -1;
        uint32_t crash = (uint32_t)((on - delay) * EEG_FS / EEG_BLOCK);
        int trusted = 0;
        det_config_default(&dc); det_config_backup(&bc);
        det_init(&det, &dc); det_init(&bak, &bc);
        g_trust_init(&t, dc.warmup + dc.persist, 8);
        srand(3);
        for (seq = 0; seq < (uint32_t)(off * 8) && treated < 0; seq++) {
            struct eeg_block b; int da, ba;
            synth_block(&b, seq, on, off);
            if (seq == crash) { det_init(&det, &dc); g_trust_new_detector(&t); trusted = 0; }
            ba = det_push(&bak, &b);
            g_trust_eeg_block(&t);
            g_trust_heartbeat(&t);
            if (!trusted) trusted = g_trust_ready(&t, ba);
            da = det_push(&det, &b);
            if ((trusted ? da : ba) && seq * 0.125 >= on) treated = seq * 0.125 - on;
        }
        CHECK(treated >= 0 && treated < 5.0);
        if (treated < 0) treated = off - on;       /* never treated */
        if (treated > worst) worst = treated;
    }
    printf("  restart 0-16 s before a seizure: worst time to treatment %.2f s\n", worst);
}

int main(void)
{
    test_trust_rules();
    test_restart_before_seizure();
    test_accept_and_gap();
    test_clip();
    test_bad_and_stale();
    test_episode_and_day();
    test_battery();
    test_unconfirmed();
    test_seal();
    test_fuzz();
    test_detector();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
