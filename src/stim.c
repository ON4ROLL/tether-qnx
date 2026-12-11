/* stim: the simulated stimulator. A QNX resource manager at /dev/stim.
 *
 * Only the guardian may command it. Two independent checks enforce that:
 *   1. The device node is owned by the guardian's uid with mode 0644, so
 *      open() for writing by anyone else fails with EACCES.
 *   2. Every write is checked again against the sender's credentials, as
 *      reported by the kernel (ConnectClientInfo).
 * Anyone may read it: `cat /dev/stim` prints the pulse log summary.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "../common/tether.h"
#include "../common/telem.h"

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t io_funcs;
static iofunc_attr_t attr;

static uint32_t n_pulses, n_backup, n_denied;
static struct stim_cmd last;
static int64_t last_ms = -1;
static uint64_t worst_latency_us;

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    struct _client_info info;
    struct stim_cmd cmd;
    uint64_t now, lat_us;
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);

    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    /* Second line of defence: who is really sending this? */
    if (ConnectClientInfo(ctp->info.scoid, &info, 0) == -1 ||
        info.cred.euid != TETHER_UID_GUARDIAN) {
        n_denied++;
        telem(1, "\"ev\":\"stim_denied\",\"pid\":%d,\"euid\":%d",
              (int)ctp->info.pid, (int)info.cred.euid);
        return EPERM;
    }
    if (_IO_WRITE_GET_NBYTES(msg) != sizeof cmd) return EINVAL;
    if (resmgr_msgread(ctp, &cmd, sizeof cmd, sizeof msg->i) != (ssize_t)sizeof cmd)
        return EINVAL;
    if (cmd.magic != STIM_MAGIC) return EINVAL;

    /* "Deliver" the burst: this is where real hardware would be driven. */
    now = now_ns();
    lat_us = now > cmd.eeg_ts_ns ? (now - cmd.eeg_ts_ns) / 1000u : 0;
    if (lat_us > worst_latency_us) worst_latency_us = lat_us;
    n_pulses++;
    if (cmd.source == STIM_SRC_BACKUP) n_backup++;
    last = cmd;
    last_ms = (int64_t)(now / 1000000u);
    telem(1, "\"ev\":\"pulse\",\"n\":%u,\"source\":\"%s\",\"amp_ua\":%u,\"pw_us\":%u,"
             "\"freq_hz\":%u,\"dur_ms\":%u,\"eeg_to_pulse_us\":%llu",
          n_pulses, cmd.source == STIM_SRC_BACKUP ? "backup" : "detector",
          cmd.p.amp_ua, cmd.p.pw_us, cmd.p.freq_hz, cmd.p.dur_ms,
          (unsigned long long)lat_us);

    _IO_SET_WRITE_NBYTES(ctp, sizeof cmd);
    return _RESMGR_NPARTS(0);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    char buf[512];
    size_t want;
    int n, status = iofunc_read_verify(ctp, msg, ocb, NULL);

    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;
    if (ocb->offset != 0) {                 /* second read: end of file */
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    n = snprintf(buf, sizeof buf,
                 "pulses delivered : %u (%u from backup detector)\n"
                 "writes denied    : %u\n"
                 "last pulse       : %u uA, %u us, %u Hz, %u ms, at t=%lld ms\n"
                 "worst EEG-to-pulse latency: %llu us\n",
                 n_pulses, n_backup, n_denied, last.p.amp_ua, last.p.pw_us,
                 last.p.freq_hz, last.p.dur_ms, (long long)last_ms,
                 (unsigned long long)worst_latency_us);
    want = _IO_READ_GET_NBYTES(msg);
    if ((size_t)n > want) n = (int)want;
    ocb->offset += n;
    MsgReply(ctp->rcvid, n, buf, (size_t)n);
    return _RESMGR_NOREPLY;
}

int main(void)
{
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    resmgr_attr_t rattr;
    struct sched_param sp;

    telem_init("stim");
    sp.sched_priority = TETHER_PRIO_TRUSTED;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    dpp = dispatch_create();
    if (dpp == NULL) { perror("dispatch_create"); return 1; }
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    iofunc_attr_init(&attr, S_IFCHR | 0644, NULL, NULL);
    attr.uid = TETHER_UID_GUARDIAN;         /* only the guardian may write */
    attr.gid = TETHER_UID_GUARDIAN;
    if (resmgr_attach(dpp, &rattr, TETHER_STIM_DEV, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " TETHER_STIM_DEV);
        return 1;
    }
    telem(1, "\"ev\":\"stim_start\"");

    ctp = dispatch_context_alloc(dpp);
    for (;;) {
        ctp = dispatch_block(ctp);
        if (ctp == NULL) { perror("dispatch_block"); return 1; }
        dispatch_handler(ctp);
    }
}
