/*
 * spb_encode.h --- Sparkplug B payloads (design 04 §6, §7), no protobuf library.
 *
 * Writes the parts of the Sparkplug B "Payload" message the publisher uses
 * (protobuf wire format, fields as in Eclipse Sparkplug 3.0 sparkplug_b.proto):
 *
 *   Payload  { 1 timestamp uint64, 2 metrics repeated Metric, 3 seq uint64 }
 *   Metric   { 1 name, 2 alias, 3 timestamp, 4 datatype, 5 is_historical,
 *              7 is_null, 9 properties PropertySet,
 *              10 int_value uint32 | 11 long_value uint64 | 12 float_value |
 *              13 double_value | 14 boolean_value | 15 string_value }
 *   PropertySet   { 1 keys repeated string, 2 values repeated PropertyValue }
 *   PropertyValue { 1 type uint32, 2 is_null, 3 int_value | 4 long_value |
 *                   5 float_value | 6 double_value | 7 boolean_value | 8 string_value }
 *
 * Signed 8/16/32-bit values go in int_value as their 32-bit two's complement,
 * 64-bit ones in long_value, as the specification says.
 *
 * Reads NCMD payloads just far enough to find "Node Control/Rebirth".
 * No I/O, no allocation except the growing buffer.
 */
#ifndef SPB_ENCODE_H
#define SPB_ENCODE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Sparkplug B data types (the subset the tags use). */
enum {
    SPB_INT8 = 1, SPB_INT16 = 2, SPB_INT32 = 3, SPB_INT64 = 4,
    SPB_UINT8 = 5, SPB_UINT16 = 6, SPB_UINT32 = 7, SPB_UINT64 = 8,
    SPB_FLOAT = 9, SPB_DOUBLE = 10, SPB_BOOLEAN = 11, SPB_STRING = 12, SPB_DATETIME = 13
};

#define SPB_REBIRTH "Node Control/Rebirth"
#define SPB_BDSEQ   "bdSeq"

typedef struct {
    uint8_t *b;
    size_t   n, cap;
    bool     oom;          /* an allocation failed: the content is not usable */
} spb_buf_t;

void spb_buf_init(spb_buf_t *w);
void spb_buf_free(spb_buf_t *w);
void spb_buf_reset(spb_buf_t *w);

/* Raw protobuf pieces (also used by the tests). */
void spb_put_varint(spb_buf_t *w, uint64_t v);
void spb_put_key(spb_buf_t *w, uint32_t field, uint32_t wire);
void spb_put_uint(spb_buf_t *w, uint32_t field, uint64_t v);
void spb_put_bytes(spb_buf_t *w, uint32_t field, const void *p, size_t n);
void spb_put_string(spb_buf_t *w, uint32_t field, const char *s);

typedef struct {
    const char *name;          /* NULL: alias only (DATA after a birth) */
    uint64_t    alias;
    bool        has_alias;
    uint64_t    ts;            /* ms UTC; 0 = not sent */
    uint32_t    datatype;      /* SPB_* */
    bool        no_datatype;   /* leave the datatype out (DATA, spec 3.0: SHOULD NOT) */
    bool        is_null;
    bool        is_historical;
    union {
        uint64_t    u;         /* UINT*, DATETIME */
        int64_t     i;         /* INT* */
        float       f;
        double      d;
        bool        b;
        const char *s;
    } v;
    /* properties; NULL / has_quality false = left out */
    const char *unit;          /* "engUnit" */
    const char *doc;           /* "Documentation" */
    bool        has_quality;
    int32_t     quality;       /* "Quality": 192 good, 0 bad */
} spb_metric_t;

/* Payload fields, in any order: protobuf allows that (§7.4 puts seq last or first). */
void spb_payload_timestamp(spb_buf_t *w, uint64_t ms);
void spb_payload_seq(spb_buf_t *w, uint64_t seq);
void spb_payload_metric(spb_buf_t *w, const spb_metric_t *m);

/*
 * A DATA payload kept in the buffer without seq gets it when it is sent (design 04
 * §7.4): out = seq field + in, and with historical every metric also gets
 * is_historical = true. Returns 0, or -1 if in is not a valid payload.
 */
int spb_for_send(const uint8_t *in, size_t n, uint64_t seq, bool historical, spb_buf_t *out);

/*
 * NCMD: rebirth is set if a metric named SPB_REBIRTH (or with rebirth_alias, when
 * has_alias) carries boolean true. other gets the name of the first other
 * metric ("" if none), for the log. Returns 0, or -1 if the payload is not a
 * valid protobuf message.
 */
int spb_parse_ncmd(const uint8_t *p, size_t n, bool has_alias, uint64_t rebirth_alias,
                   bool *rebirth, char *other, size_t other_len);

#endif
