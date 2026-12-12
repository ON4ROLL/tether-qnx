/* When may the guardian trust the detector? Pure C, no OS calls, so the
 * same code runs on QNX and in the unit tests.
 *
 * A detector that has just started is blind: it spends its first blocks
 * learning what this patient's background EEG looks like. Being alive is
 * therefore not enough. The backup stays in charge until the detector
 *   1. has been connected long enough to have finished its warm-up,
 *   2. has sent a run of on-time heartbeats, and
 *   3. is not taking over in the middle of an event the backup is treating.
 *
 * Warm-up is measured in EEG blocks the guardian read itself. The detector's
 * own claims are never enough, so a faulty one cannot talk its way in early. */
#ifndef TETHER_TRUST_H
#define TETHER_TRUST_H

struct g_trust {
    int need_blocks;    /* EEG blocks a new detector must sit through   */
    int need_streak;    /* on-time heartbeats needed after any lapse    */
    int blocks;         /* EEG blocks seen since this detector connected */
    int beats;          /* heartbeats since this detector connected     */
    int streak;         /* heartbeats since trust was last lost         */
};

void g_trust_init(struct g_trust *t, int need_blocks, int need_streak);
void g_trust_new_detector(struct g_trust *t);   /* new process: start over */
void g_trust_lost(struct g_trust *t);           /* same process: new streak */
void g_trust_eeg_block(struct g_trust *t);      /* guardian read one block */
void g_trust_heartbeat(struct g_trust *t);
int  g_trust_ready(const struct g_trust *t, int backup_event_active);

#endif
