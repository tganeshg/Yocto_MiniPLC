/*
 * mqtt_config.h --- MQTT publisher settings (design 03 §5, §6).
 *
 * One parser and one set of checks, shared by plc-firmware (validates a POST,
 * answers 400 with the reason), mqtt-publisher (reads the file on start) and the
 * HMI (shows broker and base topic). No libmosquitto, no pool, no I/O except
 * mqc_load() and mqc_default_client_id().
 *
 * Document (/etc/plc/mqtt.json, mode 0600):
 *   { "enabled", "host", "port", "clientId", "username", "password",
 *     "keepAliveSec", "qos", "baseTopic", "tls": { "enabled", "verifyServer" },
 *     "json": { "enabled" },                      JSON publishing (default on)
 *     "sparkplug": { "enabled", "clientId", "groupId", "edgeNodeId", "primaryHostId",
 *                    "groups": [...], "minIntervalMs", "deadbands": { tag: number } },  design 04 §5
 *     "rules": [ { "name", "enabled", "topic", "method",
 *                  "periodSec", "align",                        periodic
 *                  "trigger": {...}, "edge",                    bit
 *                  "control": {...}, "low", "high", "hysteresis",  leave_range / enter_range
 *                  "data": { "tags": [...], "registers": [ {"start","count"} ] } } ] }
 *
 * A reference ("trigger" / "control") is either { "tag": id [, "bit": n] } or
 * { "register": n [, "bit": n] [, "type": "u16|i16|u32|i32|f32"] }.
 */
#ifndef MQTT_CONFIG_H
#define MQTT_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MQC_CONFIG_FILE      "/etc/plc/mqtt.json"
/* TLS files, mode 0600, written by plc-firmware (REST), never in the JSON:
 * ca.pem (CA that signed the broker; none: the system store), cert.pem + key.pem
 * (client certificate, both or neither). */
#ifndef MQC_TLS_DIR
#define MQC_TLS_DIR          "/etc/plc/mqtt"
#endif
#define MQC_TLS_CA           MQC_TLS_DIR "/ca.pem"
#define MQC_TLS_CERT         MQC_TLS_DIR "/cert.pem"
#define MQC_TLS_KEY          MQC_TLS_DIR "/key.pem"
#define MQC_TLS_SYSTEM_CAS   "/etc/ssl/certs"
/* Sparkplug bdSeq of the last connect (design 04 §7.2): one small write per connect. */
#ifndef MQC_SPB_BDSEQ_FILE
#define MQC_SPB_BDSEQ_FILE   "/etc/plc/mqtt_bdseq"
#endif

#define MQC_MAX_RULES        16
#define MQC_MAX_TAG_ITEMS    64      /* tag ids or "group.*" per rule */
#define MQC_MAX_RANGES       16      /* register ranges per rule */
#define MQC_MAX_REGS         256     /* registers per rule, all ranges together */
#define MQC_POOL_REGS        50000U
#define MQC_PERIOD_MIN_S     1
#define MQC_PERIOD_MAX_S     3600
#define MQC_DEFAULT_PERIOD_S 10

#define MQC_HOST_LEN         254
#define MQC_ID_LEN           65      /* client id, 64 + NUL */
#define MQC_USER_LEN         129
#define MQC_PASS_LEN         129
#define MQC_TOPIC_LEN        97      /* base topic and rule topic, 96 + NUL */
#define MQC_NAME_LEN         33      /* rule name, 32 + NUL */
#define MQC_TAG_LEN          64      /* = MDCU_TAG_ID_LEN */
#define MQC_SPB_ID_LEN       65      /* group, edge node, primary host id: 64 + NUL */
#define MQC_SPB_MAX_GROUPS   32
#define MQC_SPB_MAX_DEADBANDS 64
#define MQC_SPB_DEFAULT_GROUP "flexidon"
#define MQC_SPB_MIN_INTERVAL_MS 1000

typedef enum { MQC_PERIODIC = 0, MQC_BIT, MQC_LEAVE_RANGE, MQC_ENTER_RANGE } mqc_method_t;
typedef enum { MQC_EDGE_RISING = 1, MQC_EDGE_FALLING = 2, MQC_EDGE_BOTH = 3 } mqc_edge_t;
typedef enum { MQC_T_U16 = 0, MQC_T_I16, MQC_T_U32, MQC_T_I32, MQC_T_F32 } mqc_regtype_t;

/* A trigger bit or a control value: a tag, or pool register(s). */
typedef struct {
    char          tag[MQC_TAG_LEN];  /* "" when it is a register */
    int32_t       reg;               /* -1 when it is a tag */
    int8_t        bit;               /* -1: whole value; else the bit number */
    mqc_regtype_t type;              /* registers only */
} mqc_ref_t;

typedef struct { uint16_t start, count; } mqc_range_t;

typedef struct {
    char         name[MQC_NAME_LEN];
    bool         enabled;
    char         topic[MQC_TOPIC_LEN];   /* "" = data/<name> */
    mqc_method_t method;
    /* periodic */
    uint32_t     period_s;
    bool         align;
    /* bit */
    mqc_ref_t    trigger;
    mqc_edge_t   edge;
    /* leave_range / enter_range */
    mqc_ref_t    control;
    double       low, high, hysteresis;
    /* what is published */
    char         tags[MQC_MAX_TAG_ITEMS][MQC_TAG_LEN];   /* id or "group.*" */
    uint32_t     n_tags;
    mqc_range_t  ranges[MQC_MAX_RANGES];
    uint32_t     n_ranges;
} mqc_rule_t;

typedef struct {
    bool       enabled;
    char       host[MQC_HOST_LEN];
    uint16_t   port;
    char       client_id[MQC_ID_LEN];   /* "" = flexidon-<last 6 of MAC> */
    char       username[MQC_USER_LEN];
    char       password[MQC_PASS_LEN];
    bool       password_set;            /* "password" was present and not empty */
    uint16_t   keepalive_s;
    uint8_t    qos;
    char       base_topic[MQC_TOPIC_LEN]; /* "" = flexidon/<client id> */
    bool       tls;
    bool       tls_verify;
    bool       json_enabled;            /* "json.enabled", default true (design 04) */
    struct {
        bool     enabled;
        char     client_id[MQC_ID_LEN];         /* "" = <client id>-spb */
        char     group_id[MQC_SPB_ID_LEN];      /* default MQC_SPB_DEFAULT_GROUP */
        char     edge_node_id[MQC_SPB_ID_LEN];  /* "" = the client id */
        char     primary_host_id[MQC_SPB_ID_LEN]; /* "" = none */
        bool     has_groups;                    /* false: every tag group except mqtt */
        char     groups[MQC_SPB_MAX_GROUPS][MQC_TAG_LEN];
        uint32_t n_groups;
        uint32_t min_interval_ms;
        struct { char tag[MQC_TAG_LEN]; double value; } deadbands[MQC_SPB_MAX_DEADBANDS];
        uint32_t n_deadbands;
    } spb;
    mqc_rule_t rules[MQC_MAX_RULES];
    uint32_t   n_rules;
} mqc_config_t;

struct json_object;

/* Defaults: disabled, port 1883, keep-alive 30, QoS 1, TLS off with server
 * check on, no rules. */
void mqc_defaults(mqc_config_t *c);

/* Parse and check a whole document. On error returns -1 and writes the first
 * problem to err as "<field>: <reason>", e.g. "rules[2].low: must be below high".
 * Unknown keys are ignored. The tag names are checked for form only, not that
 * the tag exists (a Modbus device may be added later). */
int mqc_parse(struct json_object *doc, mqc_config_t *c, char *err, size_t errlen);

/* Read and parse a file. A missing file gives the defaults and returns 0. */
int mqc_load(const char *path, mqc_config_t *c, char *err, size_t errlen);

/* Back to a document. with_secret = false leaves out the password and adds
 * "passwordSet" instead (what REST GET answers). */
struct json_object *mqc_to_json(const mqc_config_t *c, bool with_secret);

/* "flexidon-801acf" from the MAC of eth0 (MQC_MAC_FILE), "flexidon" if unreadable. */
void mqc_default_client_id(char *out, size_t n);
/* The client id and base topic in use, with the defaults filled in. */
void mqc_client_id(const mqc_config_t *c, char *out, size_t n);
/* Sparkplug client id and edge node id in use (design 04 §5). */
void mqc_spb_client_id(const mqc_config_t *c, char *out, size_t n);
void mqc_spb_edge_node_id(const mqc_config_t *c, char *out, size_t n);
/* Is this tag group published over Sparkplug? (never "mqtt" by default) */
bool mqc_spb_group_on(const mqc_config_t *c, const char *group);
/* Deadband for a tag, 0 if none. */
double mqc_spb_deadband(const mqc_config_t *c, const char *tag_id);
void mqc_base_topic(const mqc_config_t *c, char *out, size_t n);
/* Full topic of a rule: <base>/<topic> or <base>/data/<name>. */
void mqc_rule_topic(const mqc_config_t *c, const mqc_rule_t *r, char *out, size_t n);

/* One periodic rule per group, every MQC_DEFAULT_PERIOD_S, aligned (§6.5).
 * Replaces the rules; at most MQC_MAX_RULES groups are taken. */
void mqc_default_rules(mqc_config_t *c, const char *const *groups, uint32_t n_groups);

/* True if the tag id matches the item ("meter1.*" or an exact id). */
bool mqc_tag_item_matches(const char *item, const char *tag_id);

const char *mqc_method_name(mqc_method_t m);
const char *mqc_edge_name(mqc_edge_t e);
const char *mqc_regtype_name(mqc_regtype_t t);
/* Registers a register control value uses: 1 or 2. */
int mqc_regtype_words(mqc_regtype_t t);

#endif
