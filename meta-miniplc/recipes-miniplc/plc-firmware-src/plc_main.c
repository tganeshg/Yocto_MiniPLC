#include "api/rest_api.h"
#include "api/rest_plc.h"
#include "config/device_config.h"
#include "core/ntp_watch.h"
#include "core/paths.h"
#include "core/tag_registry.h"

#include <mdcu_pool.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct mg_context *g_http;
static volatile sig_atomic_t g_quit;

static DeviceConfig g_cfg;

static void on_signal(int signo)
{
    (void)signo;
    g_quit = 1;
    rest_api_stop(g_http);
    g_http = NULL;
}

int main(void)
{
    mkdir("/etc/plc", 0755);
    mkdir("/var/lib/plc", 0755);
    mkdir("/var/lib/plc/hmi", 0755);

    device_config_load_file(MINIPLC_CONFIG_FILE, &g_cfg);

    /* Map the shared MDCU register pool (/dev/shm/mdcu_pool). This is the
     * universal process image the web UI reads via /api/regs. Non-fatal if it
     * fails — the REST API still serves, /api/regs just reports unavailable. */
    if (mdcu_pool_open() != 0)
        perror("plc_firmware: mdcu_pool_open");
    else
        (void)tag_registry_rebuild();   /* before the drivers start (init order) */

    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    if (ntp_watch_start() != 0)
        fputs("plc_firmware: NTP watch failed to start\n", stderr);

    g_http = rest_api_start(&g_cfg);
    if (!g_http) {
        fputs("plc_firmware: REST API (civetweb) failed to start\n", stderr);
    }

    while (!g_quit) {
        sleep(2);                       /* cut short by a signal */
        if (mdcu_pool_is_open())
            tag_registry_poll();        /* settings files changed by hand */
    }

    rest_plc_stop();
    return EXIT_SUCCESS;
}
