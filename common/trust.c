#include "trust.h"
#include <string.h>

void g_trust_init(struct g_trust *t, int need_blocks, int need_streak)
{
    memset(t, 0, sizeof *t);
    t->need_blocks = need_blocks;
    t->need_streak = need_streak;
}

void g_trust_new_detector(struct g_trust *t) { t->blocks = t->beats = t->streak = 0; }
void g_trust_lost(struct g_trust *t) { t->streak = 0; }
void g_trust_eeg_block(struct g_trust *t) { if (t->blocks < t->need_blocks) t->blocks++; }

void g_trust_heartbeat(struct g_trust *t)
{
    if (t->beats < t->need_blocks) t->beats++;
    if (t->streak < t->need_streak) t->streak++;
}

int g_trust_ready(const struct g_trust *t, int backup_event_active)
{
    return t->blocks >= t->need_blocks && t->beats >= t->need_blocks &&
           t->streak >= t->need_streak && !backup_event_active;
}
