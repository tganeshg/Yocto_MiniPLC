/* When a publish rule fires (design 03 §6.6). */
#include "mqtt_rules.h"

#include <math.h>
#include <string.h>

static int64_t next_boundary(int64_t now_ms, int64_t p)
{
    int64_t q = now_ms / p;                   /* times before 1970 do not occur */
    return (q + 1) * p;                       /* strictly after now */
}

bool mqr_period_due(mqr_period_t *s, int64_t now_ms, uint32_t period_s, bool align)
{
    int64_t p = (int64_t)period_s * 1000;
    if (p <= 0) return false;
    if (!s->started) {
        s->started = true;
        s->next_ms = align ? (now_ms % p == 0 ? now_ms : next_boundary(now_ms, p)) : now_ms + p;
    }
    if (s->next_ms - now_ms > p)              /* clock went back: start over */
        s->next_ms = align ? next_boundary(now_ms, p) : now_ms + p;
    if (now_ms < s->next_ms) return false;
    s->next_ms += p;
    if (s->next_ms <= now_ms)                 /* periods missed: do not catch up */
        s->next_ms = align ? next_boundary(now_ms, p) : now_ms + p;
    return true;
}

int mqr_bit_sample(mqr_bit_t *s, bool good, bool value, mqc_edge_t want)
{
    if (!good) { s->have = false; return 0; }
    int edge = 0;
    if (s->have && value != s->last) edge = value ? MQC_EDGE_RISING : MQC_EDGE_FALLING;
    s->have = true;
    s->last = value;
    return (edge & (int)want) ? edge : 0;
}

mqr_range_ev_t mqr_range_sample(mqr_range_t *s, mqc_method_t method, double low, double high,
                                double h, bool good, double v)
{
    mqr_range_ev_t ev = { false, false, MQR_UNKNOWN };
    if (!good || isnan(v)) {
        s->zone = MQR_UNKNOWN;
        return ev;
    }
    mqr_zone_t was = s->zone, now;
    if (was == MQR_UNKNOWN) {
        now = v < low ? MQR_BELOW : v > high ? MQR_ABOVE : MQR_INSIDE;
    } else if (was == MQR_INSIDE) {
        now = v < low - h ? MQR_BELOW : v > high + h ? MQR_ABOVE : MQR_INSIDE;
    } else if (v >= low + h && v <= high - h) {
        now = MQR_INSIDE;
    } else {
        now = v > high + h ? MQR_ABOVE : v < low - h ? MQR_BELOW : was;
    }
    s->zone = now;
    ev.zone = now;
    bool wanted = method == MQC_LEAVE_RANGE ? now != MQR_INSIDE : now == MQR_INSIDE;
    if (was == MQR_UNKNOWN) {
        if (!s->started) {                   /* first good value since start */
            s->started = true;
            ev.fire = ev.at_start = wanted;
        }
        return ev;                           /* after a gap: new starting point only */
    }
    bool was_inside = was == MQR_INSIDE, is_inside = now == MQR_INSIDE;
    if (method == MQC_LEAVE_RANGE) ev.fire = was_inside && !is_inside;
    else if (method == MQC_ENTER_RANGE) ev.fire = !was_inside && is_inside;
    return ev;
}

bool mqr_limit_offer(mqr_limit_t *s, int64_t now_ms)
{
    if (!s->ever || (!s->pending && now_ms - s->last_ms >= MQR_MIN_GAP_MS)) {
        s->ever = true;
        s->last_ms = now_ms;
        return true;
    }
    s->pending = true;
    s->merged++;
    return false;
}

bool mqr_limit_tick(mqr_limit_t *s, int64_t now_ms, uint32_t *suppressed)
{
    if (!s->pending || now_ms - s->last_ms < MQR_MIN_GAP_MS) return false;
    if (suppressed) *suppressed = s->merged ? s->merged - 1 : 0;
    s->pending = false;
    s->merged = 0;
    s->last_ms = now_ms;
    return true;
}

bool mqr_bit_of(uint32_t raw, int bit)
{
    return bit < 0 ? raw != 0 : ((raw >> bit) & 1u) != 0;
}

double mqr_reg_value(const uint16_t *w, mqc_regtype_t type)
{
    uint32_t u = (uint32_t)w[0] | ((uint32_t)(type == MQC_T_U16 || type == MQC_T_I16 ? 0 : w[1]) << 16);
    switch (type) {
    case MQC_T_U16: return w[0];
    case MQC_T_I16: return (int16_t)w[0];
    case MQC_T_U32: return u;
    case MQC_T_I32: return (int32_t)u;
    case MQC_T_F32: { float f; memcpy(&f, &u, sizeof(f)); return f; }
    }
    return 0;
}

const char *mqr_zone_name(mqr_zone_t z)
{
    return z == MQR_INSIDE ? "inside" : z == MQR_BELOW ? "low" : z == MQR_ABOVE ? "high" : "unknown";
}
