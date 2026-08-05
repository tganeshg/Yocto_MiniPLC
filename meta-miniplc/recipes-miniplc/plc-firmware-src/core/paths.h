#ifndef PATHS_H
#define PATHS_H

#define MINIPLC_CONFIG_FILE      "/etc/plc/config.json"
#define MINIPLC_PROGRAM_BIN      "/etc/plc/program.bin"
/* Modbus master config, shared with the HMI (which owns the master). REST
 * writes it on POST; the HMI reads it on start. JSON poll-list document:
 *   { "connection": { enabled, ip, port, pollMs },
 *     "reads": [ { id, name, enabled, unitId, fn, address, dataType,
 *                  quantity, wordOrder, multiplier, poolAddress }, ... ] }
 * See mb_load_config()/mb_save_config() in the HMI and the modbus master
 * handlers in api/rest_api.c. */
#define MINIPLC_MODBUS_MASTER_CFG "/etc/plc/modbus_master.json"
/* NTP (chrony) configuration owned by the firmware. REST writes ntp.json on
 * POST, then regenerates /etc/chrony.conf from it and restarts chronyd.
 *   { "enabled": bool, "servers": ["host", ...], "syncIntervalSec": int }
 * See the NTP handlers in api/rest_api.c. */
#define MINIPLC_NTP_CFG          "/etc/plc/ntp.json"
#define MINIPLC_CHRONY_CONF      "/etc/chrony.conf"
#define MINIPLC_HMI_DIR          "/var/lib/plc/hmi"
#define MINIPLC_PROJECT_MANIFEST "/var/lib/plc/hmi/hmi_manifest.json"
#define MINIPLC_UPLOAD_ZIP       "/tmp/miniplc-project-upload.zip"
#define MINIPLC_STAGING_DIR      "/tmp/miniplc-project-staging"
#define MINIPLC_HTTP_PORT        "127.0.0.1:5080"

#endif
