/* Tether: shared protocol between the eeg sensor, detector, guardian,
 * stimulator and supervisor. Everything here is plain C with fixed-size
 * types, so the same structs cross process boundaries unchanged. */
#ifndef TETHER_H
#define TETHER_H

#include <stdint.h>

#define TETHER_GUARDIAN_NAME   "tether_guardian"
#define TETHER_SUPERVISOR_NAME "tether_supervisor"
#define TETHER_EEG_DEV         "/dev/eeg"
#define TETHER_STIM_DEV        "/dev/stim"
#define TETHER_FAULT_FILE      "/dev/shmem/tether_fault"
#define TETHER_BATTERY_FILE    "/dev/shmem/tether_battery"   /* simulated fuel gauge */

/* Unix identities. The stimulator serves only TETHER_UID_GUARDIAN. */
#define TETHER_UID_GUARDIAN 200
#define TETHER_UID_DETECTOR 300

/* Scheduling priorities (SCHED_FIFO). The trusted path outranks the detector. */
#define TETHER_PRIO_TRUSTED  50
#define TETHER_PRIO_DETECTOR 10

/* Longest warm-up and confirmation, in EEG blocks, of any detector the
 * untrusted process may run. The guardian waits this long before trusting it. */
#define DET_MAX_WARMUP  80
#define DET_MAX_PERSIST 24

/* ---- EEG stream ------------------------------------------------------ */
#define EEG_FS       256   /* samples per second                */
#define EEG_NCH      8     /* channels kept from the recording  */
#define EEG_BLOCK    32    /* samples per block = 125 ms        */
#define EEG_BLOCK_MS (1000 * EEG_BLOCK / EEG_FS)

struct eeg_block {
    uint32_t seq;            /* block counter since the sensor started   */
    uint32_t first_sample;   /* index of the first sample in the file    */
    uint64_t ts_ns;          /* CLOCK_MONOTONIC when the block was made  */
    uint8_t  label;          /* 1 = inside an annotated seizure (for the
                                dashboard only; detectors must ignore it) */
    uint8_t  pad[7];
    int16_t  uv[EEG_BLOCK][EEG_NCH];   /* microvolts */
};

/* On-disk recording made by tools/prep_chbmit.py or tools/make_synth.py */
#define TEEG_MAGIC   0x47454554u  /* "TEEG" little-endian */
#define TEEG_MAX_SZ  8
struct teeg_header {
    uint32_t magic;
    uint32_t fs;
    uint32_t nch;
    uint32_t nsamples;
    uint32_t nseizures;
    uint32_t seizure[TEEG_MAX_SZ][2];   /* [start_sample, end_sample) */
};

/* ---- Stimulation ----------------------------------------------------- */
struct stim_params {
    uint32_t amp_ua;    /* current amplitude, microamps      */
    uint32_t pw_us;     /* pulse width per phase, microsecs  */
    uint32_t freq_hz;   /* pulse frequency within the burst  */
    uint32_t dur_ms;    /* burst duration                    */
};

/* What the guardian writes to /dev/stim */
#define STIM_MAGIC 0x4D495453u  /* "STIM" */
enum { STIM_SRC_DETECTOR = 0, STIM_SRC_BACKUP = 1 };
struct stim_cmd {
    uint32_t magic;
    uint32_t source;
    uint64_t eeg_ts_ns;        /* timestamp of the EEG behind the decision */
    struct stim_params p;
};

/* ---- Detector -> guardian messages (QNX MsgSend) --------------------- */
/* Types sit above _IO_MAX (0x1FF) so they never collide with system I/O. */
#define TMSG_STIM_REQ  0x5401
#define TMSG_HEARTBEAT 0x5402
#define TMSG_KICK      0x5403   /* guardian -> supervisor: detector is hung */

/* Set when the detector's careful alarm stands behind the request. Without
 * it the request rests on the fast alarm alone, and the guardian allows only
 * a single early pulse. */
#define TREQ_CONFIRMED 1u

struct tmsg_req {
    uint16_t type;             /* TMSG_STIM_REQ */
    uint16_t flags;            /* TREQ_* */
    uint32_t seq;
    uint64_t eeg_ts_ns;
    struct stim_params p;
};

struct tmsg_hb {
    uint16_t type;             /* TMSG_HEARTBEAT */
    uint16_t zero;
    uint32_t eeg_seq;
};

struct tmsg_kick {
    uint16_t type;             /* TMSG_KICK */
    uint16_t zero;
};

enum tether_verdict { V_ACCEPT = 0, V_CLIP = 1, V_REJECT = 2 };

enum tether_reason {
    R_NONE = 0,
    R_CLIP_AMPLITUDE,     /* amplitude reduced to the limit            */
    R_CLIP_CHARGE,        /* pulse width reduced to meet charge limit  */
    R_CLIP_DURATION,      /* burst shortened to the limit              */
    R_BAD_PARAMS,         /* zero or out-of-range frequency / width    */
    R_STALE,              /* EEG behind the request is too old         */
    R_MIN_GAP,            /* too soon after the last therapy           */
    R_EPISODE_CAP,        /* too many therapies in this episode        */
    R_DAILY_CAP,          /* daily therapy budget used up              */
    R_NOT_TRUSTED,        /* detector is in fallback or quarantine     */
    R_BATTERY_SAVE,       /* follow-up pulse withheld: battery is low  */
    R_UNCONFIRMED,        /* early pulse already given, seizure not confirmed */
    R_REASON_COUNT
};

struct tmsg_reply {
    uint32_t verdict;          /* enum tether_verdict */
    uint32_t reason;           /* enum tether_reason  */
    struct stim_params granted;
};

const char *tether_verdict_str(uint32_t v);
const char *tether_reason_str(uint32_t r);

#endif
