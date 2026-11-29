/*
 * ntp_watch --- keep chronyd from sitting on a failed DNS lookup.
 *
 * When chronyd can't resolve a server name it retries with a delay that doubles
 * up to 3584 s. After a long outage the device (no RTC battery, boots in 2018)
 * would keep the wrong time for up to an hour after the network is back.
 *
 * So every NTP_WATCH_SEC we ask chronyd whether any source still has an unknown
 * address and, only then, tell it to resolve again. Polling rather than hooking
 * "got an address" also covers static IPs and DNS/internet that comes back
 * after the link does. With chronyd stopped (NTP disabled) this does nothing.
 */
#define _GNU_SOURCE
#include "ntp_watch.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#define NTP_WATCH_SEC 30

/* Sources whose name is not resolved yet; -1 if chronyd doesn't answer. */
static int unresolved_sources(void)
{
    FILE *p = popen("chronyc -n activity 2>/dev/null", "r");
    if (!p)
        return -1;
    char line[128];
    int n = -1;
    while (fgets(line, sizeof(line), p))
        if (strstr(line, "with unknown address"))
            n = atoi(line);
    pclose(p);
    return n;
}

static void *ntp_watch_main(void *arg)
{
    (void)arg;
    int was_bad = 0;
    for (;;) {
        sleep(NTP_WATCH_SEC);
        int n = unresolved_sources();
        if (n > 0) {
            if (!was_bad)
                syslog(LOG_NOTICE, "NTP: %d server(s) not resolved, asking chronyd to retry", n);
            was_bad = 1;
            (void)!system("chronyc refresh >/dev/null 2>&1");
        } else if (n == 0 && was_bad) {
            syslog(LOG_NOTICE, "NTP: servers resolved");
            was_bad = 0;
        }
    }
    return NULL;
}

int ntp_watch_start(void)
{
    /* Signals must go to the main thread (it waits in pause()). */
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    pthread_t t;
    int rc = pthread_create(&t, NULL, ntp_watch_main, NULL);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (rc == 0)
        pthread_detach(t);
    return rc;
}
