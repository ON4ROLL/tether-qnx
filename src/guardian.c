/* guardian: the small trusted process between the detector and the
 * stimulator. This is the centrepiece of Tether.
 *
 *  - The detector can only ASK for stimulation, with a synchronous QNX
 *    message (MsgSend). The guardian checks the request against the safety
 *    rules (common/rules.c) and replies ACCEPT, CLIP or REJECT.
 *  - The detector must send a heartbeat for every EEG block. A timer pulse
 *    checks the heartbeat deadline; a kernel disconnect pulse reports a
 *    crashed detector at once.
 *  - When the detector is late, dead or misbehaving, the guardian stops
 *    trusting it and runs its own small backup detector (Simplex pattern)
 *    until the detector has proved itself healthy again and has had
 *    time to finish its warm-up (common/trust.h).
 *
 *  - Every decision goes into a sealed log (common/seal.h): each line is
 *    hashed together with the one before it, so later edits show.
 *
 * It starts as root only to register its name and open its log, then drops
 * to an unprivileged uid. /dev/stim accepts writes from that uid alone.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/stat.h>

#include "../common/tether.h"
#include "../common/rules.h"
#include "../common/features.h"
#include "../common/telem.h"
#include "../common/trust.h"
#include "../common/seal.h"

#define PULSE_TICK        (_PULSE_CODE_MINAVAIL + 1)
#define TICK_MS           25
#define HB_DEADLINE_MS    300     /* 2 missed blocks plus margin        */
#define HB_HANG_KICK_MS   1500    /* ask the supervisor to restart it   */
#define HB_TRUST_STREAK   8       /* on-time heartbeats to regain trust */
#define STRIKE_LIMIT      5       /* bad requests ...                   */
#define STRIKE_WINDOW_MS  5000    /* ... within this window ...         */
#define QUARANTINE_MS     10000   /* ... lock the detector out this long*/

enum mode { M_NORMAL, M_FALLBACK, M_QUARANTINE };
static const char *const mode_name[] = { "normal", "fallback", "quarantine" };

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static struct g_limits lim;
static struct g_state st;
static enum mode mode = M_FALLBACK;      /* nobody is trusted at start */
static int stim_fd = -1;
static int64_t last_hb_ms;
static struct g_trust trust;             /* see common/trust.h */
static int backup_active;                /* backup sees a seizure now */
static int det_scoid = -1;
static int kicked;
static int64_t strike_ms[STRIKE_LIMIT];
static int strike_i;
static int64_t quarantine_until_ms;
static uint64_t worst_decide_ns;
static long gauge_nonce = -1;
static int gauge_tick;

static const struct stim_params BACKUP_PARAMS = { 1000, 160, 200, 100 };

/* ---- Sealed decision log ---------------------------------------------
 * The deciding thread only copies a short line into a ring. A separate
 * low-priority thread seals and writes it, so a slow disk can never delay
 * a decision. If the ring overflows, the next line says how many were lost. */
#define LOG_RING 256
#define LOG_TEXT 240
static pthread_mutex_t log_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t log_cv = PTHREAD_COND_INITIALIZER;
static char log_ring[LOG_RING][LOG_TEXT];
static unsigned log_head, log_tail, log_lost;
static int log_fd = -1;

static void log_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_event(const char *fmt, ...)
{
    struct timespec ts;
    va_list ap;
    int n;
    if (log_fd == -1) return;
    clock_gettime(CLOCK_REALTIME, &ts);
    pthread_mutex_lock(&log_mu);
    if (log_head - log_tail == LOG_RING) {
        log_lost++;
    } else {
        char *line = log_ring[log_head % LOG_RING];
        n = snprintf(line, LOG_TEXT, "\"utc\":%lld.%03ld,", (long long)ts.tv_sec, ts.tv_nsec / 1000000L);
        va_start(ap, fmt);
        vsnprintf(line + n, LOG_TEXT - (size_t)n, fmt, ap);
        va_end(ap);
        log_head++;
        pthread_cond_signal(&log_cv);
    }
    pthread_mutex_unlock(&log_mu);
}

static void *log_thread(void *arg)
{
    char prev[SEAL_HEX] = SEAL_FIRST, seal[SEAL_HEX], text[LOG_TEXT + 64], tail[600];
    unsigned n = 0, lost;
    off_t end = lseek(log_fd, 0, SEEK_END);
    ssize_t got;

    (void)arg;
    /* Carry on from the last sealed line of an earlier run. */
    got = end > 0 ? pread(log_fd, tail, sizeof tail - 1, end > (off_t)sizeof tail - 1 ? end - (off_t)(sizeof tail - 1) : 0) : 0;
    if (got > 0) {
        char *p, *line = NULL, *h = NULL;
        tail[got] = '\0';
        for (p = tail; (p = strstr(p, "{\"n\":")) != NULL; p++) line = p;
        if (line) h = strstr(line, ",\"h\":\"");
        if (line && h && strlen(h) >= 6 + 64 && sscanf(line, "{\"n\":%u", &n) == 1)
            memcpy(prev, h + 6, 64);
    }
    for (;;) {
        char body[LOG_TEXT];
        int len, idle;
        pthread_mutex_lock(&log_mu);
        while (log_head == log_tail) pthread_cond_wait(&log_cv, &log_mu);
        memcpy(body, log_ring[log_tail % LOG_RING], sizeof body);
        log_tail++;
        lost = log_lost;
        log_lost = 0;
        idle = log_head == log_tail;
        pthread_mutex_unlock(&log_mu);

        if (lost) len = snprintf(text, sizeof text, "{\"n\":%u,%s,\"lost\":%u", ++n, body, lost);
        else      len = snprintf(text, sizeof text, "{\"n\":%u,%s", ++n, body);
        seal_line(prev, text, seal);
        memcpy(prev, seal, sizeof prev);
        len += snprintf(text + len, sizeof text - (size_t)len, ",\"h\":\"%s\"}\n", seal);
        if (write(log_fd, text, (size_t)len) != (ssize_t)len)
            telem(1, "\"ev\":\"error\",\"what\":\"log write\",\"errno\":%d", errno);
        if (idle) telem(0, "\"ev\":\"seal\",\"n\":%u,\"h\":\"%.12s\"", n, seal);
    }
    return NULL;
}

static void set_mode(enum mode m, const char *why)
{
    if (mode == m) return;
    telem(1, "\"ev\":\"mode\",\"from\":\"%s\",\"to\":\"%s\",\"why\":\"%s\"",
          mode_name[mode], mode_name[m], why);
    log_event("\"ev\":\"mode\",\"to\":\"%s\",\"why\":\"%s\"", mode_name[m], why);
    mode = m;
    g_trust_lost(&trust);
}

/* Check one request and, if allowed, command the stimulator.
 * Call with mu held. t0 is when the request arrived. */
static void decide(const struct stim_params *req, uint64_t eeg_ts_ns, int source, int confirmed,
                   uint64_t t0, struct tmsg_reply *rep)
{
    enum tether_reason reason = R_NONE;
    enum tether_verdict v;
    struct stim_params out;
    uint64_t now = now_ns(), t1;
    int64_t age_ms = eeg_ts_ns <= now ? (int64_t)((now - eeg_ts_ns) / 1000000u) : -1;

    v = g_evaluate_req(&lim, &st, req, confirmed, age_ms, (int64_t)(now / 1000000u), &out, &reason);
    if (v != V_REJECT) {
        struct stim_cmd cmd;
        cmd.magic = STIM_MAGIC;
        cmd.source = (uint32_t)source;
        cmd.eeg_ts_ns = eeg_ts_ns;
        cmd.p = out;
        if (write(stim_fd, &cmd, sizeof cmd) != (ssize_t)sizeof cmd)
            telem(1, "\"ev\":\"error\",\"what\":\"stim write\",\"errno\":%d", errno);
    }
    t1 = now_ns();
    if (t1 - t0 > worst_decide_ns) worst_decide_ns = t1 - t0;
    rep->verdict = v;
    rep->reason = reason;
    rep->granted = out;
    log_event("\"ev\":\"decision\",\"src\":\"%s\",\"conf\":%d,\"verdict\":\"%s\",\"reason\":\"%s\","
              "\"asked\":[%u,%u,%u,%u],\"gave\":[%u,%u,%u,%u],\"batt\":%u",
              source == STIM_SRC_BACKUP ? "backup" : "detector", confirmed, tether_verdict_str(v),
              tether_reason_str(reason), req->amp_ua, req->pw_us, req->freq_hz, req->dur_ms,
              out.amp_ua, out.pw_us, out.freq_hz, out.dur_ms, g_battery_permille(&lim, &st));
    telem(1, "\"ev\":\"verdict\",\"source\":\"%s\",\"conf\":%d,\"verdict\":\"%s\",\"reason\":\"%s\","
             "\"req_amp_ua\":%u,\"amp_ua\":%u,\"pw_us\":%u,\"dur_ms\":%u,"
             "\"eeg_age_ms\":%lld,\"decide_us\":%llu,\"worst_decide_us\":%llu,"
             "\"batt\":%u,\"day\":%u,\"day_max\":%u",
          source == STIM_SRC_BACKUP ? "backup" : "detector", confirmed,
          tether_verdict_str(v), tether_reason_str(reason),
          req->amp_ua, out.amp_ua, out.pw_us, out.dur_ms, (long long)age_ms,
          (unsigned long long)((t1 - t0) / 1000u),
          (unsigned long long)(worst_decide_ns / 1000u),
          g_battery_permille(&lim, &st), st.day_count, lim.day_max);
}

/* The simulated fuel gauge: a file holding "<percent> <nonce>". Only root
 * may own it, so the detector cannot fake a low battery to cut therapy.
 * Call with mu held. */
static void read_gauge(void)
{
    char buf[32];
    struct stat sb;
    unsigned pct;
    long nonce;
    ssize_t n;
    int fd = open(TETHER_BATTERY_FILE, O_RDONLY);
    if (fd == -1) return;
    n = fstat(fd, &sb) == 0 && sb.st_uid == 0 ? read(fd, buf, sizeof buf - 1) : -1;
    close(fd);
    if (n <= 0) return;
    buf[n] = '\0';
    if (sscanf(buf, "%u %ld", &pct, &nonce) != 2 || nonce == gauge_nonce) return;
    gauge_nonce = nonce;
    g_battery_set(&lim, &st, pct);
    telem(1, "\"ev\":\"battery\",\"batt\":%u,\"low\":%d", g_battery_permille(&lim, &st),
          g_battery_low(&lim, &st));
    log_event("\"ev\":\"battery\",\"batt\":%u", g_battery_permille(&lim, &st));
}

/* A detector that keeps sending bad requests is locked out. mu held. */
static void strike(int64_t now)
{
    strike_ms[strike_i] = now;
    strike_i = (strike_i + 1) % STRIKE_LIMIT;
    /* strike_i now points at the oldest of the last STRIKE_LIMIT strikes */
    if (strike_ms[strike_i] != 0 && now - strike_ms[strike_i] <= STRIKE_WINDOW_MS) {
        quarantine_until_ms = now + QUARANTINE_MS;
        memset(strike_ms, 0, sizeof strike_ms);
        set_mode(M_QUARANTINE, "detector misbehaving");
    }
}

static void on_request(rcvid_t rcvid, const struct tmsg_req *rq, uint64_t t0)
{
    struct tmsg_reply rep;
    memset(&rep, 0, sizeof rep);

    pthread_mutex_lock(&mu);
    if (mode != M_NORMAL) {
        rep.verdict = V_REJECT;
        rep.reason = R_NOT_TRUSTED;
        st.n_reject++;
        st.n_reason[R_NOT_TRUSTED]++;
        telem(1, "\"ev\":\"verdict\",\"source\":\"detector\",\"verdict\":\"REJECT\","
                 "\"reason\":\"not_trusted\",\"req_amp_ua\":%u,\"mode\":\"%s\"",
              rq->p.amp_ua, mode_name[mode]);
        log_event("\"ev\":\"decision\",\"src\":\"detector\",\"verdict\":\"REJECT\",\"reason\":\"not_trusted\","
                  "\"asked\":[%u,%u,%u,%u],\"gave\":[0,0,0,0],\"batt\":%u",
                  rq->p.amp_ua, rq->p.pw_us, rq->p.freq_hz, rq->p.dur_ms, g_battery_permille(&lim, &st));
    } else {
        decide(&rq->p, rq->eeg_ts_ns, STIM_SRC_DETECTOR, (rq->flags & TREQ_CONFIRMED) != 0, t0, &rep);
        if (rep.verdict != V_ACCEPT) strike((int64_t)(t0 / 1000000u));
    }
    pthread_mutex_unlock(&mu);
    MsgReply(rcvid, EOK, &rep, sizeof rep);
}

static void on_heartbeat(rcvid_t rcvid, int scoid)
{
    pthread_mutex_lock(&mu);
    if (scoid != det_scoid) {               /* a new process: not warmed up */
        g_trust_new_detector(&trust);
        det_scoid = scoid;
        telem(1, "\"ev\":\"detector_new\",\"warmup_blocks\":%d", trust.need_blocks);
    }
    last_hb_ms = now_ms();
    kicked = 0;
    g_trust_heartbeat(&trust);
    if (mode == M_FALLBACK && g_trust_ready(&trust, backup_active))
        set_mode(M_NORMAL, "detector healthy and warmed up");
    pthread_mutex_unlock(&mu);
    MsgReply(rcvid, EOK, NULL, 0);
}

/* Ask the supervisor to kill and restart a hung detector. The send has a
 * kernel timeout, so a stuck supervisor can never block the guardian. */
static void kick_supervisor(void)
{
    struct tmsg_kick k = { TMSG_KICK, 0 };
    uint64_t timeout_ns = 20 * 1000000ull;
    int coid = name_open(TETHER_SUPERVISOR_NAME, 0);
    if (coid == -1) return;
    TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_SEND | _NTO_TIMEOUT_REPLY,
                 NULL, &timeout_ns, NULL);
    MsgSend(coid, &k, sizeof k, NULL, 0);
    name_close(coid);
}

static void on_tick(void)
{
    int64_t now = now_ms();
    int do_kick = 0;

    pthread_mutex_lock(&mu);
    if (mode == M_NORMAL && now - last_hb_ms > HB_DEADLINE_MS)
        set_mode(M_FALLBACK, "heartbeat deadline missed");
    if (mode == M_QUARANTINE && now >= quarantine_until_ms)
        set_mode(M_FALLBACK, "quarantine over");
    if (++gauge_tick >= 500 / TICK_MS) { gauge_tick = 0; read_gauge(); }
    if (det_scoid != -1 && !kicked && now - last_hb_ms > HB_HANG_KICK_MS) {
        kicked = 1;
        do_kick = 1;
        telem(1, "\"ev\":\"kick\",\"why\":\"detector hung\"");
    }
    pthread_mutex_unlock(&mu);
    if (do_kick) kick_supervisor();
}

static void on_disconnect(int scoid)
{
    pthread_mutex_lock(&mu);
    if (scoid == det_scoid) {
        det_scoid = -1;
        if (mode == M_NORMAL) set_mode(M_FALLBACK, "detector process died");
    }
    pthread_mutex_unlock(&mu);
    ConnectDetach(scoid);
}

/* Backup detector thread: always watching the EEG, only allowed to act
 * while the main detector is not trusted. */
static void *backup_thread(void *arg)
{
    struct det_config cfg;
    struct det_state det;
    struct eeg_block b;
    int fd = -1, was_active = 0, capped = 0;

    (void)arg;
    det_config_backup(&cfg);
    det_init(&det, &cfg);
    while ((fd = open(TETHER_EEG_DEV, O_RDONLY)) == -1) usleep(100000);

    for (;;) {
        ssize_t n = read(fd, &b, sizeof b);
        int active;
        if (n != (ssize_t)sizeof b) {       /* sensor restarting: reopen */
            close(fd);
            usleep(100000);
            while ((fd = open(TETHER_EEG_DEV, O_RDONLY)) == -1) usleep(100000);
            continue;
        }
        active = det_push(&det, &b);
        pthread_mutex_lock(&mu);
        backup_active = active;
        g_trust_eeg_block(&trust);
        pthread_mutex_unlock(&mu);
        if (active != was_active) {
            telem(1, "\"ev\":\"backup_detect\",\"active\":%d,\"ll_ratio\":%.2f", active, det.ll_ratio);
            was_active = active;
            capped = 0;
        }
        if (!active) continue;

        pthread_mutex_lock(&mu);
        if (mode != M_NORMAL && !capped) {
            int64_t now = now_ms();
            if (st.last_pulse_ms < 0 || now - st.last_pulse_ms >= (int64_t)lim.min_gap_ms) {
                struct tmsg_reply rep;
                decide(&BACKUP_PARAMS, b.ts_ns, STIM_SRC_BACKUP, 1, now_ns(), &rep);
                if (rep.verdict == V_REJECT) capped = 1;   /* budget used: stay quiet */
            }
        }
        pthread_mutex_unlock(&mu);
    }
    return NULL;
}

int main(void)
{
    union {
        uint16_t type;
        struct _pulse pulse;
        struct tmsg_req req;
        struct tmsg_hb hb;
        char pad[256];
    } msg;
    struct _msg_info info;
    name_attach_t *att;
    struct sigevent ev;
    struct itimerspec its;
    struct sched_param sp;
    pthread_attr_t pa;
    struct det_config dc;
    pthread_t tid;
    const char *log_path = getenv("TETHER_LOG");
    timer_t timer;
    int coid, i;

    telem_init("guardian");
    g_limits_default(&lim);
    g_state_init(&st);
    /* Warm-up plus the blocks needed to confirm an event, so the detector
     * can already act on whatever is happening when it takes over. */
    det_config_default(&dc);
    g_trust_init(&trust, DET_MAX_WARMUP + DET_MAX_PERSIST, HB_TRUST_STREAK);

    sp.sched_priority = TETHER_PRIO_TRUSTED;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    /* Registering a name needs privilege; nothing after this does. */
    att = name_attach(NULL, TETHER_GUARDIAN_NAME, 0);
    if (att == NULL) { perror("name_attach"); return 1; }
    if (log_path && (log_fd = open(log_path, O_RDWR | O_CREAT | O_APPEND, 0644)) == -1)
        perror(log_path);
    if (getuid() == 0 &&
        (setgid(TETHER_UID_GUARDIAN) != 0 || setuid(TETHER_UID_GUARDIAN) != 0)) {
        perror("drop privileges");
        return 1;
    }

    /* Open the stimulator as the unprivileged guardian user. */
    for (i = 0; i < 50 && (stim_fd = open(TETHER_STIM_DEV, O_WRONLY)) == -1; i++)
        usleep(100000);
    if (stim_fd == -1) { perror("open " TETHER_STIM_DEV); return 1; }

    /* Heartbeat-deadline timer, delivered as a pulse on our own channel. */
    coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    SIGEV_PULSE_INIT(&ev, coid, TETHER_PRIO_TRUSTED, PULSE_TICK, 0);
    if (coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("timer_create");
        return 1;
    }
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = TICK_MS * 1000000L;
    its.it_interval = its.it_value;
    timer_settime(timer, 0, &its, NULL);

    pthread_attr_init(&pa);
    pthread_attr_setinheritsched(&pa, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&pa, SCHED_FIFO);
    pthread_attr_setschedparam(&pa, &sp);
    if (pthread_create(&tid, &pa, backup_thread, NULL) != 0) { perror("pthread_create"); return 1; }
    if (log_fd != -1) {
        sp.sched_priority = TETHER_PRIO_DETECTOR;      /* never ahead of a decision */
        pthread_attr_setschedparam(&pa, &sp);
        if (pthread_create(&tid, &pa, log_thread, NULL) != 0) { perror("pthread_create"); return 1; }
        log_event("\"ev\":\"start\",\"amp_max_ua\":%u,\"episode_max\":%u,\"day_max\":%u",
                  lim.amp_max_ua, lim.episode_max, lim.day_max);
    }

    telem(1, "\"ev\":\"guardian_start\",\"uid\":%d,\"amp_max_ua\":%u,\"min_gap_ms\":%u,"
             "\"episode_max\":%u,\"day_max\":%u,\"stale_ms\":%u,\"batt\":%u,"
             "\"batt_low_pct\":%u,\"episode_max_low\":%u",
          (int)getuid(), lim.amp_max_ua, lim.min_gap_ms, lim.episode_max, lim.day_max, lim.stale_ms,
          g_battery_permille(&lim, &st), lim.batt_low_pct, lim.episode_max_low);

    for (;;) {
        rcvid_t rcvid = MsgReceive(att->chid, &msg, sizeof msg, &info);
        uint64_t t0 = now_ns();

        if (rcvid == -1) continue;
        if (rcvid == 0) {                                   /* pulse */
            switch (msg.pulse.code) {
            case PULSE_TICK:             on_tick(); break;
            case _PULSE_CODE_DISCONNECT: on_disconnect(msg.pulse.scoid); break;
            default: break;
            }
            continue;
        }
        if (msg.type == _IO_CONNECT) {                      /* name_open() */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {   /* other system I/O */
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (msg.type == TMSG_STIM_REQ && info.msglen >= (int)sizeof msg.req)
            on_request(rcvid, &msg.req, t0);
        else if (msg.type == TMSG_HEARTBEAT)
            on_heartbeat(rcvid, info.scoid);
        else
            MsgError(rcvid, EINVAL);
    }
}
