/*
 * mqtt_rules.h --- when a publish rule fires (design 03 §6.6).
 *
 * Pure functions on small state structs: no clock, no pool, no I/O. The
 * publisher feeds them samples every 100 ms; the host test feeds them made-up
 * samples. Times are milliseconds; the caller picks the clock (wall clock for
 * aligned periods, monotonic for everything else).
 */
#ifndef MQTT_RULES_H
#define MQTT_RULES_H

#include "mqtt_config.h"

#include <stdbool.h>
#include <stdint.h>

#define MQR_MIN_GAP_MS 1000     /* event rules: at most one publish per second */

/* ---- periodic ---------------------------------------------------------- */
typedef struct { bool started; int64_t next_ms; } mqr_period_t;

/* True once per period. The first publish is at the first period boundary
 * after start: aligned = the next whole multiple of the period on the clock,
 * not aligned = start + period. Missed periods are not caught up, and a clock
 * that jumps back more than one period starts over from the new time. */
bool mqr_period_due(mqr_period_t *s, int64_t now_ms, uint32_t period_s, bool align);

/* ---- bit trigger --------------------------------------------------------- */
typedef struct { bool have; bool last; } mqr_bit_t;

/* An edge counts only between two good samples. Returns MQC_EDGE_RISING or
 * MQC_EDGE_FALLING when that edge happened and `want` asks for it, else 0. */
int mqr_bit_sample(mqr_bit_t *s, bool good, bool value, mqc_edge_t want);

/* ---- value leaves / enters a range ------------------------------------------- */
typedef enum { MQR_UNKNOWN = 0, MQR_INSIDE, MQR_BELOW, MQR_ABOVE } mqr_zone_t;
typedef struct { mqr_zone_t zone; bool started; } mqr_range_t;
typedef struct {
    bool       fire;
    bool       at_start;     /* the first good value since start already met the condition */
    mqr_zone_t zone;         /* where the value is now */
} mqr_range_ev_t;

/* Inside = low <= v <= high. With hysteresis h, leaving needs v < low-h or
 * v > high+h, coming back needs low+h <= v <= high-h. A bad or stale sample
 * (or NaN) forgets the zone; the next good value is the new starting point and
 * does not fire, except the very first good value since start (§6.6). */
mqr_range_ev_t mqr_range_sample(mqr_range_t *s, mqc_method_t method, double low, double high,
                                double hysteresis, bool good, double v);

/* ---- at most one publish per second per event rule --------------------------- */
typedef struct { bool ever; int64_t last_ms; bool pending; uint32_t merged; } mqr_limit_t;

/* A trigger at now_ms. True: publish now. False: held, sent by mqr_limit_tick. */
bool mqr_limit_offer(mqr_limit_t *s, int64_t now_ms);
/* True when a held trigger is due; *suppressed = triggers merged into it - 1. */
bool mqr_limit_tick(mqr_limit_t *s, int64_t now_ms, uint32_t *suppressed);

/* ---- values -------------------------------------------------------------- */
/* bit < 0: value != 0, else that bit of raw. */
bool mqr_bit_of(uint32_t raw, int bit);
/* A register control value, low word first (pool order). */
double mqr_reg_value(const uint16_t *words, mqc_regtype_t type);

const char *mqr_zone_name(mqr_zone_t z);

#endif
