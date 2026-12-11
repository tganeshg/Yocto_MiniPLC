/*
 * mqtt-publisher --- FlexiDon iX MQTT connector (design 03).
 *
 * Step 0 skeleton: proves the recipe, the libmosquitto link and the path to a
 * broker. Rules, tags, ring buffer and status come in steps 1 to 4.
 *
 *   mqtt-publisher --version
 *   mqtt-publisher --hello HOST [PORT] [BASE]   connect, publish one retained
 *                                               <BASE>/status, wait for the ack
 */
#include <mosquitto.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MQTT_PUBLISHER_VERSION "0.1.0"

static int g_acked;
static int g_conn_rc = -1;

static void on_connect(struct mosquitto *m, void *ud, int rc)
{
    (void)m; (void)ud;
    g_conn_rc = rc;
}

static void on_publish(struct mosquitto *m, void *ud, int mid)
{
    (void)m; (void)ud; (void)mid;
    g_acked = 1;
}

static int hello(const char *host, int port, const char *base)
{
    char id[64], topic[160], payload[160];
    snprintf(id, sizeof(id), "flexidon-hello-%d", (int)getpid());
    snprintf(topic, sizeof(topic), "%s/status", base);
    snprintf(payload, sizeof(payload),
             "{\"online\":true,\"skeleton\":true,\"fw\":\"%s\",\"ts\":%lld}",
             MQTT_PUBLISHER_VERSION, (long long)time(NULL) * 1000);

    struct mosquitto *m = mosquitto_new(id, true, NULL);
    if (!m) { fprintf(stderr, "[MQTT] out of memory\n"); return 1; }
    mosquitto_connect_callback_set(m, on_connect);
    mosquitto_publish_callback_set(m, on_publish);

    int rc = mosquitto_connect(m, host, port, 30);
    if (rc != MOSQ_ERR_SUCCESS) {
        fprintf(stderr, "[MQTT] cannot reach %s:%d: %s\n", host, port,
                rc == MOSQ_ERR_ERRNO ? strerror(errno) : mosquitto_strerror(rc));
        mosquitto_destroy(m);
        return 1;
    }
    int result = 1;
    for (int i = 0; i < 50 && g_conn_rc < 0; i++) mosquitto_loop(m, 100, 1);    /* CONNACK, 5 s */
    if (g_conn_rc != 0) {
        fprintf(stderr, "[MQTT] broker refused: %s\n",
                g_conn_rc < 0 ? "no answer" : mosquitto_connack_string(g_conn_rc));
        goto out;
    }
    rc = mosquitto_publish(m, NULL, topic, (int)strlen(payload), payload, 1, true);
    if (rc != MOSQ_ERR_SUCCESS) {
        fprintf(stderr, "[MQTT] publish failed: %s\n", mosquitto_strerror(rc));
        goto out;
    }
    for (int i = 0; i < 50 && !g_acked; i++) mosquitto_loop(m, 100, 1);          /* PUBACK, 5 s */
    if (!g_acked) { fprintf(stderr, "[MQTT] no acknowledgement from the broker\n"); goto out; }
    printf("[MQTT] published %s to %s:%d: %s\n", topic, host, port, payload);
    result = 0;
out:
    mosquitto_disconnect(m);
    mosquitto_destroy(m);
    return result;
}

int main(int argc, char **argv)
{
    int maj, min, rev;
    mosquitto_lib_version(&maj, &min, &rev);
    if (argc >= 2 && !strcmp(argv[1], "--version")) {
        printf("mqtt-publisher %s, libmosquitto %d.%d.%d\n", MQTT_PUBLISHER_VERSION, maj, min, rev);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "--hello")) {
        int port = argc >= 4 ? atoi(argv[3]) : 1883;
        const char *base = argc >= 5 ? argv[4] : "flexidon/hello";
        if (port < 1 || port > 65535) { fprintf(stderr, "bad port\n"); return 2; }
        mosquitto_lib_init();
        int r = hello(argv[2], port, base);
        mosquitto_lib_cleanup();
        return r;
    }
    fprintf(stderr, "usage: %s --version | --hello HOST [PORT] [BASE]\n"
                    "(step 0 skeleton: the service mode comes with step 2)\n", argv[0]);
    return 2;
}
