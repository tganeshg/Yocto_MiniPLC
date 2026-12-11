/* Read-only view of the MQTT publisher, see mqtt_view.h. */
#include "mqtt_view.h"
#include "mqtt_config.h"

#include <mdcu_pool.h>
#include <mdcu_regmap.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static mqc_config_t s_cfg;           /* about 70 kB: static, never on the stack */
static struct timespec s_mtime;
static bool s_have;

static void refresh(void)
{
    struct stat st;
    if (stat(MQC_CONFIG_FILE, &st) != 0) {
        s_have = false;
        memset(&s_mtime, 0, sizeof(s_mtime));
        return;
    }
    if (s_have && st.st_mtim.tv_sec == s_mtime.tv_sec && st.st_mtim.tv_nsec == s_mtime.tv_nsec) return;
    char err[128];
    if (mqc_load(MQC_CONFIG_FILE, &s_cfg, err, sizeof(err)) != 0) mqc_defaults(&s_cfg);
    s_mtime = st.st_mtim;
    s_have = true;
}

void mqv_get(mqtt_view_t *v)
{
    memset(v, 0, sizeof(*v));
    refresh();
    v->configured = s_have;
    v->enabled = s_have && s_cfg.enabled;
    if (v->enabled) {
        snprintf(v->broker, sizeof(v->broker), "%s:%u", s_cfg.host, s_cfg.port);
        mqc_base_topic(&s_cfg, v->base_topic, sizeof(v->base_topic));
    }
    if (!mdcu_pool_is_open()) return;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint32_t alive = mdcu_get_u32(MDCU_SYS_MQT_ALIVE_SEC);
    v->running = alive != 0 && (uint32_t)t.tv_sec - alive <= MDCU_SYS_MQT_ALIVE_MAX_SEC;
    if (!v->running) return;                       /* flags of a dead writer mean nothing */
    uint16_t f = mdcu_get_u16(MDCU_SYS_MQT_FLAGS);
    v->connected = (f & MDCU_SYS_MQT_FLAG_CONNECTED) != 0;
    v->clock_unset = (f & MDCU_SYS_MQT_FLAG_NO_CLOCK) != 0;
    v->err = mdcu_get_u16(MDCU_SYS_MQT_LAST_ERR);
    v->rules = mdcu_get_u16(MDCU_SYS_MQT_RULES);
    v->sent = mdcu_get_u32(MDCU_SYS_MQT_SENT);
    v->buffered = mdcu_get_u16(MDCU_SYS_MQT_BUFFERED);
    v->dropped = mdcu_get_u32(MDCU_SYS_MQT_DROPPED);
    v->last_ok_sec = mdcu_get_u32(MDCU_SYS_MQT_LAST_OK_SEC);
    v->last_fire_sec = mdcu_get_u32(MDCU_SYS_MQT_LAST_FIRE_SEC);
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
