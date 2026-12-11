/*
 * mqtt_source.h --- what the publisher reads from the pool (design 03 §6, §7.2).
 *
 * Resolves a rule's tag names to handles (again whenever the tag table is
 * republished), samples trigger and control values, and turns data into JSON
 * the same way GET /api/tags/values does. Needs mdcu_pool_open() first.
 */
#ifndef MQTT_SOURCE_H
#define MQTT_SOURCE_H

#include "mqtt_config.h"

#include <mdcu_tag.h>

#include <stdbool.h>
#include <stdint.h>

#define MQS_MAX_DATA MQC_MAX_TAG_ITEMS   /* tags per rule after "group.*" is expanded */

typedef struct {
    mdcu_tag_ref_t ref;
    bool           found;
} mqs_tag_t;

typedef struct {
    mqs_tag_t ref_tag;                 /* trigger or control, if it is a tag */
    mqs_tag_t data[MQS_MAX_DATA];
    char      ids[MQS_MAX_DATA][MDCU_TAG_ID_LEN];
    uint32_t  n_data;
    uint32_t  n_wanted;                /* matches before the cap; > n_data = cut off */
} mqs_rule_t;

struct json_object;

uint32_t mqs_generation(void);
/* Resolve the rule against the current tag table. */
void mqs_resolve(const mqc_rule_t *r, mqs_rule_t *out);

/* Trigger bit: true if the sample is good (tag quality good, or a register). */
bool mqs_read_bit(const mqc_ref_t *ref, const mqs_tag_t *t, bool *value);
/* Control value: true if good and a number. */
bool mqs_read_number(const mqc_ref_t *ref, const mqs_tag_t *t, double *value);

/* {"meter1.voltage": {"v":231.4,"q":"good"}, ...} for the rule's tags. */
struct json_object *mqs_values_json(const mqs_rule_t *rr);
/* [{"start":6000,"words":[...]}, ...], or NULL when the rule has no ranges. */
struct json_object *mqs_registers_json(const mqc_rule_t *r);
/* {"id","label","type","unit","count","access","source"} of one tag, or NULL. */
struct json_object *mqs_tag_meta(const mqs_tag_t *t);

#endif
