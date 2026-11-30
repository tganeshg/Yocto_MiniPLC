#ifndef PATHS_H
#define PATHS_H

#define MINIPLC_CONFIG_FILE      "/etc/plc/config.json"
/* PLC: draft (project.json), applied program (applied.json, applied.img), the last
 * versions (v<n>.json, v<n>.img), run state and retained values (plc-runtime). */
#define MINIPLC_PLC_DIR          "/etc/plc/plc"
#define MINIPLC_PLC_APPLIED      MINIPLC_PLC_DIR "/applied.json"
/* Modbus master config. REST writes it on POST; modbus-poller reads it on start. JSON poll-list document:
 *   { "connection": { enabled, ip, port, pollMs },
 *     "reads": [ { id, name, enabled, unitId, fn, address, dataType,
 *                  quantity, wordOrder, multiplier, poolAddress }, ... ] }
 * Parsed by modbus-common/modbus_config.c. */
#define MINIPLC_MODBUS_MASTER_CFG "/etc/plc/modbus_master.json"
/* DLMS/COSEM master (client) config, read by dlms-poller and the HMI's dlms_view:
 *   { "connection": { enabled, ip, port, clientAddress, serverAddress,
 *                     authentication:"none|low", password, pollMs },
 *     "reads": [ { name, enabled, obis, objectType:"register|data",
 *                  attribute, dataType, multiplier, unit, poolAddress } ] }
 * See the DLMS master handlers in api/rest_api.c. File mode 0600 (it holds
 * the LOW-auth password; GET never returns it). */
#define MINIPLC_DLMS_MASTER_CFG   "/etc/plc/dlms_master.json"
/* User edits of tags (label, unit, scale, ...), see core/tag_registry.h. */
#define MINIPLC_TAGS_CFG          "/etc/plc/tags.json"
/* NTP (chrony) configuration owned by the firmware. REST writes ntp.json on
 * POST, then regenerates /etc/chrony.conf from it and restarts chronyd.
 *   { "enabled": bool, "servers": ["host", ...], "syncIntervalSec": int }
 * See the NTP handlers in api/rest_api.c. */
#define MINIPLC_NTP_CFG          "/etc/plc/ntp.json"
/* Time zone: REST sets it by pointing /etc/localtime at a zoneinfo file and
 * recording the name in /etc/timezone. Needs the tzdata packages installed. */
#define MINIPLC_ZONEINFO_DIR     "/usr/share/zoneinfo"
#define MINIPLC_LOCALTIME        "/etc/localtime"
#define MINIPLC_TIMEZONE_FILE    "/etc/timezone"
#define MINIPLC_CHRONY_CONF      "/etc/chrony.conf"
#define MINIPLC_HMI_DIR          "/var/lib/plc/hmi"
#define MINIPLC_PROJECT_MANIFEST "/var/lib/plc/hmi/hmi_manifest.json"
#define MINIPLC_FW_VERSION       "1.1.0"
#define MINIPLC_HTTP_PORT        "127.0.0.1:5080"

#endif
