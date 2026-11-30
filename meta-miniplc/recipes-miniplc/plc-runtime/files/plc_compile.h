/*
 * Compiles a PLC project (JSON, see Docs/design/02-plc.md 5.1) to a program image.
 */
#ifndef PLC_COMPILE_H
#define PLC_COMPILE_H

#include "plc_image.h"

#include <json-c/json.h>

#define PLC_TAG_BASE  48000U       /* pool registers of the plc.* tags, 4 each */
#define PLC_TAG_LAST  49999U
#define PLC_US_PER_INSTR 0.13      /* Pi B+, for the estimate */
#define PLC_US_BASE      60.0

typedef struct {
    struct json_object *report;    /* ok, diags, stats, symbols, probes, plcTags */
    void   *image;                 /* file content, NULL if there are errors */
    size_t  image_len;
} plc_result_t;

/* tags: array of { id, type, scale, offset, source, address, words } as known to
 * the device. Never fails: problems are in the report. */
plc_result_t plc_compile(struct json_object *project, struct json_object *tags);
void plc_result_free(plc_result_t *r);

#endif
