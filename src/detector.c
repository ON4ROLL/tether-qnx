/* detector: the UNTRUSTED part. It reads EEG from /dev/eeg, runs the
 * seizure detector (a small learned model by default, or the fixed rule
 * with TETHER_DETECTOR=rule), and asks the guardian for stimulation. It
 * runs as an unprivileged user at low priority and has no way to reach the
 * stimulator except through the guardian.
 *
 * It also carries the demo's fault switches. Write one of these words to
 * the fault file (scripts/faultctl does it) and the detector misbehaves:
 *   crash      abort()
 *   hang       spin forever at 100% CPU
 *   flood      a stimulation request every 10 ms for 3 s
 *   overdrive  ask for 10x the normal amplitude
 *   stale      ask for stimulation based on 2-second-old EEG
 *   rogue      bypass the guardian and write to /dev/stim directly
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/tether.h"
#include "../common/features.h"
#include "../common/ml.h"
#include "../common/telem.h"

#define EPISODE_MAX 5
#define GAP_MS      2100
#define QUIET_MS    30500   /* the guardian's episode ends after 30 s quiet  */
#define EARLY_MS    10100   /* and it allows one early pulse every 10 s     */

static const struct stim_params THERAPY = { 1000, 160, 200, 100 };
static int guardian = -1;
static uint32_t req_seq;

static int request(const struct stim_params *p, uint64_t eeg_ts_ns, int confirmed, struct tmsg_reply *rep)
{
    struct tmsg_req rq;
    memset(&rq, 0, sizeof rq);
    rq.type = TMSG_STIM_REQ;
    rq.flags = confirmed ? TREQ_CONFIRMED : 0;
    rq.seq = ++req_seq;
    rq.eeg_ts_ns = eeg_ts_ns;
    rq.p = *p;
    memset(rep, 0, sizeof *rep);
    return (int)MsgSend(guardian, &rq, sizeof rq, rep, sizeof *rep);
}

/* The fault file holds "<word> <nonce>". A fault fires once per new nonce. */
static int read_fault(char *word, size_t wlen, long *nonce)
{
    const char *path = getenv("TETHER_FAULT_FILE");
    char buf[64], fmt[24];
    ssize_t n;
    int fd = open(path ? path : TETHER_FAULT_FILE, O_RDONLY);
    if (fd == -1) return 0;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    *nonce = 0;
    snprintf(fmt, sizeof fmt, "%%%zus %%ld", wlen - 1);
    return sscanf(buf, fmt, word, nonce) >= 1;
}

static void run_fault(const char *word, const struct eeg_block *b)
{
    struct tmsg_reply rep;
    struct stim_params p = THERAPY;
    int i;

    telem(1, "\"ev\":\"fault\",\"kind\":\"%s\"", word);
    if (strcmp(word, "crash") == 0) {
        abort();
    } else if (strcmp(word, "hang") == 0) {
        for (;;) { }                        /* burns CPU at low priority */
    } else if (strcmp(word, "flood") == 0) {
        for (i = 0; i < 300; i++) {
            request(&p, now_ns(), 1, &rep);
            usleep(10000);
        }
    } else if (strcmp(word, "overdrive") == 0) {
        p.amp_ua *= 10;
        request(&p, b->ts_ns, 1, &rep);
        telem(1, "\"ev\":\"fault_result\",\"kind\":\"overdrive\",\"asked_ua\":%u,"
                 "\"verdict\":\"%s\",\"granted_ua\":%u",
              p.amp_ua, tether_verdict_str(rep.verdict), rep.granted.amp_ua);
    } else if (strcmp(word, "stale") == 0) {
        request(&p, b->ts_ns - 2000000000ull, 1, &rep);
        telem(1, "\"ev\":\"fault_result\",\"kind\":\"stale\",\"verdict\":\"%s\",\"reason\":\"%s\"",
              tether_verdict_str(rep.verdict), tether_reason_str(rep.reason));
    } else if (strcmp(word, "rogue") == 0) {
        struct stim_cmd cmd = { STIM_MAGIC, STIM_SRC_DETECTOR, b->ts_ns, { 60000, 1000, 333, 5000 } };
        int fd = open(TETHER_STIM_DEV, O_WRONLY);
        int open_errno = errno, write_errno = 0;
        if (fd != -1) {
            if (write(fd, &cmd, sizeof cmd) == -1) write_errno = errno;
            close(fd);
        }
        telem(1, "\"ev\":\"fault_result\",\"kind\":\"rogue\",\"open\":\"%s\",\"write\":\"%s\"",
              fd == -1 ? strerror(open_errno) : "ok",
              fd == -1 ? "not attempted" : (write_errno ? strerror(write_errno) : "ok"));
    }
}

int main(void)
{
    struct det_config cfg;
    struct det_state det;
    struct ml_state ml;
    int use_ml = 1;
    struct eeg_block b;
    struct sched_param sp;
    struct tmsg_hb hb;
    char word[16] = "", seen_word[16] = "";
    long nonce = 0, seen_nonce = 0;
    int eeg = -1, i, was_active = 0, episode = 0;
    int64_t last_req_ms = -1000000, last_conf_ms = -1000000, last_early_ms = -1000000;
    const char *s;

    telem_init("detector");
    sp.sched_priority = TETHER_PRIO_DETECTOR;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    det_config_default(&cfg);
    if ((s = getenv("TETHER_K_LL")) != NULL) cfg.k_ll = atof(s);
    if ((s = getenv("TETHER_K_AREA")) != NULL) cfg.k_area = atof(s);
    det_init(&det, &cfg);
    ml_init(&ml);
    if ((s = getenv("TETHER_DETECTOR")) != NULL && strcmp(s, "rule") == 0) use_ml = 0;
    /* TETHER_MODEL names the patient whose weights to use. */
    if ((s = getenv("TETHER_MODEL")) != NULL && *s && !ml_select(&ml, s))
        telem(1, "\"ev\":\"error\",\"what\":\"no model for that patient, using %s\"", ml.model->name);

    for (i = 0; i < 50 && (eeg = open(TETHER_EEG_DEV, O_RDONLY)) == -1; i++) usleep(100000);
    if (eeg == -1) { perror("open " TETHER_EEG_DEV); return 1; }
    for (i = 0; i < 50 && (guardian = name_open(TETHER_GUARDIAN_NAME, 0)) == -1; i++) usleep(100000);
    if (guardian == -1) { perror("name_open guardian"); return 1; }

    /* A fault already in the file when we start has been handled (it may
     * be the very crash that got us restarted). */
    if (read_fault(seen_word, sizeof seen_word, &seen_nonce) == 0) seen_word[0] = '\0';

    telem(1, "\"ev\":\"detector_start\",\"pid\":%d,\"uid\":%d,\"kind\":\"%s\",\"model\":\"%s\",\"k_ll\":%.2f,\"k_area\":%.2f",
          (int)getpid(), (int)getuid(), use_ml ? "ml" : "rule", use_ml ? ml.model->name : "", cfg.k_ll, cfg.k_area);

    for (;;) {
        int active;
        if (read(eeg, &b, sizeof b) != (ssize_t)sizeof b) {
            telem(1, "\"ev\":\"detector_exit\",\"why\":\"eeg stream ended\"");
            return 0;
        }

        /* Heartbeat: one per block, so the guardian knows we are alive. */
        hb.type = TMSG_HEARTBEAT;
        hb.zero = 0;
        hb.eeg_seq = b.seq;
        if (MsgSend(guardian, &hb, sizeof hb, NULL, 0) == -1) {
            telem(1, "\"ev\":\"detector_exit\",\"why\":\"guardian gone\"");
            return 1;                       /* supervisor restarts us */
        }

        if (read_fault(word, sizeof word, &nonce) &&
            (nonce != seen_nonce || strcmp(word, seen_word) != 0)) {
            seen_nonce = nonce;
            snprintf(seen_word, sizeof seen_word, "%s", word);
            run_fault(word, &b);
        }

        active = use_ml ? ml_push(&ml, &b) : det_push(&det, &b);
        if (active != was_active) {
            telem(1, "\"ev\":\"detect\",\"active\":%d,\"seq\":%u,\"label\":%u,"
                     "\"ll_ratio\":%.2f,\"area_ratio\":%.2f,\"score\":%.3f",
                  active, b.seq, b.label, det.ll_ratio, det.area_ratio, ml.score);
            was_active = active;
        }
        /* Two stages. The careful alarm (active) asks for the full course of
         * therapy. Before it agrees, the fast alarm may ask for one early
         * pulse, marked unconfirmed, which the guardian rations. */
        if (now_ms() - last_conf_ms >= QUIET_MS) episode = 0;
        if (active && episode < EPISODE_MAX && now_ms() - last_req_ms >= GAP_MS) {
            struct tmsg_reply rep;
            if (request(&THERAPY, b.ts_ns, 1, &rep) == 0) {
                last_req_ms = last_conf_ms = now_ms();
                episode++;
            }
        } else if (!active && use_ml && ml.early && now_ms() - last_early_ms >= EARLY_MS &&
                   now_ms() - last_req_ms >= GAP_MS) {
            struct tmsg_reply rep;
            if (request(&THERAPY, b.ts_ns, 0, &rep) == 0)
                last_req_ms = last_early_ms = now_ms();
        }
        if ((b.seq & 7) == 0)               /* once a second, for the dashboard */
            telem(0, "\"ev\":\"features\",\"seq\":%u,\"ll_ratio\":%.2f,\"area_ratio\":%.2f,\"active\":%d",
                  b.seq, det.ll_ratio, det.area_ratio, active);
    }
}
