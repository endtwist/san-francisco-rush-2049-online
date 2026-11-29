/*
 * audio_task -- the hand-off of a frame's audio command list to the host mixer (the platform layer's audio side; the declarations are in
 * platform.h). The RSP microcode task does not exist natively: a frame's command list is handed to the host mixer as an AudioTask, a pointer to
 * the first of `blocks` AudioBlocks and their number. audio_task_hand_off calls the sink once per non-empty task (a zero count posts nothing, as
 * hw_task_submit does), counts it in the device statistics (HW_STAT_AUDIO_TASK) and keeps the last AUDIO_LOG tasks in a log.
 */
#include "platform.h"

static AudioSink s_asink;
static void *s_asink_ud;
static AudioTask s_alog[AUDIO_LOG];
static void (*s_stat_hook)(void);
static int s_alog_n;
static unsigned s_alog_total;

void audio_set_sink(AudioSink fn, void *ud) { s_asink = fn; s_asink_ud = ud; }
/* the host's hooks (the sink and its user data, the statistics hook) are per-machine view state: the host sets them when it starts its
 * audio, whatever tick the game is at, so a rollback snapshot leaves them out and a restore leaves them alone */
void audio_task_view_regions(void (*region)(void *user, const void *p, size_t n), void *user)
{
    region(user, (const void *)&s_asink, sizeof s_asink);
    region(user, &s_asink_ud, sizeof s_asink_ud);
    region(user, (const void *)&s_stat_hook, sizeof s_stat_hook);
}
void audio_set_stat_hook(void (*fn)(void)) { s_stat_hook = fn; }
void audio_task_clear(void) { s_alog_n = 0; s_alog_total = 0; }
unsigned audio_task_total(void) { return s_alog_total; }
int audio_task_log(AudioTask *out, int max)
{
    int n = s_alog_n < max ? s_alog_n : max;
    for (int i = 0; i < n; i++) out[i] = s_alog[i];
    return n;
}

int32_t audio_task_hand_off(const AudioTask *task)
{
    if (task == NULL || task->blocks == 0 || task->commands == NULL) return 0;
    if (s_alog_n < AUDIO_LOG) s_alog[s_alog_n++] = *task;
    s_alog_total++;
    if (s_stat_hook) s_stat_hook();
    if (s_asink) s_asink(task, s_asink_ud);
    return 1;
}

