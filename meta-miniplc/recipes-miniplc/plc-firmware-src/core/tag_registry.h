/*
 * Tag registry: builds the tag table (mdcu_tag.h) from the saved DLMS and Modbus
 * settings, the built-in system tags and the user's edits (/etc/plc/tags.json),
 * and publishes it in the register pool. This process is the only publisher.
 *
 * Design: meta-miniplc/Docs/design/01-tag-model.md
 */
#ifndef TAG_REGISTRY_H
#define TAG_REGISTRY_H

#include <stddef.h>
#include <stdint.h>

struct json_object;

#define TAG_DESCRIPTION_LEN 128
#define TAG_DEVICE_LEN      21          /* device name, with the NUL */
#define TAG_DLMS_DEVICE     "meter1"    /* defaults */
#define TAG_MODBUS_DEVICE   "modbus1"

/* Build and publish now. Returns the number of tags, or -1. */
int tag_registry_rebuild(void);

/* Rebuild if one of the files changed (also by hand). Cheap; call it regularly. */
void tag_registry_poll(void);

/* Check a settings document before it is saved: device name, repeated reading
 * names, zero multipliers, addresses used by the other protocol.
 * Returns 0, or -1 with a message for the user in err. */
int tag_registry_check_dlms(struct json_object *doc, char *err, size_t n);
int tag_registry_check_modbus(struct json_object *doc, char *err, size_t n);

/* If doc's connection has no "deviceName", copy it from the saved file. */
void tag_registry_keep_device(struct json_object *doc, const char *saved_path,
                              const char *dflt);

/* Description of a tag ("" if it has none). */
void tag_registry_description(const char *id, char *buf, size_t n);

/* User edits: { "<id>": { "label", "unit", "scale", "offset", "staleMs",
 * "description" } }. Caller releases the copy with json_object_put(). */
struct json_object *tag_registry_edits(void);
/* Merge edits of the same shape, save and republish. A null field or a null tag
 * removes the edit. Returns 0, -1 = bad request, -2 = could not save. */
int tag_registry_patch(struct json_object *tags, char *err, size_t n);

/* Built-in system tags, also listed by GET /api/regmap. */
typedef struct {
    uint32_t    reg;
    const char *id;
    const char *label;
    int         type;          /* mdcu_tag_type_t */
    double      scale;
    const char *unit;
    const char *description;
} tag_sys_t;
extern const tag_sys_t tag_registry_sys[];
extern const size_t    tag_registry_sys_count;

/* Write a file so that a power cut leaves the old or the new one, never half:
 * temporary file, fsync, rename. Returns 0 or -1 with errno. */
int tag_write_file(const char *path, const char *text, int mode);

#endif
