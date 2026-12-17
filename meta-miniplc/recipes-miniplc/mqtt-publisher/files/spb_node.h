/*
 * spb_node.h --- the FlexiDon as a Sparkplug B edge node (design 04 §6, §7).
 *
 * Own connection (client <id>-spb, will NDEATH with the bdSeq of that connect).
 * Tag groups sys, io and plc are node metrics, every other published group is a
 * device. After each connect: NBIRTH, a DBIRTH per device, then the buffer
 * (marked historical), then DATA by exception every tick. Rebirth on NCMD
 * Node Control/Rebirth (at most once per 5 s) and when the tag list changes
 * (removed devices get DDEATH, the buffer is dropped: its aliases are gone).
 * With a primary host: births only while its STATE says online.
 *
 * Main thread only, except the link's callbacks, which only set flags.
 */
#ifndef SPB_NODE_H
#define SPB_NODE_H

#include "mqtt_config.h"
#include "mqtt_link.h"

#include <stdbool.h>
#include <stdint.h>

#define SPN_REBIRTH_MIN_MS 5000
#define SPN_MAX_BIRTH      65536     /* bytes; bigger births are refused and logged */

typedef struct {
    mql_status_t link;
    const char  *state;            /* "connecting", "error", "waiting for host", "online" */
    uint32_t     bdseq;            /* of the current (or last) connect */
    uint32_t     metrics;          /* in the births, node and devices */
    uint32_t     devices;
    uint32_t     births;           /* NBIRTH sent */
    uint32_t     rebirths;         /* requests obeyed */
    uint64_t     data_sent;        /* DATA messages handed to the link */
    bool         host_online;      /* primary host STATE; true without one */
    int64_t      last_birth_ms;    /* wall clock, 0 = none */
    char         node[MQC_SPB_ID_LEN];
    char         group[MQC_SPB_ID_LEN];
    char         client_id[MQC_ID_LEN + 8];
    uint32_t     n_rules;          /* publish rules, in the order of the settings */
    struct {
        uint64_t fired;            /* DATA ticks with tags of this rule */
        int64_t  last_ms;          /* wall clock of the last, 0 = none */
        uint32_t metrics;          /* metrics in this rule */
    } rules[MQC_MAX_RULES];
} spn_status_t;

typedef struct spn spn_t;

/* Needs mdcu_pool_open() first. NULL if out of memory. */
spn_t *spn_start(const mqc_config_t *c, const char *bdseq_file);
/* Every 100 ms. */
void   spn_tick(spn_t *n, int64_t wall_ms, int64_t mono_ms);
/* NDEATH, disconnect, free. */
void   spn_stop(spn_t *n);
void   spn_status(spn_t *n, spn_status_t *out);

#endif
