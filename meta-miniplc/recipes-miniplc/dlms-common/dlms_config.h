/**
 * @file dlms_config.h
 * DLMS/COSEM master config types + JSON loader, shared (no Gurux, no LVGL) by
 * the standalone dlms-poller process and the HMI's read-only dlms_view.
 *
 * The config document lives at /etc/plc/dlms_master.json (written by the
 * firmware REST server). Both the poller and the HMI parse it with
 * dlms_config_load(); only the poller acts on it.
 */

#ifndef _DLMS_CONFIG_H_
#define _DLMS_CONFIG_H_

#include <stdint.h>
#include <stdbool.h>

#define DLC_MAX_IP_LEN        16
#define DLC_MAX_PASSWORD_LEN  32
#define DLC_MAX_NAME          40
#define DLC_MAX_OBIS_LEN      24
#define DLC_MAX_UNIT_LEN      8
#define DLC_MAX_READS         32
#define DLC_DEFAULT_PORT      4059   /* IANA DLMS/TCP */
#define DLC_DEFAULT_POLL_MS   2000
#define DLC_DEFAULT_CLIENT    16     /* public client */
#define DLC_DEFAULT_SERVER    1

#define DLC_CONFIG_FILE       "/etc/plc/dlms_master.json"

typedef enum {
    DLC_DT_U16 = 0, DLC_DT_I16,
    DLC_DT_U32,     DLC_DT_I32,
    DLC_DT_U64,     DLC_DT_I64,
    DLC_DT_F32,     DLC_DT_F64
} dlc_dtype_t;

typedef enum {
    DLC_OBJ_DATA     = 1,   /* COSEM class 1 */
    DLC_OBJ_REGISTER = 3    /* COSEM class 3 */
} dlc_objtype_t;

typedef struct {
    char          name[DLC_MAX_NAME];
    bool          enabled;
    char          obis[DLC_MAX_OBIS_LEN];   /* "1.0.1.8.0.255" */
    dlc_objtype_t obj_type;
    uint8_t       attribute;                /* normally 2 = value */
    dlc_dtype_t   dtype;                    /* pool representation */
    double        multiplier;               /* display-only */
    char          unit[DLC_MAX_UNIT_LEN];   /* display-only, e.g. "V" */
    uint16_t      pool_address;
} dlc_read_t;

typedef struct {
    char     ip_address[DLC_MAX_IP_LEN];
    uint16_t port;
    uint16_t client_address;     /* 16 = public client */
    uint32_t server_address;     /* WRAPPER logical device address */
    bool     low_auth;           /* false = no authentication, true = LOW */
    char     password[DLC_MAX_PASSWORD_LEN];
    uint32_t poll_ms;
    bool     enabled;
    bool     connected;          /* runtime (poller only) */
} dlc_conn_t;

/* Runtime status summary (produced by the poller, mirrored to the pool, and
 * reconstructed by the HMI view). Not part of the config document. */
typedef struct {
    uint32_t last_update_time;   /* epoch seconds of last fully good poll */
    uint32_t error_count;
    uint32_t success_count;
    char     meter_id[96];       /* logical device name, "" until read */
} dlc_data_t;

/* Pool registers a dtype occupies (1/2/4). */
int dlc_dtype_words(dlc_dtype_t dt);

/* Parse `path` into *conn (defaults applied) and up to max_reads entries.
 * *n_out gets the number of valid reads. Missing/invalid file -> defaults +
 * zero reads (returns 0; a disabled config is not an error). Returns 0 on
 * success, -1 only on a bad argument. */
int dlc_config_load(const char *path, dlc_conn_t *conn,
                    dlc_read_t *reads, int max_reads, int *n_out);

#endif /* _DLMS_CONFIG_H_ */
