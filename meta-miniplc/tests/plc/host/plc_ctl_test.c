/* Run / stop from the touchscreen (plc_ctl.c) against a server that can misbehave. */
#define _GNU_SOURCE
#include "plc_ctl.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); bad++; } else good++; } while (0)
static int good, bad, ls;
static const char *reply;            /* NULL: close at once, "hang": no answer, else in two parts */
static char got[64];

static void *server(void *arg)
{
    (void)arg;
    int c = accept(ls, NULL, NULL);
    const char *r = reply;
    if (r) {
        ssize_t k = recv(c, got, sizeof(got) - 1, 0);
        got[k > 0 ? k : 0] = '\0';
        if (!strcmp(r, "hang")) sleep(2);
        else {
            size_t n = strlen(r), h = n / 2;
            (void)!send(c, r, h, MSG_NOSIGNAL);
            usleep(20000);
            (void)!send(c, r + h, n - h, MSG_NOSIGNAL);
        }
    }
    close(c);
    return NULL;
}

static pc_state_t wait(char *msg, size_t n)
{
    pc_state_t s;
    for (int i = 0; i < 600; i++) {
        if ((s = pc_poll(msg, n)) != PC_BUSY) return s;
        usleep(5000);
    }
    return PC_BUSY;
}

static pc_state_t ask(const char *cmd, const char *answer, char *msg, size_t n)
{
    pthread_t t;
    struct timespec a, b;
    reply = answer;
    pthread_create(&t, NULL, server, NULL);
    clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK(pc_send(cmd) == 0);
    clock_gettime(CLOCK_MONOTONIC, &b);
    CHECK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 < 50);   /* the screen never waits */
    if (answer && !strcmp(answer, "hang")) CHECK(pc_send("stop") == -1);            /* one at a time */
    pc_state_t s = wait(msg, n);
    pthread_join(t, NULL);
    return s;
}

int main(void)
{
    char m[120] = "";
    CHECK(pc_poll(m, sizeof(m)) == PC_IDLE);
    CHECK(pc_send("run") == 0 && wait(m, sizeof(m)) == PC_ERROR && strstr(m, "does not answer"));   /* no plc-runtime */
    CHECK(pc_poll(m, sizeof(m)) == PC_IDLE);                                                         /* reported once */

    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", PLC_SOCKET);
    ls = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 4) != 0) { perror("server"); return 2; }

    CHECK(ask("run", "ok\n", m, sizeof(m)) == PC_OK && !strcmp(got, "run\n"));
    CHECK(ask("stop", "ok\n", m, sizeof(m)) == PC_OK && !strcmp(got, "stop\n"));
    CHECK(ask("run", "error reset the fault first\n", m, sizeof(m)) == PC_ERROR && !strcmp(m, "reset the fault first"));
    CHECK(ask("run", "okay\n", m, sizeof(m)) == PC_ERROR);
    CHECK(ask("run", "ok", m, sizeof(m)) == PC_ERROR);                     /* cut off */
    CHECK(ask("run", NULL, m, sizeof(m)) == PC_ERROR);                     /* died */
    CHECK(ask("run", "hang", m, sizeof(m)) == PC_ERROR && strstr(m, "does not answer"));
    char big[400];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    CHECK(ask("run", big, m, sizeof(m)) == PC_ERROR);
    CHECK(ask("reset", "ok\n", m, sizeof(m)) == PC_OK && !strcmp(got, "reset\n"));   /* still works */
    unlink(PLC_SOCKET);
    printf("%d ok, %d failed\n", good, bad);
    return bad != 0;
}
