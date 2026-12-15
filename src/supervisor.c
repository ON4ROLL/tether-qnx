/* supervisor: starts the four Tether processes in order, restarts any that
 * die, and kills a hung detector when the guardian asks it to.
 *
 * usage: supervisor [-x speed] [-s start_seconds] [-b bindir] recording.teeg
 *
 * The detector is started as an unprivileged user. Everything else starts
 * as root; the guardian drops its own privileges once it has registered.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/wait.h>

#include "../common/tether.h"
#include "../common/telem.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 1)
#define TICK_MS    20
#define NCHILD     4
enum { C_EEG, C_STIM, C_GUARDIAN, C_DETECTOR };

struct child {
    const char *name;
    uid_t uid;                  /* 0 = stay root */
    char *argv[8];
    pid_t pid;
    int restarts;
    int64_t started_ms;
};

static struct child kids[NCHILD];
static char bindir[256] = ".";
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig; stop = 1; }

static void spawn(struct child *c)
{
    char path[320];
    pid_t pid;

    snprintf(path, sizeof path, "%s/%s", bindir, c->name);
    pid = fork();
    if (pid == 0) {
        if (c->uid != 0 && (setgid(c->uid) != 0 || setuid(c->uid) != 0)) {
            perror("setuid");
            _exit(126);
        }
        execv(path, c->argv);
        perror(path);
        _exit(127);
    }
    c->pid = pid;
    c->started_ms = now_ms();
    telem(1, "\"ev\":\"spawn\",\"name\":\"%s\",\"pid\":%d,\"restarts\":%d",
          c->name, (int)pid, c->restarts);
}

static void reap(void)
{
    int status, i;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (i = 0; i < NCHILD; i++) {
            if (kids[i].pid != pid) continue;
            telem(1, "\"ev\":\"died\",\"name\":\"%s\",\"pid\":%d,\"signal\":%d,\"exit\":%d",
                  kids[i].name, (int)pid,
                  WIFSIGNALED(status) ? WTERMSIG(status) : 0,
                  WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            kids[i].pid = -1;
        }
    }
    /* Restart anything that is down, but never faster than 5 times a second. */
    for (i = 0; i < NCHILD && !stop; i++) {
        if (kids[i].pid == -1 && now_ms() - kids[i].started_ms >= 200) {
            kids[i].restarts++;
            spawn(&kids[i]);
        }
    }
}

int main(int argc, char **argv)
{
    union {
        uint16_t type;
        struct _pulse pulse;
        struct tmsg_kick kick;
        char pad[128];
    } msg;
    struct _msg_info info;
    name_attach_t *att;
    struct sigevent ev;
    struct itimerspec its;
    timer_t timer;
    static char speed[16] = "1", start[16] = "0";
    int opt, coid, i;

    while ((opt = getopt(argc, argv, "x:s:b:")) != -1) {
        if (opt == 'x') snprintf(speed, sizeof speed, "%s", optarg);
        else if (opt == 's') snprintf(start, sizeof start, "%s", optarg);
        else if (opt == 'b') snprintf(bindir, sizeof bindir, "%s", optarg);
        else return 2;
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: supervisor [-x speed] [-s start_seconds] [-b bindir] recording.teeg\n");
        return 2;
    }
    if (getuid() != 0) {
        fprintf(stderr, "supervisor: must be started as root\n");
        return 1;
    }
    telem_init("supervisor");

    kids[C_EEG] = (struct child){ "eeg", 0, { "eeg", "-x", speed, "-s", start, argv[optind], NULL }, -1, 0, 0 };
    kids[C_STIM] = (struct child){ "stim", 0, { "stim", NULL }, -1, 0, 0 };
    kids[C_GUARDIAN] = (struct child){ "guardian", 0, { "guardian", NULL }, -1, 0, 0 };
    kids[C_DETECTOR] = (struct child){ "detector", TETHER_UID_DETECTOR, { "detector", NULL }, -1, 0, 0 };

    att = name_attach(NULL, TETHER_SUPERVISOR_NAME, 0);
    if (att == NULL) { perror("name_attach"); return 1; }
    coid = ConnectAttach(0, 0, att->chid, _NTO_SIDE_CHANNEL, 0);
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_TICK, 0);
    if (coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("timer_create");
        return 1;
    }
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = TICK_MS * 1000000L;
    its.it_interval = its.it_value;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    /* Sensor and stimulator first, then the guardian, then the detector. */
    spawn(&kids[C_EEG]);
    spawn(&kids[C_STIM]);
    usleep(300000);
    spawn(&kids[C_GUARDIAN]);
    usleep(300000);
    spawn(&kids[C_DETECTOR]);
    timer_settime(timer, 0, &its, NULL);

    while (!stop) {
        rcvid_t rcvid = MsgReceive(att->chid, &msg, sizeof msg, &info);
        if (rcvid == -1) continue;                           /* EINTR */
        if (rcvid == 0) {
            if (msg.pulse.code == PULSE_TICK) reap();
            else if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
            continue;
        }
        if (msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (msg.type == TMSG_KICK) {
            struct _client_info ci;
            /* Only the guardian may ask for the detector to be killed. */
            if (ConnectClientInfo(info.scoid, &ci, 0) != -1 &&
                ci.cred.euid == TETHER_UID_GUARDIAN && kids[C_DETECTOR].pid > 0) {
                telem(1, "\"ev\":\"kill_hung\",\"pid\":%d", (int)kids[C_DETECTOR].pid);
                kill(kids[C_DETECTOR].pid, SIGKILL);
                MsgReply(rcvid, EOK, NULL, 0);
            } else {
                MsgError(rcvid, EPERM);
            }
            continue;
        }
        MsgError(rcvid, ENOSYS);
    }

    for (i = NCHILD - 1; i >= 0; i--)
        if (kids[i].pid > 0) kill(kids[i].pid, SIGTERM);
    usleep(200000);
    name_detach(att, 0);
    return 0;
}
