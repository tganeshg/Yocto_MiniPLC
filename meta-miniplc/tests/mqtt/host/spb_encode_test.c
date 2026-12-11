/*
 * spb_encode_test --- Sparkplug B encoder (design 04 step 0).
 *
 *   spb_encode_test              byte strings worked out by hand from the protobuf
 *                                wire format; NCMD parsing; prints "spb_encode: n passed"
 *   spb_encode_test dump         one payload with every type, as hex (spb_check.py
 *                                decodes it with the separate Python decoder)
 *   spb_encode_test ncmd HEX     parse an NCMD payload: "rebirth=0|1 other=NAME" or "bad"
 */
#include "spb_encode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int passed, failed;

static void hex(const uint8_t *b, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
    out[2 * n] = 0;
}

static void expect(const char *what, const spb_buf_t *w, const char *want)
{
    char got[4096];
    if (w->oom || w->n * 2 >= sizeof(got)) { failed++; printf("  FAIL %s: oom/too long\n", what); return; }
    hex(w->b, w->n, got);
    if (!strcmp(got, want)) passed++;
    else { failed++; printf("  FAIL %s\n       got  %s\n       want %s\n", what, got, want); }
}

static void check(int cond, const char *what)
{
    if (cond) passed++;
    else { failed++; printf("  FAIL %s\n", what); }
}

static spb_buf_t one(const spb_metric_t *m)
{
    spb_buf_t w;
    spb_buf_init(&w);
    spb_payload_metric(&w, m);
    return w;
}

static void unhex(const char *s, uint8_t *b, size_t *n)
{
    *n = 0;
    for (; s[0] && s[1]; s += 2) {
        unsigned x;
        sscanf(s, "%2x", &x);
        b[(*n)++] = (uint8_t)x;
    }
}

static int self_test(void)
{
    spb_buf_t w;

    /* varints: 0, 1, 127, 128, 300, 2^32-5, 2^64-1 */
    spb_buf_init(&w);
    spb_put_varint(&w, 0);
    spb_put_varint(&w, 1);
    spb_put_varint(&w, 127);
    spb_put_varint(&w, 128);
    spb_put_varint(&w, 300);
    expect("varints", &w, "00017f8001ac02");
    spb_buf_reset(&w);
    spb_put_varint(&w, 0xFFFFFFFBu);
    expect("varint 2^32-5", &w, "fbffffff0f");
    spb_buf_reset(&w);
    spb_put_varint(&w, UINT64_MAX);
    expect("varint 2^64-1", &w, "ffffffffffffffffff01");

    /* Payload header: timestamp 1 (field 1), seq 255 (field 3) */
    spb_buf_reset(&w);
    spb_payload_timestamp(&w, 1);
    spb_payload_seq(&w, 255);
    expect("timestamp 1, seq 255", &w, "0801" "18ff01");
    spb_buf_free(&w);

    /* Boolean "a" = true: name(1) "a", datatype(4) = 11, boolean_value(14) = 1 */
    spb_metric_t m = { .name = "a", .datatype = SPB_BOOLEAN, .v.b = true };
    w = one(&m);
    expect("boolean a=true", &w, "1207" "0a0161" "200b" "7001");
    spb_buf_free(&w);

    /* Int16 -5, alias 3, no name: alias(2)=3, datatype 2, int_value(10) = fb ff ff ff 0f */
    m = (spb_metric_t){ .has_alias = true, .alias = 3, .datatype = SPB_INT16, .v.i = -5 };
    w = one(&m);
    expect("int16 -5 by alias", &w, "120a" "1003" "2002" "50fbffffff0f");
    spb_buf_free(&w);

    /* UInt16 65535: int_value ffff03 */
    m = (spb_metric_t){ .name = "u", .datatype = SPB_UINT16, .v.u = 65535 };
    w = one(&m);
    expect("uint16 65535", &w, "1209" "0a0175" "2006" "50ffff03");
    spb_buf_free(&w);

    /* Float 1.5: field 12 wire 5 (0x65), 0x3fc00000 little endian */
    m = (spb_metric_t){ .name = "f", .datatype = SPB_FLOAT, .v.f = 1.5f };
    w = one(&m);
    expect("float 1.5", &w, "120a" "0a0166" "2009" "650000c03f");
    spb_buf_free(&w);

    /* Double 1.5: field 13 wire 1 (0x69), 0x3ff8000000000000 */
    m = (spb_metric_t){ .name = "d", .datatype = SPB_DOUBLE, .v.d = 1.5 };
    w = one(&m);
    expect("double 1.5", &w, "120e" "0a0164" "200a" "69000000000000f83f");
    spb_buf_free(&w);

    /* String "hi": field 15 wire 2 (0x7a) */
    m = (spb_metric_t){ .name = "s", .datatype = SPB_STRING, .v.s = "hi" };
    w = one(&m);
    expect("string hi", &w, "1209" "0a0173" "200c" "7a026869");
    spb_buf_free(&w);

    /* Int64 -1: long_value(11)=2^64-1 */
    m = (spb_metric_t){ .name = "l", .datatype = SPB_INT64, .v.i = -1 };
    w = one(&m);
    expect("int64 -1", &w, "1210" "0a016c" "2004" "58ffffffffffffffffff01");
    spb_buf_free(&w);

    /* null, historical, timestamp 1000 (e807): no value field */
    m = (spb_metric_t){ .name = "n", .ts = 1000, .datatype = SPB_UINT32, .is_null = true, .is_historical = true };
    w = one(&m);
    expect("null + historical + timestamp", &w, "120c" "0a016e" "18e807" "2007" "2801" "3801");
    spb_buf_free(&w);

    /* Properties: engUnit "V", Quality 192:
     * PropertySet = 0a07 "engUnit" 12 05 (08 0c 42 01 56)  0a07 "Quality" 12 05 (08 03 18 c0 01) */
    m = (spb_metric_t){ .name = "v", .datatype = SPB_UINT16, .v.u = 1, .unit = "V", .has_quality = true, .quality = 192 };
    w = one(&m);
    expect("properties engUnit + Quality", &w,
           "1229" "0a0176" "2006"
           "4a20" "0a07656e67556e6974" "1205080c420156" "0a075175616c697479" "12050803" "18c001"
           "5001");
    spb_buf_free(&w);

    /* NCMD parsing */
    uint8_t b[512];
    size_t n;
    bool rb;
    char other[64];
    /* metric name "Node Control/Rebirth", datatype 11, boolean true */
    unhex("121a0a144e6f646520436f6e74726f6c2f52656269727468200b7001", b, &n);
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == 0 && rb && !other[0], "NCMD rebirth by name");
    unhex("121a0a144e6f646520436f6e74726f6c2f52656269727468200b7000", b, &n);
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == 0 && !rb, "NCMD rebirth false: no rebirth");
    unhex("12061001200b7001", b, &n);                             /* alias 1, boolean true */
    check(spb_parse_ncmd(b, n, true, 1, &rb, other, sizeof(other)) == 0 && rb, "NCMD rebirth by alias");
    check(spb_parse_ncmd(b, n, true, 2, &rb, other, sizeof(other)) == 0 && !rb && !strcmp(other, "(alias)"),
          "NCMD other alias: no rebirth, logged");
    unhex("12090a03666f6f200b7001", b, &n);                       /* "foo" = true */
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == 0 && !rb && !strcmp(other, "foo"),
          "NCMD write to another metric: ignored, named");
    unhex("1205", b, &n);
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == -1, "NCMD cut short: bad");
    unhex("1b00", b, &n);                                         /* wire type 3 */
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == -1, "NCMD group wire type: bad");
    check(spb_parse_ncmd(b, 0, false, 0, &rb, other, sizeof(other)) == 0 && !rb, "NCMD empty: no rebirth");
    unhex("0880c8afa025", b, &n);                                 /* timestamp only */
    check(spb_parse_ncmd(b, n, false, 0, &rb, other, sizeof(other)) == 0 && !rb, "NCMD timestamp only");
    /* a long name is cut, not overflowed */
    {
        spb_buf_t t;
        spb_buf_init(&t);
        char longname[300];
        memset(longname, 'x', sizeof(longname) - 1);
        longname[sizeof(longname) - 1] = 0;
        spb_metric_t lm = { .name = longname, .datatype = SPB_BOOLEAN, .v.b = true };
        spb_payload_metric(&t, &lm);
        check(spb_parse_ncmd(t.b, t.n, false, 0, &rb, other, sizeof(other)) == 0 && strlen(other) == sizeof(other) - 1,
              "NCMD 299-char name cut to the buffer");
        spb_buf_free(&t);
    }

    printf("spb_encode: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}

static int dump(void)
{
    spb_buf_t w;
    spb_buf_init(&w);
    spb_payload_timestamp(&w, 1796976687021ULL);
    const spb_metric_t ms[] = {
        { .name = "bdSeq", .datatype = SPB_UINT64, .v.u = 7 },
        { .name = SPB_REBIRTH, .datatype = SPB_BOOLEAN, .v.b = false },
        { .name = "sys/cpu_temp", .alias = 10, .has_alias = true, .ts = 1796976687000ULL, .datatype = SPB_FLOAT, .v.f = 47.25f,
          .unit = "°C", .has_quality = true, .quality = 192, .doc = "CPU temperature" },
        { .name = "i8", .datatype = SPB_INT8, .v.i = -128 },
        { .name = "i16", .datatype = SPB_INT16, .v.i = -32768 },
        { .name = "i32", .datatype = SPB_INT32, .v.i = INT32_MIN },
        { .name = "i64", .datatype = SPB_INT64, .v.i = INT64_MIN },
        { .name = "u8", .datatype = SPB_UINT8, .v.u = 255 },
        { .name = "u32", .datatype = SPB_UINT32, .v.u = 4294967295u },
        { .name = "u64", .datatype = SPB_UINT64, .v.u = UINT64_MAX },
        { .name = "dbl", .datatype = SPB_DOUBLE, .v.d = -1.0e-300 },
        { .name = "txt", .datatype = SPB_STRING, .v.s = "Zähler 1" },
        { .name = "dt", .datatype = SPB_DATETIME, .v.u = 1796976687021ULL },
        { .name = "never", .datatype = SPB_UINT16, .is_null = true, .has_quality = true, .quality = 0 },
        { .has_alias = true, .alias = 10, .datatype = SPB_FLOAT, .v.f = -0.5f, .is_historical = true, .ts = 1 },
    };
    for (size_t i = 0; i < sizeof(ms) / sizeof(ms[0]); i++) spb_payload_metric(&w, &ms[i]);
    spb_payload_seq(&w, 42);
    char *h = malloc(w.n * 2 + 1);
    hex(w.b, w.n, h);
    printf("%s\n", h);
    free(h);
    spb_buf_free(&w);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "dump")) return dump();
    if (argc >= 3 && !strcmp(argv[1], "ncmd")) {
        static uint8_t b[65536];
        size_t n;
        bool rb;
        char other[96];
        unhex(argv[2], b, &n);
        uint64_t alias = argc >= 4 ? strtoull(argv[3], NULL, 10) : 0;
        if (spb_parse_ncmd(b, n, argc >= 4, alias, &rb, other, sizeof(other)) != 0) { printf("bad\n"); return 0; }
        printf("rebirth=%d other=%s\n", rb, other);
        return 0;
    }
    return self_test();
}
