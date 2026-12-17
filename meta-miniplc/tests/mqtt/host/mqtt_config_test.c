/* Settings parser and checks (design 03 §5, §6). */
#include "check.h"
#include "mqtt_config.h"

#include <json-c/json.h>

#include <stdlib.h>
#include <string.h>

static char err[256];
static mqc_config_t cfg;

/* Parse JSON text; returns the parser's result. */
static int parse(const char *text)
{
    struct json_object *d = json_tokener_parse(text);
    int rc = mqc_parse(d, &cfg, err, sizeof(err));
    if (d) json_object_put(d);
    return rc;
}

/* The same for a Sparkplug document. */
static int sparse(const char *text)
{
    struct json_object *d = json_tokener_parse(text);
    int rc = mqc_spb_parse(d, &cfg, err, sizeof(err));
    if (d) json_object_put(d);
    return rc;
}

/* A minimal valid document with one rule inserted. */
static int rule(const char *rule_json)
{
    char doc[4096];
    snprintf(doc, sizeof(doc), "{\"enabled\":true,\"host\":\"192.168.137.10\",\"rules\":[%s]}", rule_json);
    return parse(doc);
}

#define OK(expr) do { int _r = (expr); CHECK(_r == 0, "%s -> %s", #expr, err); } while (0)
#define BAD(expr, needle) do { int _r = (expr); CHECK(_r != 0 && strstr(err, needle), "%s -> rc %d, '%s' (want '%s')", #expr, _r, err, needle); } while (0)

static const char *P = "\"data\":{\"tags\":[\"meter1.*\"]}";

static void test_defaults(void)
{
    OK(parse("{}"));
    CHECK(!cfg.enabled && cfg.port == 1883 && cfg.keepalive_s == 30 && cfg.qos == 1, "defaults");
    CHECK(!cfg.tls && cfg.tls_verify && cfg.n_rules == 0, "tls defaults");
    OK(parse("{\"tls\":{\"enabled\":true}}"));
    CHECK(cfg.port == 8883, "TLS port default 8883 (%u)", cfg.port);
    OK(parse("{\"tls\":{\"enabled\":true},\"port\":1884}"));
    CHECK(cfg.port == 1884, "explicit port kept");
    BAD(parse("[]"), "document");
    BAD(parse("{\"enabled\":true,\"rules\":[]}"), "host: is required");
    BAD(parse("{\"enabled\":true,\"host\":\"x\"}"), "rules: at least one rule");
    OK(parse("{\"enabled\":false,\"host\":\"\"}"));
}

static void test_connection(void)
{
    BAD(parse("{\"port\":0}"), "port: must be 1 to 65535");
    BAD(parse("{\"port\":65536}"), "port");
    BAD(parse("{\"port\":\"1883\"}"), "port: must be a whole number");
    BAD(parse("{\"port\":1883.5}"), "port: must be a whole number");
    BAD(parse("{\"host\":\"a b\"}"), "host");
    BAD(parse("{\"host\":\"mqtt://x\"}"), "host");
    OK(parse("{\"host\":\"broker.example.com\"}"));
    OK(parse("{\"host\":\"::1\"}"));
    BAD(parse("{\"clientId\":\"has space\"}"), "clientId");
    char longid[200] = "{\"clientId\":\"";
    for (int i = 0; i < 65; i++) strcat(longid, "a");
    strcat(longid, "\"}");
    BAD(parse(longid), "clientId: is longer than 64");
    BAD(parse("{\"keepAliveSec\":4}"), "keepAliveSec");
    BAD(parse("{\"keepAliveSec\":601}"), "keepAliveSec");
    BAD(parse("{\"qos\":2}"), "qos: must be 0 to 1");
    BAD(parse("{\"enabled\":\"yes\"}"), "enabled: must be true or false");
    BAD(parse("{\"tls\":{\"verifyServer\":1}}"), "tls.verifyServer");
    BAD(parse("{\"tls\":5}"), "tls: must be an object");
    BAD(parse("{\"password\":\"a\\nb\"}"), "password");
    OK(parse("{\"password\":\"s3cret pass\"}"));
    CHECK(cfg.password_set && !strcmp(cfg.password, "s3cret pass"), "password kept");
    OK(parse("{\"password\":\"\"}"));
    CHECK(!cfg.password_set, "empty password is not set");
    OK(parse("{\"futureField\":1}"));
}

static void test_topics(void)
{
    OK(parse("{\"baseTopic\":\"plant/line1/fx1\"}"));
    BAD(parse("{\"baseTopic\":\"/plant\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"plant/\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"plant//x\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"plant/+/x\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"plant/#\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"$SYS/x\"}"), "baseTopic");
    BAD(parse("{\"baseTopic\":\"pl ant\"}"), "baseTopic");

    char t[160];
    OK(parse("{\"clientId\":\"fx1\"}"));
    mqc_base_topic(&cfg, t, sizeof(t));
    CHECK(!strcmp(t, "flexidon/fx1"), "base from client id: %s", t);
    OK(rule("{\"name\":\"energy\",\"method\":\"periodic\",\"data\":{\"tags\":[\"meter1.*\"]}}"));
    mqc_rule_topic(&cfg, &cfg.rules[0], t, sizeof(t));
    CHECK(!strncmp(t, "flexidon/flexidon-", 18) && strstr(t, "/data/energy"), "default rule topic: %s", t);
    OK(parse("{\"baseTopic\":\"plant/fx\",\"rules\":[{\"name\":\"a\",\"method\":\"periodic\",\"topic\":\"alarms/door\",\"data\":{\"tags\":[\"io.di1\"]}}]}"));
    mqc_rule_topic(&cfg, &cfg.rules[0], t, sizeof(t));
    CHECK(!strcmp(t, "plant/fx/alarms/door"), "own rule topic: %s", t);
    mqc_default_client_id(t, sizeof(t));
    CHECK(!strcmp(t, "flexidon-801acf"), "client id from the MAC file: %s", t);
}

static void test_rules(void)
{
    char r[1024];
    /* periodic */
    snprintf(r, sizeof(r), "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":1,%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].period_s == 1 && cfg.rules[0].align && cfg.rules[0].enabled, "periodic 1 s, aligned, on");
    snprintf(r, sizeof(r), "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":3600,\"align\":false,%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].period_s == 3600 && !cfg.rules[0].align, "periodic 3600 s, not aligned");
    snprintf(r, sizeof(r), "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":0,%s}", P); BAD(rule(r), "rules[0].periodSec: must be 1 to 3600");
    snprintf(r, sizeof(r), "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":3601,%s}", P); BAD(rule(r), "periodSec");
    snprintf(r, sizeof(r), "{\"name\":\"p\",\"method\":\"periodic\",%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].period_s == 10, "default period 10 s");
    /* bit */
    snprintf(r, sizeof(r), "{\"name\":\"door\",\"method\":\"bit\",\"trigger\":{\"tag\":\"io.di1\"},%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].edge == MQC_EDGE_RISING && cfg.rules[0].trigger.bit == -1 && cfg.rules[0].trigger.reg == -1, "bit: rising default, whole value");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"tag\":\"modbus1.status\",\"bit\":3},\"edge\":\"both\",%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].trigger.bit == 3 && cfg.rules[0].edge == MQC_EDGE_BOTH, "bit 3 of a tag, both edges");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"register\":6100,\"bit\":15},\"edge\":\"falling\",%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].trigger.reg == 6100 && cfg.rules[0].trigger.bit == 15 && cfg.rules[0].edge == MQC_EDGE_FALLING, "register bit, falling");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"register\":6100,\"bit\":16},%s}", P); BAD(rule(r), "trigger.bit: must be 0 to 15");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"tag\":\"io.di1\",\"bit\":32},%s}", P); BAD(rule(r), "trigger.bit");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"tag\":\"io.di1\"},\"edge\":\"up\",%s}", P); BAD(rule(r), "edge: must be rising, falling or both");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",%s}", P); BAD(rule(r), "rules[0].trigger: is required");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"tag\":\"io.di1\",\"register\":1},%s}", P); BAD(rule(r), "either \"tag\" or \"register\"");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"tag\":\"IO.DI1\"},%s}", P); BAD(rule(r), "is not a tag name");
    snprintf(r, sizeof(r), "{\"name\":\"s\",\"method\":\"bit\",\"trigger\":{\"register\":50000},%s}", P); BAD(rule(r), "trigger.register");
    /* ranges */
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"modbus1.level\"},\"low\":20,\"high\":100,%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].method == MQC_LEAVE_RANGE && cfg.rules[0].low == 20 && cfg.rules[0].high == 100 && cfg.rules[0].hysteresis == 0, "leave_range 20..100");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"enter_range\",\"control\":{\"register\":6000,\"type\":\"f32\"},\"low\":-1.5,\"high\":2.5,\"hysteresis\":2,%s}", P); OK(rule(r));
    CHECK(cfg.rules[0].method == MQC_ENTER_RANGE && cfg.rules[0].control.type == MQC_T_F32 && cfg.rules[0].hysteresis == 2, "enter_range, f32 register, h=2");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":100,\"high\":20,%s}", P); BAD(rule(r), "rules[0].low: must be below high");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":20,\"high\":20,%s}", P); BAD(rule(r), "low: must be below high");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"high\":20,%s}", P); BAD(rule(r), "rules[0].low: is required");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":20,\"high\":100,\"hysteresis\":-1,%s}", P); BAD(rule(r), "hysteresis: cannot be negative");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":20,\"high\":100,\"hysteresis\":41,%s}", P); BAD(rule(r), "hysteresis: at most half");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":20,\"high\":100,\"hysteresis\":40,%s}", P); OK(rule(r));
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\",\"bit\":1},\"low\":20,\"high\":100,%s}", P); BAD(rule(r), "cannot be a bit");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"register\":49999,\"type\":\"u32\"},\"low\":20,\"high\":100,%s}", P); BAD(rule(r), "runs past the last register");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"register\":1,\"type\":\"u64\"},\"low\":20,\"high\":100,%s}", P); BAD(rule(r), "type must be");
    snprintf(r, sizeof(r), "{\"name\":\"lvl\",\"method\":\"leave_range\",\"control\":{\"tag\":\"a.b\"},\"low\":\"20\",\"high\":100,%s}", P); BAD(rule(r), "low: must be a number");
    /* names, methods */
    snprintf(r, sizeof(r), "{\"name\":\"Bad Name\",\"method\":\"periodic\",%s}", P); BAD(rule(r), "rules[0].name");
    snprintf(r, sizeof(r), "{\"method\":\"periodic\",%s}", P); BAD(rule(r), "rules[0].name");
    snprintf(r, sizeof(r), "{\"name\":\"x\",\"method\":\"sometimes\",%s}", P); BAD(rule(r), "method: must be periodic");
    snprintf(r, sizeof(r), "{\"name\":\"x\",\"method\":7,%s}", P); BAD(rule(r), "method: must be text");
    snprintf(r, sizeof(r), "{\"name\":\"x\",\"method\":\"periodic\",\"topic\":\"status\",%s}", P); BAD(rule(r), "used by the publisher");
    snprintf(r, sizeof(r), "{\"name\":\"a\",\"method\":\"periodic\",%s},{\"name\":\"a\",\"method\":\"periodic\",%s}", P, P); BAD(rule(r), "rules[1].name: \"a\" is used twice");
    snprintf(r, sizeof(r), "{\"name\":\"a\",\"method\":\"periodic\",\"topic\":\"data/b\",%s},{\"name\":\"b\",\"method\":\"periodic\",%s}", P, P);
    BAD(rule(r), "rules[1].topic: \"data/b\" is also used by rule a");
    /* 16 rules ok, 17 not */
    char many[8192] = "";
    for (int i = 0; i < 17; i++) {
        char one[160];
        snprintf(one, sizeof(one), "%s{\"name\":\"r%d\",\"method\":\"periodic\",%s}", i ? "," : "", i, P);
        strcat(many, one);
        if (i == 15) { OK(rule(many)); CHECK(cfg.n_rules == 16, "16 rules"); }
    }
    BAD(rule(many), "rules: at most 16 rules");
}

static void test_data(void)
{
    char r[8192];
    OK(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"tags\":[\"meter1.*\",\"io.di1\"],\"registers\":[{\"start\":6000,\"count\":10},{\"start\":49999}]}}"));
    CHECK(cfg.rules[0].n_tags == 2 && cfg.rules[0].n_ranges == 2 && cfg.rules[0].ranges[1].count == 1, "tags and ranges, count default 1");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\"}"), "rules[0].data: is required");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{}}"), "needs at least one tag or register");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"tags\":[\"*\"]}}"), "data.tags[0]");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"tags\":[\"meter1.\"]}}"), "data.tags[0]");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"tags\":[\"io.di1\",\"io.di1\"]}}"), "is listed twice");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"registers\":[{\"start\":49999,\"count\":2}]}}"), "runs past the last register");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"registers\":[{\"count\":2}]}}"), "start is required");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"registers\":[{\"start\":0,\"count\":257}]}}"), "count: must be 1 to 256");
    BAD(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"registers\":[{\"start\":0,\"count\":200},{\"start\":1000,\"count\":57}]}}"), "at most 256 registers per rule");
    OK(rule("{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"registers\":[{\"start\":0,\"count\":200},{\"start\":1000,\"count\":56}]}}"));
    /* 64 tag items ok, 65 not */
    strcpy(r, "{\"name\":\"d\",\"method\":\"periodic\",\"data\":{\"tags\":[");
    for (int i = 0; i < 65; i++) {
        char one[32];
        snprintf(one, sizeof(one), "%s\"g.t%d\"", i ? "," : "", i);
        strcat(r, one);
    }
    strcat(r, "]}}");
    BAD(rule(r), "at most 64 tag items");
    /* matching */
    CHECK(mqc_tag_item_matches("meter1.*", "meter1.voltage_l1"), "group matches");
    CHECK(!mqc_tag_item_matches("meter1.*", "meter10.voltage"), "group does not match a longer name");
    CHECK(!mqc_tag_item_matches("meter1.*", "meter1"), "group does not match the bare name");
    CHECK(mqc_tag_item_matches("plc.motor.*", "plc.motor.speed"), "dotted group");
    CHECK(mqc_tag_item_matches("io.di1", "io.di1") && !mqc_tag_item_matches("io.di1", "io.di10"), "exact id");
}

/* design 04 §5: the Sparkplug document, its own broker */
static void test_sparkplug(void)
{
    char a[200];
    OK(sparse("{}"));
    CHECK(cfg.kind == MQC_KIND_SPB && !cfg.enabled && !cfg.host[0] && cfg.port == 1883 && cfg.keepalive_s == 30 && !cfg.tls && cfg.tls_verify,
          "sparkplug defaults: off, no broker");
    CHECK(!strcmp(cfg.spb.group_id, "flexidon"), "sparkplug defaults: group");
    CHECK(cfg.n_rules == 1 && !strcmp(cfg.rules[0].name, "changes") && cfg.rules[0].enabled && cfg.rules[0].method == MQC_PERIODIC
          && cfg.rules[0].period_s == 1 && cfg.rules[0].align && cfg.rules[0].n_tags == 1 && !strcmp(cfg.rules[0].tags[0], "*"),
          "no rules in the file: rule changes, periodic 1 s on the clock, every tag");
    mqc_client_id(&cfg, a, sizeof(a));
    CHECK(!strncmp(a, "flexidon-", 9) && !strcmp(a + strlen(a) - 4, "-spb"), "default client id %s", a);
    mqc_spb_edge_node_id(&cfg, a, sizeof(a));
    CHECK(!strncmp(a, "flexidon-", 9) && !strstr(a, "-spb"), "default edge node id %s", a);
    OK(sparse("{\"enabled\":true,\"host\":\"scada\",\"port\":1999,\"clientId\":\"a/b\",\"username\":\"u2\",\"password\":\"p2\",\"keepAliveSec\":20,"
              "\"tls\":{\"enabled\":true,\"verifyServer\":false}}"));
    CHECK(cfg.enabled && !strcmp(cfg.host, "scada") && cfg.port == 1999 && !strcmp(cfg.client_id, "a/b") && !strcmp(cfg.username, "u2")
          && !strcmp(cfg.password, "p2") && cfg.keepalive_s == 20 && cfg.tls && !cfg.tls_verify, "its own broker; no rules needed");
    mqc_client_id(&cfg, a, sizeof(a));
    CHECK(!strcmp(a, "a/b"), "client id as given");
    mqc_tls_path(&cfg, MQC_TLS_KEY, a, sizeof(a));
    CHECK(!strcmp(a, "/etc/plc/sparkplug/key.pem"), "its own certificate folder: %s", a);
    OK(sparse("{\"tls\":{\"enabled\":true}}"));
    CHECK(cfg.port == 8883, "TLS: port 8883 by default");
    BAD(sparse("{\"enabled\":true}"), "host: is required");
    BAD(sparse("{\"port\":0}"), "port:");
    BAD(sparse("{\"host\":\"a b\"}"), "host:");
    BAD(sparse("{\"enabled\":1}"), "enabled: must be true or false");
    BAD(sparse("{\"groupId\":\"a/b\"}"), "groupId");
    BAD(sparse("{\"groupId\":\"\"}"), "groupId");
    BAD(sparse("{\"groupId\":\"a+\"}"), "groupId");
    BAD(sparse("{\"edgeNodeId\":\"a b\"}"), "edgeNodeId");
    BAD(sparse("{\"primaryHostId\":\"#\"}"), "primaryHostId");
    char longid[100];
    memset(longid, 'x', 65);
    longid[65] = '\0';
    char doc[300];
    snprintf(doc, sizeof(doc), "{\"groupId\":\"%s\"}", longid);
    BAD(sparse(doc), "groupId: is longer than 64");
    OK(sparse("{\"groups\":[\"meter1\",\"plc\"]}"));
    CHECK(cfg.n_rules == 1, "old key groups: ignored (the rules choose the tags)");
    OK(sparse("{\"minIntervalMs\":250,\"deadbands\":{\"a.b\":1}}"));
    CHECK(cfg.n_rules == 1 && cfg.rules[0].method == MQC_PERIODIC, "old keys minIntervalMs, deadbands: ignored, the default rule");

    /* JSON settings saved by the earlier shared layout still load */
    OK(parse("{\"json\":{\"enabled\":true},\"sparkplug\":{\"enabled\":false,\"clientId\":\"x\"}}"));
    mqc_tls_path(&cfg, MQC_TLS_CA, a, sizeof(a));
    CHECK(cfg.kind == MQC_KIND_JSON && !strcmp(a, "/etc/plc/mqtt/ca.pem"), "JSON keeps its folder: %s", a);

    static mqc_config_t j, k;
    OK(parse("{\"enabled\":true,\"host\":\"Scada\",\"clientId\":\"x\",\"rules\":[{\"name\":\"p\",\"method\":\"periodic\",\"data\":{\"tags\":[\"io.*\"]}}]}"));
    j = cfg;
    OK(sparse("{\"enabled\":true,\"host\":\"scada\",\"clientId\":\"x\"}"));
    k = cfg;
    CHECK(mqc_same_client(&j, &k), "same broker, same client id: clash");
    k.port = 1884;
    CHECK(!mqc_same_client(&j, &k), "another port: fine");
    k.port = j.port;
    k.enabled = false;
    CHECK(!mqc_same_client(&j, &k), "one off: fine");
    k.enabled = true;
    j.client_id[0] = k.client_id[0] = '\0';
    CHECK(!mqc_same_client(&j, &k), "the default ids differ");

    /* publish rules: the four JSON methods, no topic, tags only, "*" allowed */
#define SR(r) "{\"enabled\":true,\"host\":\"h\",\"rules\":[" r "]}"
    OK(sparse(SR("{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":5,\"align\":false,\"data\":{\"tags\":[\"io.temp1\",\"io.rh1\"]}},"
                 "{\"name\":\"t\",\"method\":\"bit\",\"trigger\":{\"register\":6000,\"bit\":3},\"edge\":\"both\",\"data\":{\"tags\":[\"meter1.*\"]}},"
                 "{\"name\":\"l\",\"method\":\"leave_range\",\"control\":{\"tag\":\"io.temp1\"},\"low\":10,\"high\":30,\"hysteresis\":1,\"data\":{\"tags\":[\"*\"]}},"
                 "{\"name\":\"e\",\"method\":\"enter_range\",\"enabled\":false,\"control\":{\"register\":7000,\"type\":\"f32\"},\"low\":-1,\"high\":1,\"data\":{\"tags\":[\"plc.*\"]}}")));
    CHECK(cfg.n_rules == 4 && cfg.rules[0].method == MQC_PERIODIC && cfg.rules[0].period_s == 5 && !cfg.rules[0].align && cfg.rules[0].n_tags == 2,
          "periodic (the default rule is replaced)");
    CHECK(cfg.rules[1].method == MQC_BIT && cfg.rules[1].trigger.reg == 6000 && cfg.rules[1].trigger.bit == 3 && cfg.rules[1].edge == MQC_EDGE_BOTH, "trigger bit");
    CHECK(cfg.rules[2].method == MQC_LEAVE_RANGE && !strcmp(cfg.rules[2].control.tag, "io.temp1") && cfg.rules[2].hysteresis == 1
          && !strcmp(cfg.rules[2].tags[0], "*"), "leaves a range, all tags");
    CHECK(cfg.rules[3].method == MQC_ENTER_RANGE && !cfg.rules[3].enabled && cfg.rules[3].control.type == MQC_T_F32, "enters a range");
    CHECK(mqc_tag_item_matches("*", "sys.uptime") && mqc_tag_item_matches("*", "meter1.v"), "\"*\" matches every tag");
    OK(sparse("{\"rules\":[]}"));
    CHECK(cfg.n_rules == 0, "an empty list while off: no rules");
    BAD(sparse(SR("")), "rules: at least one rule when Sparkplug B is on");
    BAD(sparse(SR("{\"name\":\"d\",\"method\":\"deadband\",\"data\":{\"tags\":[\"*\"]}}")),
        "rules[0].method: must be periodic, bit, leave_range or enter_range");
    BAD(sparse(SR("{\"name\":\"t\",\"method\":\"trigger\",\"data\":{\"tags\":[\"*\"]}}")), "rules[0].method");
    BAD(sparse(SR("{\"name\":\"p\",\"method\":\"periodic\",\"data\":{\"tags\":[\"io.*\"],\"registers\":[{\"start\":6000,\"count\":2}]}}")),
        "rules[0].data: Sparkplug B sends tags only, no registers");
    BAD(sparse(SR("{\"name\":\"p\",\"method\":\"periodic\",\"data\":{\"tags\":[]}}")), "rules[0].data: needs at least one tag");
    BAD(sparse(SR("{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":0,\"data\":{\"tags\":[\"*\"]}}")), "rules[0].periodSec");
    BAD(sparse(SR("{\"name\":\"r\",\"method\":\"leave_range\",\"control\":{\"tag\":\"io.ai1\"},\"low\":5,\"high\":5,\"data\":{\"tags\":[\"*\"]}}")),
        "rules[0].low: must be below high");
    BAD(sparse(SR("{\"name\":\"a\",\"method\":\"periodic\",\"data\":{\"tags\":[\"*\"]}},{\"name\":\"a\",\"method\":\"periodic\",\"data\":{\"tags\":[\"io.*\"]}}")),
        "rules[1].name: \"a\" is used twice");
    OK(sparse(SR("{\"name\":\"a\",\"method\":\"periodic\",\"topic\":\"x\",\"data\":{\"tags\":[\"*\"]}},{\"name\":\"b\",\"method\":\"periodic\",\"topic\":\"x\",\"data\":{\"tags\":[\"io.*\"]}}")));
    CHECK(!cfg.rules[0].topic[0] && !cfg.rules[1].topic[0], "a topic in a Sparkplug rule is ignored");
    BAD(parse("{\"enabled\":true,\"host\":\"h\",\"rules\":[{\"name\":\"a\",\"method\":\"periodic\",\"data\":{\"tags\":[\"*\"]}}]}"),
        "rules[0].data.tags[0]: must be a tag name or \"group.*\"");
    OK(parse("{}"));
    CHECK(cfg.n_rules == 0, "JSON: no default rule");

    /* round trip */
    OK(sparse("{\"enabled\":true,\"host\":\"h\",\"port\":1884,\"clientId\":\"s\",\"username\":\"u\",\"password\":\"pw\",\"groupId\":\"g\",\"edgeNodeId\":\"n\","
              "\"primaryHostId\":\"ign\",\"groups\":[\"meter1\",\"io\"],\"rules\":["
              "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":2,\"data\":{\"tags\":[\"io.temp1\",\"io.rh1\"]}},"
              "{\"name\":\"t\",\"method\":\"bit\",\"trigger\":{\"tag\":\"io.di1\"},\"edge\":\"falling\",\"data\":{\"tags\":[\"io.*\"]}},"
              "{\"name\":\"l\",\"method\":\"leave_range\",\"control\":{\"register\":7000,\"type\":\"i32\"},\"low\":1,\"high\":9,\"hysteresis\":0.5,\"data\":{\"tags\":[\"*\"]}},"
              "{\"name\":\"e\",\"enabled\":false,\"method\":\"enter_range\",\"control\":{\"tag\":\"io.ai1\"},\"low\":-1,\"high\":1,\"data\":{\"tags\":[\"meter1.*\"]}}]}"));
    CHECK(cfg.n_rules == 4, "four rules, every method");
    static mqc_config_t first;
    first = cfg;
    struct json_object *o = mqc_to_json(&cfg, true);
    CHECK(mqc_spb_parse(o, &cfg, err, sizeof(err)) == 0 && !memcmp(&first, &cfg, sizeof(cfg)), "write and read back: the same (%s)", err);
    const char *js = json_object_to_json_string(o);
    CHECK(strstr(js, "\"rules\"") && !strstr(js, "\"qos\"") && !strstr(js, "\"topic\"") && !strstr(js, "\"registers\"")
          && !strstr(js, "deadband") && !strstr(js, "minIntervalMs"), "rules without topic and registers; no JSON-only keys");
    json_object_put(o);
    o = mqc_to_json(&cfg, false);
    CHECK(!strstr(json_object_to_json_string(o), "pw") && strstr(json_object_to_json_string(o), "\"passwordSet\": true"), "no password for REST");
    json_object_put(o);
}

static void test_roundtrip_and_secret(void)
{
    const char *doc =
        "{\"enabled\":true,\"host\":\"h\",\"port\":1884,\"clientId\":\"c\",\"username\":\"u\",\"password\":\"pw\","
        "\"keepAliveSec\":60,\"qos\":0,\"baseTopic\":\"b/c\",\"tls\":{\"enabled\":true,\"verifyServer\":false},"
        "\"rules\":["
        "{\"name\":\"p\",\"method\":\"periodic\",\"periodSec\":60,\"align\":false,\"data\":{\"tags\":[\"meter1.*\"]}},"
        "{\"name\":\"b\",\"enabled\":false,\"method\":\"bit\",\"trigger\":{\"register\":6100,\"bit\":2},\"edge\":\"both\",\"data\":{\"registers\":[{\"start\":6000,\"count\":4}]}},"
        "{\"name\":\"r\",\"method\":\"enter_range\",\"topic\":\"x/y\",\"control\":{\"register\":7,\"type\":\"i32\"},\"low\":-5,\"high\":5.5,\"hysteresis\":1,\"data\":{\"tags\":[\"io.di1\"]}}]}";
    OK(parse(doc));
    mqc_config_t a = cfg;
    struct json_object *j = mqc_to_json(&a, true);
    OK(mqc_parse(j, &cfg, err, sizeof(err)));
    json_object_put(j);
    CHECK(memcmp(&a, &cfg, sizeof(a)) == 0, "document -> config -> document -> same config");
    j = mqc_to_json(&a, false);
    const char *s = json_object_to_json_string_ext(j, JSON_C_TO_STRING_PLAIN);
    CHECK(!strstr(s, "\"password\":") && !strstr(s, "\"pw\"") && strstr(s, "\"passwordSet\":true"), "secret left out: %s", s);
    json_object_put(j);
}

static void test_file_and_defaults(const char *dir)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/none.json", dir);
    OK(mqc_load(path, &cfg, err, sizeof(err)));
    CHECK(!cfg.enabled && cfg.n_rules == 0, "missing file: defaults");
    snprintf(path, sizeof(path), "%s/bad.json", dir);
    FILE *f = fopen(path, "w"); fputs("{not json", f); fclose(f);
    CHECK(mqc_load(path, &cfg, err, sizeof(err)) != 0 && strstr(err, "not valid JSON") && !cfg.enabled, "damaged file: error, defaults (%s)", err);
    snprintf(path, sizeof(path), "%s/wrong.json", dir);
    f = fopen(path, "w"); fputs("{\"enabled\":true,\"host\":\"h\",\"rules\":[{\"name\":\"x\",\"method\":\"bit\",\"data\":{\"tags\":[\"a.b\"]}}]}", f); fclose(f);
    CHECK(mqc_load(path, &cfg, err, sizeof(err)) != 0 && strstr(err, "trigger") && !cfg.enabled, "invalid file: error, stays off (%s)", err);

    const char *groups[] = { "sys", "io", "plc", "meter1", "modbus1", "plc.motor" };
    mqc_defaults(&cfg);
    mqc_default_rules(&cfg, groups, 6);
    CHECK(cfg.n_rules == 6, "one default rule per group (%u)", cfg.n_rules);
    CHECK(!strcmp(cfg.rules[3].name, "meter1") && !strcmp(cfg.rules[3].tags[0], "meter1.*") &&
          cfg.rules[3].period_s == 10 && cfg.rules[3].align && cfg.rules[3].method == MQC_PERIODIC, "default rule shape");
    CHECK(!strcmp(cfg.rules[5].name, "plc_motor"), "dot in a group name becomes _ (%s)", cfg.rules[5].name);
    cfg.enabled = true; strcpy(cfg.host, "h");
    struct json_object *j = mqc_to_json(&cfg, true);
    mqc_config_t back;
    CHECK(mqc_parse(j, &back, err, sizeof(err)) == 0, "default rules pass the checks (%s)", err);
    json_object_put(j);
}

int main(int argc, char **argv)
{
    test_defaults();
    test_connection();
    test_topics();
    test_rules();
    test_data();
    test_sparkplug();
    test_roundtrip_and_secret();
    test_file_and_defaults(argc > 1 ? argv[1] : "/tmp");
    return DONE("mqtt_config");
}
