/* Read-only view of the MQTT services, see mqtt_view.h. */
#include "mqtt_view.h"
#include "mqtt_config.h"

#include <mdcu_pool.h>
#include <mdcu_regmap.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

/* What is shown from a settings file, kept until the file changes. */
typedef struct {
    bool have, enabled;
    struct timespec mtime;
    char broker[280], topic[180];
} file_t;

static void refresh(mqv_which_t which, file_t *f)
{
    const char *path = which == MQV_JSON ? MQC_CONFIG_FILE : MQC_SPB_CONFIG_FILE;
    struct stat st;
    if (stat(path, &st) != 0) {
        memset(f, 0, sizeof(*f));
        return;
    }
    if (f->have && st.st_mtim.tv_sec == f->mtime.tv_sec && st.st_mtim.tv_nsec == f->mtime.tv_nsec) return;
    static mqc_config_t c;             /* about 70 kB: never on the stack */
    char err[128];
    (void)(which == MQV_JSON ? mqc_load : mqc_spb_load)(path, &c, err, sizeof(err));   /* refused: off */
    f->enabled = c.enabled;
    snprintf(f->broker, sizeof(f->broker), "%s:%u", c.host, c.port);
    if (which == MQV_JSON) {
        mqc_base_topic(&c, f->topic, sizeof(f->topic));
    } else {
        char node[MQC_SPB_ID_LEN];
        mqc_spb_edge_node_id(&c, node, sizeof(node));
        snprintf(f->topic, sizeof(f->topic), "spBv1.0/%s/%s", c.spb.group_id, node);
    }
    f->mtime = st.st_mtim;
    f->have = true;
}

void mqv_get(mqv_which_t which, mqtt_view_t *v)
{
    static file_t files[2];
    file_t *f = &files[which];
    bool js = which == MQV_JSON;
    memset(v, 0, sizeof(*v));
    refresh(which, f);
    v->configured = f->have;
    v->enabled = f->enabled;
    memcpy(v->broker, f->broker, sizeof(v->broker));
    memcpy(v->topic, f->topic, sizeof(v->topic));
    if (!mdcu_pool_is_open()) return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint32_t alive = mdcu_get_u32(js ? MDCU_SYS_MQT_ALIVE_SEC : MDCU_SYS_SPB_ALIVE_SEC);
    v->running = alive != 0 && (uint32_t)t.tv_sec - alive <= MDCU_SYS_MQT_ALIVE_MAX_SEC;
    if (!v->running) return;                       /* flags of a dead writer mean nothing */
    uint16_t fl = mdcu_get_u16(js ? MDCU_SYS_MQT_FLAGS : MDCU_SYS_SPB_FLAGS);
    v->connected = (fl & MDCU_SYS_MQT_FLAG_CONNECTED) != 0;
    v->clock_unset = js && (fl & MDCU_SYS_MQT_FLAG_NO_CLOCK) != 0;
    v->err = mdcu_get_u16(js ? MDCU_SYS_MQT_LAST_ERR : MDCU_SYS_SPB_LAST_ERR);
    v->items = mdcu_get_u16(js ? MDCU_SYS_MQT_RULES : MDCU_SYS_SPB_METRICS);
    v->devices = js ? 0 : mdcu_get_u16(MDCU_SYS_SPB_DEVICES);
    v->sent = mdcu_get_u32(js ? MDCU_SYS_MQT_SENT : MDCU_SYS_SPB_SENT);
    v->buffered = mdcu_get_u16(js ? MDCU_SYS_MQT_BUFFERED : MDCU_SYS_SPB_BUFFERED);
    v->dropped = mdcu_get_u32(js ? MDCU_SYS_MQT_DROPPED : MDCU_SYS_SPB_DROPPED);
    v->last_ok_sec = mdcu_get_u32(js ? MDCU_SYS_MQT_LAST_OK_SEC : MDCU_SYS_SPB_LAST_OK_SEC);
}

const char *mqv_err_text(uint16_t err)
{
    switch (err) {
    case MDCU_MQT_ERR_NONE:     return "Connecting";
    case MDCU_MQT_ERR_DNS:      return "Host not found";
    case MDCU_MQT_ERR_REFUSED:  return "Refused";
    case MDCU_MQT_ERR_AUTH:     return "Login refused";
    case MDCU_MQT_ERR_TLS:      return "TLS failed";
    case MDCU_MQT_ERR_TIMEOUT:  return "No answer";
    case MDCU_MQT_ERR_LOST:     return "Link lost";
    case MDCU_MQT_ERR_PROTOCOL: return "Protocol error";
    default:                    return "Error";
    }
}
