/* eeg: the simulated sensor. A QNX resource manager at /dev/eeg that
 * replays a recording in real time. A timer pulse fires every 125 ms; each
 * pulse releases one block of 32 samples to every client blocked in read().
 *
 * usage: eeg [-x speed] [-s seconds] [-1] recording.teeg
 *   -x speed  replay faster than real time (for the fault campaign)
 *   -s secs   start this far into the recording (and loop back to there)
 *   -1        stop at the end of the recording (default: loop)
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#include "../common/tether.h"
#include "../common/telem.h"

#define MAX_WAITERS 16

static struct teeg_header hdr;
static int16_t *samples;            /* nsamples * nch, interleaved */
static uint32_t pos;                /* next sample index           */
static uint32_t seq;
static uint32_t start_pos;          /* first sample to play        */
static int loop_forever = 1;
static rcvid_t waiters[MAX_WAITERS];
static int nwaiters;

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

static int load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    if (f == NULL) { perror(path); return -1; }
    if (fread(&hdr, sizeof hdr, 1, f) != 1 || hdr.magic != TEEG_MAGIC ||
        hdr.nch != EEG_NCH || hdr.fs != EEG_FS || hdr.nsamples < EEG_BLOCK) {
        fprintf(stderr, "eeg: %s is not a %d-channel %d Hz TEEG recording\n",
                path, EEG_NCH, EEG_FS);
        fclose(f);
        return -1;
    }
    if (hdr.nseizures > TEEG_MAX_SZ) hdr.nseizures = TEEG_MAX_SZ;
    n = (size_t)hdr.nsamples * hdr.nch;
    samples = malloc(n * sizeof *samples);
    if (samples == NULL || fread(samples, sizeof *samples, n, f) != n) {
        fprintf(stderr, "eeg: short read on %s\n", path);
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

static int in_seizure(uint32_t s)
{
    uint32_t i;
    for (i = 0; i < hdr.nseizures; i++)
        if (s >= hdr.seizure[i][0] && s < hdr.seizure[i][1]) return 1;
    return 0;
}

/* read(): block the caller until the next block is produced. */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (_IO_READ_GET_NBYTES(msg) < sizeof(struct eeg_block)) return EINVAL;
    if (nwaiters >= MAX_WAITERS) return EAGAIN;
    waiters[nwaiters++] = ctp->rcvid;
    return _RESMGR_NOREPLY;         /* replied from tick() */
}

/* Timer pulse: build the next block and hand it to everyone waiting. */
static int tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    struct eeg_block b;
    char js[EEG_BLOCK * 8];
    int i, n = 0;

    (void)ctp; (void)code; (void)flags; (void)handle;

    if (pos + EEG_BLOCK > hdr.nsamples) {
        if (!loop_forever) {
            telem(1, "\"ev\":\"eeg_end\",\"seq\":%u", seq);
            for (i = 0; i < nwaiters; i++) MsgReply(waiters[i], 0, NULL, 0);  /* EOF */
            exit(0);
        }
        pos = start_pos;
        telem(1, "\"ev\":\"eeg_loop\",\"seq\":%u", seq);
    }
    memset(&b, 0, sizeof b);
    b.seq = seq++;
    b.first_sample = pos;
    b.ts_ns = now_ns();
    b.label = (uint8_t)in_seizure(pos);
    memcpy(b.uv, samples + (size_t)pos * EEG_NCH, sizeof b.uv);
    pos += EEG_BLOCK;

    for (i = 0; i < nwaiters; i++)
        MsgReply(waiters[i], sizeof b, &b, sizeof b);   /* dead clients just fail */
    nwaiters = 0;

    /* Dashboard feed: channel 0 of this block. */
    for (i = 0; i < EEG_BLOCK; i++)
        n += snprintf(js + n, sizeof js - (size_t)n, "%s%d", i ? "," : "", b.uv[i][0]);
    telem(0, "\"ev\":\"eeg\",\"seq\":%u,\"pos\":%u,\"label\":%u,\"uv\":[%s]",
          b.seq, b.first_sample, b.label, js);
    return 0;
}

int main(int argc, char **argv)
{
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    resmgr_attr_t rattr;
    struct sigevent ev;
    struct itimerspec its;
    struct sched_param sp;
    timer_t timer;
    double speed = 1.0, start_s = 0;
    int opt, code, coid;
    uint64_t period_ns;

    while ((opt = getopt(argc, argv, "x:s:1")) != -1) {
        if (opt == 'x') speed = atof(optarg);
        else if (opt == 's') start_s = atof(optarg);
        else if (opt == '1') loop_forever = 0;
        else return 2;
    }
    if (optind >= argc || speed <= 0) {
        fprintf(stderr, "usage: eeg [-x speed] [-s seconds] [-1] recording.teeg\n");
        return 2;
    }
    telem_init("eeg");
    if (load(argv[optind]) != 0) return 1;
    if (start_s < 0 || start_s * EEG_FS + EEG_BLOCK > hdr.nsamples) {
        fprintf(stderr, "eeg: start time is outside the recording\n");
        return 2;
    }
    start_pos = pos = (uint32_t)(start_s * EEG_FS) / EEG_BLOCK * EEG_BLOCK;

    sp.sched_priority = TETHER_PRIO_TRUSTED;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    dpp = dispatch_create();
    if (dpp == NULL) { perror("dispatch_create"); return 1; }
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    iofunc_attr_init(&attr, S_IFCHR | 0444, NULL, NULL);   /* read-only for everyone */
    if (resmgr_attach(dpp, &rattr, TETHER_EEG_DEV, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " TETHER_EEG_DEV);
        return 1;
    }

    /* 125 ms timer delivered as a pulse into the same dispatch loop. */
    code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, tick, NULL);
    coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (code == -1 || coid == -1) { perror("pulse_attach"); return 1; }
    SIGEV_PULSE_INIT(&ev, coid, TETHER_PRIO_TRUSTED, code, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) { perror("timer_create"); return 1; }
    period_ns = (uint64_t)(1e9 * EEG_BLOCK / EEG_FS / speed);
    its.it_value.tv_sec = (time_t)(period_ns / 1000000000u);
    its.it_value.tv_nsec = (long)(period_ns % 1000000000u);
    its.it_interval = its.it_value;
    timer_settime(timer, 0, &its, NULL);

    telem(1, "\"ev\":\"eeg_start\",\"samples\":%u,\"seizures\":%u,\"speed\":%.2f",
          hdr.nsamples, hdr.nseizures, speed);

    ctp = dispatch_context_alloc(dpp);
    for (;;) {
        ctp = dispatch_block(ctp);
        if (ctp == NULL) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
