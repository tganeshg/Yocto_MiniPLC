/**
 * @file  mdcu_tag.h
 * @brief Tags: named, typed values in the register pool with quality and age.
 *
 * Design: meta-miniplc/Docs/design/01-tag-model.md
 *
 * The tag table lives in the pool's shared memory. plc-firmware is the only
 * publisher of descriptors (mdcu_tags_publish). Each tag has exactly one
 * writer, its driver, which reports every read with mdcu_tag_write() or
 * mdcu_tag_fail(). Anyone may read.
 *
 * A value, its quality and its age always come from one consistent snapshot.
 * "Stale" is worked out by the reader from the age, so it does not depend on a
 * dead or hung driver marking its own tags.
 *
 * The pool holds the raw value, low word first; scaling is applied on read.
 * Call mdcu_pool_open() first. All functions fail with ENODEV otherwise.
 */
#ifndef MDCU_TAG_H
#define MDCU_TAG_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MDCU_TAG_MAX         512U   /* slots in the table */
#define MDCU_TAG_ID_LEN      64     /* sizes include the NUL */
#define MDCU_TAG_LABEL_LEN   40
#define MDCU_TAG_UNIT_LEN    16
#define MDCU_TAG_SOURCE_LEN  16
#define MDCU_TAG_STR_WORDS   125U   /* longest string: 250 characters */
#define MDCU_TAG_NEVER       UINT32_MAX     /* age_ms: no good value yet */

typedef enum {
    MDCU_TT_BOOL = 0,              /* one register, 0 or 1 */
    MDCU_TT_U16, MDCU_TT_I16,
    MDCU_TT_U32, MDCU_TT_I32,
    MDCU_TT_U64, MDCU_TT_I64,
    MDCU_TT_F32, MDCU_TT_F64,
    MDCU_TT_STR                    /* two characters per register, low byte first */
} mdcu_tag_type_t;

typedef enum {
    MDCU_Q_WAITING = 0,            /* never read */
    MDCU_Q_GOOD,
    MDCU_Q_STALE,                  /* was good, now older than stale_ms */
    MDCU_Q_BAD                     /* last read failed; value is the last good one */
} mdcu_quality_t;

typedef enum {
    MDCU_R_NONE = 0,
    MDCU_R_NO_CONNECTION,
    MDCU_R_REJECTED,               /* the device refused the request */
    MDCU_R_BAD_TYPE,               /* value cannot be stored as this type */
    MDCU_R_OUT_OF_RANGE,           /* does not fit the type, or is not a number */
    MDCU_R_INTERRUPTED             /* the writer died while storing the value */
} mdcu_reason_t;

typedef enum { MDCU_ACC_R = 0, MDCU_ACC_RW } mdcu_access_t;   /* RW: reserved */

typedef struct {
    char     id[MDCU_TAG_ID_LEN];          /* "meter1.e_imp": a-z 0-9 _ and '.' */
    char     label[MDCU_TAG_LABEL_LEN];
    char     unit[MDCU_TAG_UNIT_LEN];
    char     source[MDCU_TAG_SOURCE_LEN];  /* "dlms", "modbus", "sys" */
    double   scale, offset;                /* value = raw * scale + offset */
    uint32_t address;                      /* first pool register */
    uint32_t stale_ms;                     /* must be > 0 */
    uint32_t origin;                       /* what it is read from, see mdcu_tag_origin() */
    uint16_t count;                        /* elements; more than 1 = array */
    uint16_t str_words;                    /* MDCU_TT_STR only: registers */
    uint8_t  type;                         /* mdcu_tag_type_t */
    uint8_t  access;                       /* mdcu_access_t */
    uint8_t  _rsv[6];
} mdcu_tag_desc_t;

/* Handle from mdcu_tag_find()/mdcu_tag_at(). Once the table is republished with
 * this tag removed, or with another type, size, address or origin, every call fails with
 * ESTALE: look the tag up again. Changing only label, unit, scale, offset or
 * stale_ms keeps the handle valid. */
typedef struct {
    uint32_t slot;
    uint64_t fp;
} mdcu_tag_ref_t;

typedef struct {
    mdcu_tag_type_t type;
    union {
        uint64_t u;                /* BOOL, U16, U32, U64 */
        int64_t  i;                /* I16, I32, I64 */
        double   f;                /* F32, F64 */
    } raw;
    double         value;          /* scaled; 0 for strings */
    char           str[MDCU_TAG_STR_WORDS * 2 + 1];   /* MDCU_TT_STR */
    mdcu_quality_t quality;
    mdcu_reason_t  reason;         /* only for MDCU_Q_BAD */
    uint32_t       age_ms;         /* since the last good value. MDCU_TAG_NEVER: there
                                      is none, do not show `value` at all */
    uint32_t       errors;         /* failed reads since the tag was published */
} mdcu_tag_val_t;

/* ===== lookup ========================================================== */

/** Changes whenever the table is published; 0 = never published. Poll it and
 *  look handles up again when it changes. */
uint32_t mdcu_tag_generation(void);
/** Number of tags. Valid indexes for mdcu_tag_at() are 0 .. count-1. */
uint32_t mdcu_tag_count(void);
/** 0, or -1 with ENOENT. */
int mdcu_tag_find(const char *id, mdcu_tag_ref_t *ref);
int mdcu_tag_at(uint32_t index, mdcu_tag_ref_t *ref);
int mdcu_tag_desc(const mdcu_tag_ref_t *ref, mdcu_tag_desc_t *out);
/** For drivers: the first tag at index >= from with this source, origin, address
 *  and type. 0, or -1 with ENOENT. Tags keep the order of the driver's settings. */
int mdcu_tag_match(const char *source, uint32_t origin, uint32_t address,
                   mdcu_tag_type_t type, uint32_t from, mdcu_tag_ref_t *ref);
/** Hash of a text describing where a value comes from (device, object, ...).
 *  The publisher and the driver must format it the same way. */
uint32_t mdcu_tag_origin(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* ===== values ========================================================== */

/** Read one element. 0, or -1 with ESTALE, ERANGE (index) or ETIMEDOUT. */
int mdcu_tag_read(const mdcu_tag_ref_t *ref, uint16_t index, mdcu_tag_val_t *out);
/** Store a new good value for the whole tag: n = registers of all elements,
 *  low word first. -1 with ESTALE, EINVAL (wrong n) or ETIMEDOUT. */
int mdcu_tag_write(const mdcu_tag_ref_t *ref, const uint16_t *words, uint32_t n);
/** Report a failed read. The last good value is kept. */
int mdcu_tag_fail(const mdcu_tag_ref_t *ref, mdcu_reason_t reason);

/* ===== helpers ========================================================= */

/** Registers of one element / of the whole tag. 0 if the type is unknown. */
uint32_t mdcu_tag_elem_words(const mdcu_tag_desc_t *d);
uint32_t mdcu_tag_words(const mdcu_tag_desc_t *d);
/** Names for REST and logs, e.g. "u32", "stale", "no-connection". */
const char *mdcu_tag_type_name(mdcu_tag_type_t t);
const char *mdcu_quality_name(mdcu_quality_t q);
const char *mdcu_reason_name(mdcu_reason_t r);
/** Numeric quality: 192 good, 500 stale, 0 bad or waiting. */
int mdcu_quality_code(mdcu_quality_t q);

/* ===== publisher (plc-firmware only) =================================== */

/** Replace the whole table. Tags whose id, type, size, address and origin are unchanged
 *  keep their status. Nothing is changed on error: -1 with E2BIG, EINVAL or
 *  EEXIST (repeated id), and *bad (may be NULL) set to the entry at fault. */
int mdcu_tags_publish(const mdcu_tag_desc_t *tags, uint32_t n, uint32_t *bad);

#ifdef __cplusplus
}
#endif
#endif /* MDCU_TAG_H */
