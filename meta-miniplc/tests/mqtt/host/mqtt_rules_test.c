/* Every row of design 03 §6.6, on made-up samples. */
#include "check.h"
#include "mqtt_rules.h"

#include <math.h>
#include <string.h>

#define S 1000LL
#define LEAVE MQC_LEAVE_RANGE
#define ENTER MQC_ENTER_RANGE

/* Feed one value, return whether it fired. */
static bool rs(mqr_range_t *s, mqc_method_t m, double lo, double hi, double h, double v)
{
    return mqr_range_sample(s, m, lo, hi, h, true, v).fire;
}

static void test_period(void)
{
    mqr_period_t p = {0};
    int64_t t0 = 1796976687021LL;                       /* 2026-12-11 ..:31:27.021 */
    /* aligned 10 s: first at the next whole 10 s */
    CHECK(!mqr_period_due(&p, t0, 10, true), "aligned: not at start");
    CHECK(!mqr_period_due(&p, 1796976689999LL, 10, true), "aligned: not before :30");
    CHECK(mqr_period_due(&p, 1796976690000LL, 10, true), "aligned: at :30.000");
    CHECK(!mqr_period_due(&p, 1796976690100LL, 10, true), "aligned: once per period");
    CHECK(mqr_period_due(&p, 1796976700050LL, 10, true), "aligned: next at :40 (checked 50 ms late)");
    /* clock jumps forward 1 h: one publish, no catch-up, back on the grid */
    CHECK(mqr_period_due(&p, 1796980300123LL, 10, true), "jump forward: publishes once");
    CHECK(!mqr_period_due(&p, 1796980300223LL, 10, true), "jump forward: no catch-up");
    CHECK(mqr_period_due(&p, 1796980310000LL, 10, true), "jump forward: back on whole 10 s");
    /* clock jumps back 1 h: starts over, does not wait an hour */
    CHECK(!mqr_period_due(&p, 1796976700500LL, 10, true), "jump back: not at once");
    CHECK(mqr_period_due(&p, 1796976710000LL, 10, true), "jump back: next whole 10 s");
    /* aligned 15 min: :00 :15 :30 :45 */
    mqr_period_t q = {0};
    int64_t h = 1796976000000LL;                        /* a whole hour? check the grid instead */
    int64_t grid = (h / (900 * S) + 1) * 900 * S;
    CHECK(!mqr_period_due(&q, grid - 1, 900, true), "15 min: not 1 ms before");
    CHECK(mqr_period_due(&q, grid, 900, true), "15 min: on the quarter");
    CHECK(grid % (900 * S) == 0, "15 min grid");
    /* not aligned: start + period, then every period */
    mqr_period_t u = {0};
    CHECK(!mqr_period_due(&u, 5000, 3, false), "not aligned: not at start");
    CHECK(!mqr_period_due(&u, 7999, 3, false), "not aligned: not before start + 3 s");
    CHECK(mqr_period_due(&u, 8000, 3, false), "not aligned: at start + 3 s");
    CHECK(mqr_period_due(&u, 11000, 3, false), "not aligned: every 3 s");
    CHECK(mqr_period_due(&u, 30000, 3, false), "not aligned: late check fires once");
    CHECK(!mqr_period_due(&u, 30500, 3, false), "not aligned: no catch-up");
    CHECK(mqr_period_due(&u, 33000, 3, false), "not aligned: period from the late check");
    /* limits of the range */
    mqr_period_t a = {0}, b = {0};
    int n = 0;
    for (int64_t t = 0; t <= 10 * S; t += 100) n += mqr_period_due(&a, t + 1 * S, 1, true);
    CHECK(n == 10 || n == 11, "1 s period: %d publishes in 10 s", n);
    n = 0;
    for (int64_t t = 0; t < 7200 * S; t += 1000) n += mqr_period_due(&b, t, 3600, false);
    CHECK(n == 1, "3600 s period: %d publishes in 2 h (start excluded)", n);
}

static void test_bit(void)
{
    mqr_bit_t s = {0};
    CHECK(mqr_bit_sample(&s, true, true, MQC_EDGE_BOTH) == 0, "first good sample is the reference, no edge");
    CHECK(mqr_bit_sample(&s, true, true, MQC_EDGE_BOTH) == 0, "no change, no edge");
    CHECK(mqr_bit_sample(&s, true, false, MQC_EDGE_BOTH) == MQC_EDGE_FALLING, "1 to 0");
    CHECK(mqr_bit_sample(&s, true, true, MQC_EDGE_BOTH) == MQC_EDGE_RISING, "0 to 1");
    mqr_bit_t r = {0};
    mqr_bit_sample(&r, true, false, MQC_EDGE_RISING);
    CHECK(mqr_bit_sample(&r, true, true, MQC_EDGE_RISING) == MQC_EDGE_RISING, "rising only: 0 to 1 fires");
    CHECK(mqr_bit_sample(&r, true, false, MQC_EDGE_RISING) == 0, "rising only: 1 to 0 does not");
    mqr_bit_t f = {0};
    mqr_bit_sample(&f, true, false, MQC_EDGE_FALLING);
    CHECK(mqr_bit_sample(&f, true, true, MQC_EDGE_FALLING) == 0, "falling only: 0 to 1 does not");
    CHECK(mqr_bit_sample(&f, true, false, MQC_EDGE_FALLING) == MQC_EDGE_FALLING, "falling only: 1 to 0 fires");
    /* bad in between: no edge across the gap */
    mqr_bit_t g = {0};
    mqr_bit_sample(&g, true, false, MQC_EDGE_BOTH);
    CHECK(mqr_bit_sample(&g, false, true, MQC_EDGE_BOTH) == 0, "bad sample: nothing");
    CHECK(mqr_bit_sample(&g, true, true, MQC_EDGE_BOTH) == 0, "0, bad, 1: no edge across the gap");
    CHECK(mqr_bit_sample(&g, true, false, MQC_EDGE_BOTH) == MQC_EDGE_FALLING, "after the gap edges count again");
    /* start: never an edge before two good samples */
    mqr_bit_t z = {0};
    CHECK(mqr_bit_sample(&z, false, true, MQC_EDGE_BOTH) == 0, "start bad");
    CHECK(mqr_bit_sample(&z, true, true, MQC_EDGE_BOTH) == 0, "start: first good 1 is no rising edge");
    /* bit numbers */
    CHECK(mqr_bit_of(0x0008, 3) && !mqr_bit_of(0x0008, 2), "bit 3 of 0x0008");
    CHECK(mqr_bit_of(0x80000000u, 31), "bit 31");
    CHECK(mqr_bit_of(7, -1) && !mqr_bit_of(0, -1), "whole value: non-zero");
}

static void test_range(void)
{
    /* edges of the range: 19.9 outside, 20 inside, 100 inside, 100.1 outside */
    mqr_range_t s = {0};
    CHECK(!rs(&s, LEAVE, 20, 100, 0, 50), "start inside: leave does not fire");
    CHECK(!rs(&s, LEAVE, 20, 100, 0, 20), "20 is inside");
    CHECK(rs(&s, LEAVE, 20, 100, 0, 19.9), "19.9 is outside: fires");
    CHECK(!rs(&s, LEAVE, 20, 100, 0, 5), "stays outside: once only");
    CHECK(!rs(&s, LEAVE, 20, 100, 0, 150), "below to above without inside: still once");
    CHECK(!rs(&s, LEAVE, 20, 100, 0, 100), "100 is inside (back)");
    CHECK(rs(&s, LEAVE, 20, 100, 0, 100.1), "100.1 is outside: fires again after being inside");
    mqr_range_ev_t ev = mqr_range_sample(&s, LEAVE, 20, 100, 0, true, 100.2);
    CHECK(!ev.fire && ev.zone == MQR_ABOVE, "zone above");

    /* enter: the opposite */
    mqr_range_t e = {0};
    CHECK(!rs(&e, ENTER, 20, 100, 0, 10), "start outside: enter does not fire");
    CHECK(rs(&e, ENTER, 20, 100, 0, 20), "comes back to 20: fires");
    CHECK(!rs(&e, ENTER, 20, 100, 0, 60), "stays inside: once only");
    CHECK(!rs(&e, ENTER, 20, 100, 0, 100.1), "leaves: enter does not fire");
    CHECK(rs(&e, ENTER, 20, 100, 0, 99), "back inside: fires again");

    /* start: first good value already meets the condition -> once */
    mqr_range_t a = {0};
    ev = mqr_range_sample(&a, LEAVE, 20, 100, 0, true, 150);
    CHECK(ev.fire && ev.at_start, "leave: starts outside -> once at start");
    CHECK(!rs(&a, LEAVE, 20, 100, 0, 140), "then no repeat");
    mqr_range_t b = {0};
    ev = mqr_range_sample(&b, ENTER, 20, 100, 0, true, 50);
    CHECK(ev.fire && ev.at_start, "enter: starts inside -> once at start");
    /* start with a bad value: the first good value is still "start" */
    mqr_range_t c = {0};
    CHECK(!mqr_range_sample(&c, LEAVE, 20, 100, 0, false, 0).fire, "bad at start: nothing");
    ev = mqr_range_sample(&c, LEAVE, 20, 100, 0, true, 10);
    CHECK(ev.fire && ev.at_start, "first good value since start counts as start");

    /* bad or stale in between: no trigger across the gap */
    mqr_range_t g = {0};
    rs(&g, LEAVE, 20, 100, 0, 50);
    CHECK(!mqr_range_sample(&g, LEAVE, 20, 100, 0, false, 150).fire, "bad: nothing");
    CHECK(!rs(&g, LEAVE, 20, 100, 0, 150), "inside, gap, outside: no publish (new starting point)");
    CHECK(!rs(&g, LEAVE, 20, 100, 0, 50), "back inside");
    CHECK(rs(&g, LEAVE, 20, 100, 0, 150), "and the next real crossing fires");
    mqr_range_t g2 = {0};
    rs(&g2, ENTER, 20, 100, 0, 10);
    mqr_range_sample(&g2, ENTER, 20, 100, 0, true, NAN);
    CHECK(!rs(&g2, ENTER, 20, 100, 0, 50), "NaN counts as bad: no enter across it");

    /* hysteresis 2: leave needs < 18 or > 102, back needs 22..98 */
    mqr_range_t h = {0};
    rs(&h, LEAVE, 20, 100, 2, 50);
    CHECK(!rs(&h, LEAVE, 20, 100, 2, 101), "h=2: 101 is not out yet");
    CHECK(!rs(&h, LEAVE, 20, 100, 2, 102), "h=2: 102 is not out yet");
    CHECK(rs(&h, LEAVE, 20, 100, 2, 102.1), "h=2: 102.1 is out");
    int n = 0;
    for (int i = 0; i < 20; i++) n += rs(&h, LEAVE, 20, 100, 2, i % 2 ? 100.0 : 100.1);
    CHECK(n == 0, "h=2: hovering at 100.0 / 100.1 does not repeat (%d)", n);
    CHECK(!rs(&h, LEAVE, 20, 100, 2, 99), "h=2: 99 is not back inside");
    CHECK(!rs(&h, LEAVE, 20, 100, 2, 102.5), "h=2: still outside");
    CHECK(!rs(&h, LEAVE, 20, 100, 2, 98), "h=2: 98 is back inside");
    CHECK(rs(&h, LEAVE, 20, 100, 2, 17.9), "h=2: then 17.9 leaves again");
    /* without hysteresis the same hovering repeats every other sample */
    mqr_range_t h0 = {0};
    rs(&h0, LEAVE, 20, 100, 0, 50);
    n = 0;
    for (int i = 0; i < 20; i++) n += rs(&h0, LEAVE, 20, 100, 0, i % 2 ? 100.0 : 100.1);
    CHECK(n == 10, "h=0: hovering fires each time it leaves (%d)", n);
    /* enter with hysteresis */
    mqr_range_t he = {0};
    rs(&he, ENTER, 20, 100, 5, 0);
    CHECK(!rs(&he, ENTER, 20, 100, 5, 22), "enter h=5: 22 is not back inside (needs 25)");
    CHECK(rs(&he, ENTER, 20, 100, 5, 25), "enter h=5: 25 is");
    /* negative limits */
    mqr_range_t neg = {0};
    rs(&neg, LEAVE, -10, -2, 0, -5);
    CHECK(rs(&neg, LEAVE, -10, -2, 0, -1.5), "negative range: -1.5 is above -2");
}

static void test_limit(void)
{
    mqr_limit_t l = {0};
    uint32_t sup = 99;
    CHECK(mqr_limit_offer(&l, 10000), "first trigger: now");
    CHECK(!mqr_limit_offer(&l, 10300), "second within 1 s: held");
    CHECK(!mqr_limit_offer(&l, 10600), "third within 1 s: held");
    CHECK(!mqr_limit_tick(&l, 10900, &sup), "not before 1 s");
    CHECK(mqr_limit_tick(&l, 11000, &sup) && sup == 1, "held one sent at 1 s, suppressed=1 (%u)", sup);
    CHECK(!mqr_limit_tick(&l, 11100, &sup), "nothing more held");
    CHECK(!mqr_limit_offer(&l, 11500), "within 1 s of the held publish: held");
    CHECK(mqr_limit_tick(&l, 12000, &sup) && sup == 0, "single held trigger: delayed, suppressed=0");
    CHECK(mqr_limit_offer(&l, 13500), "after a quiet second: now");
    /* a trigger every 100 ms for 10 s: about one publish per second, none lost at the end */
    mqr_limit_t f = {0};
    int pubs = 0;
    uint32_t total_sup = 0;
    for (int64_t t = 0; t < 10000; t += 100) {
        pubs += mqr_limit_offer(&f, t);
        if (mqr_limit_tick(&f, t, &sup)) { pubs++; total_sup += sup; }
    }
    for (int64_t t = 10000; t < 12000; t += 100)
        if (mqr_limit_tick(&f, t, &sup)) { pubs++; total_sup += sup; }
    CHECK(pubs >= 10 && pubs <= 11, "flood: %d publishes in 10 s", pubs);
    CHECK((uint32_t)pubs + total_sup == 100, "flood: every trigger is published or counted (%d + %u)", pubs, total_sup);
}

static void test_values(void)
{
    uint16_t w[2];
    w[0] = 0xFFFF; CHECK(mqr_reg_value(w, MQC_T_U16) == 65535, "u16");
    CHECK(mqr_reg_value(w, MQC_T_I16) == -1, "i16");
    w[0] = 0x5678; w[1] = 0x1234;
    CHECK(mqr_reg_value(w, MQC_T_U32) == 0x12345678, "u32 low word first");
    w[0] = 0xFFFE; w[1] = 0xFFFF;
    CHECK(mqr_reg_value(w, MQC_T_I32) == -2, "i32");
    float f = 104.25f;
    uint32_t u;
    memcpy(&u, &f, 4);
    w[0] = (uint16_t)u; w[1] = (uint16_t)(u >> 16);
    CHECK(mqr_reg_value(w, MQC_T_F32) == 104.25, "f32 low word first");
}

int main(void)
{
    test_period();
    test_bit();
    test_range();
    test_limit();
    test_values();
    return DONE("mqtt_rules");
}
