/**
 * @file plc_ctl.c
 * See plc_ctl.h.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "plc_ctl.h"

#ifndef PLC_SOCKET                    /* the test uses its own */
#define PLC_SOCKET "/run/plc-runtime.sock"
#endif
#ifndef PLC_CTL_TIMEOUT_S             /* plc-runtime itself gives up after 3 s */
#define PLC_CTL_TIMEOUT_S 6
#endif

static _Atomic int s_state;           /* pc_state_t; the texts belong to the thread while PC_BUSY */
static char s_cmd[160], s_msg[120];   /* "set plc.<name> <value>" (Screens) */

static pc_state_t talk(void)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    struct timeval tv = { .tv_sec = PLC_CTL_TIMEOUT_S };
    char line[sizeof(s_cmd) + 2], buf[sizeof(s_msg)];
    size_t len = 0;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", PLC_SOCKET);
    snprintf(s_msg, sizeof(s_msg), "the PLC does not answer");
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return PC_ERROR;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int n = snprintf(line, sizeof(line), "%s\n", s_cmd);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0 && send(s, line, (size_t)n, MSG_NOSIGNAL) == n) {
        while (len < sizeof(buf) - 1) {
            ssize_t k = recv(s, buf + len, sizeof(buf) - 1 - len, 0);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) break;
            len += (size_t)k;
            if (memchr(buf, '\n', len)) break;
        }
    }
    close(s);
    buf[len] = '\0';
    char *nl = strchr(buf, '\n');
    if (!nl) return PC_ERROR;         /* nothing, or cut off */
    *nl = '\0';
    if (strcmp(buf, "ok") == 0) { s_msg[0] = '\0'; return PC_OK; }
    snprintf(s_msg, sizeof(s_msg), "%s", strncmp(buf, "error ", 6) == 0 ? buf + 6 : buf);
    return PC_ERROR;
}

static void *run(void *arg)
{
    (void)arg;
    atomic_store(&s_state, talk());
    return NULL;
}

int pc_send(const char *cmd)
{
    pthread_attr_t at;
    pthread_t t;
    if (atomic_load(&s_state) == PC_BUSY) return -1;
    snprintf(s_cmd, sizeof(s_cmd), "%s", cmd);
    fprintf(stderr, "[HMI] PLC command on the touchscreen: %s\n", s_cmd);
    atomic_store(&s_state, PC_BUSY);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&t, &at, run, NULL);
    pthread_attr_destroy(&at);
    if (rc != 0) {
        snprintf(s_msg, sizeof(s_msg), "%s", strerror(rc));
        atomic_store(&s_state, PC_ERROR);
    }
    return 0;
}

pc_state_t pc_poll(char *msg, size_t n)
{
    pc_state_t s = atomic_load(&s_state);
    if (s == PC_OK || s == PC_ERROR) {
        snprintf(msg, n, "%s", s_msg);
        atomic_store(&s_state, PC_IDLE);
    }
    return s;
}
