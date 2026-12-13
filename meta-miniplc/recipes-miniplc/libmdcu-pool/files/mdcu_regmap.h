/**
 * @file  mdcu_regmap.h
 * @brief Canonical address-map for the 50,000-register MDCU pool.
 *
 * Three register classes.  Enforced by configuration, not by the library.
 *
 *   S  [    0 ..  4999]  system status : firmware/HMI telemetry (CPU temp,
 *                                        uptime, RTC, heartbeat, protocol
 *                                        status, ...) --- system-owned.
 *   I  [ 5000 ..  5999]  local I/O     : GPIO digital + analog.
 *   R  [ 6000 .. 49999]  general/shared: ANY protocol (Modbus, DLMS, Ladder,
 *                                        MQTT, ...) may map registers here.
 *                                        Volatile; addresses are user-managed
 *                                        (no central allocator yet).
 */
#ifndef MDCU_REGMAP_H
#define MDCU_REGMAP_H

/* ---- register classes ---- */
#define MDCU_RNG_S_BASE           0U        /* S: system status */
#define MDCU_RNG_S_LEN            5000U

#define MDCU_RNG_I_BASE           5000U      /* I: local I/O */
#define MDCU_RNG_I_LEN            1000U

#define MDCU_RNG_R_BASE           6000U      /* R: general / shared */
#define MDCU_RNG_R_LEN            44000U

/* Back-compat alias: the system-status class was formerly named SYS. */
#define MDCU_RNG_SYS_BASE         MDCU_RNG_S_BASE
#define MDCU_RNG_SYS_LEN          MDCU_RNG_S_LEN

/* ---- friendly slot offsets within the S (system status) range ----
 * NB: i32 chosen for CPU temp because i16 millicelsius overflows at 32.7 °C.
 *     The pool reserves four consecutive 16-bit regs for each i32/u32 slot. */
/* CPU temperature in millicelsius, signed 32-bit, at SYS+0..1 */
#define MDCU_SYS_CPU_TEMP_MILLIC  (MDCU_RNG_SYS_BASE + 0U)
/* System uptime seconds, u32 at SYS+2..3 */
#define MDCU_SYS_UPTIME_SEC       (MDCU_RNG_SYS_BASE + 2U)
/* Wall-clock epoch seconds, u32 at SYS+4..5 */
#define MDCU_SYS_EPOCH            (MDCU_RNG_SYS_BASE + 4U)
/* Heartbeat counter, u16 at SYS+6 (bumped every HMI tick) */
#define MDCU_SYS_HEARTBEAT        (MDCU_RNG_SYS_BASE + 6U)

/* ---- Modbus master runtime status (writer: modbus-poller) ----
 * The poller publishes its live counters into these SYS slots every poll so the
 * firmware can serve GET /api/config/modbus/master/status straight from the
 * shared pool. Only valid while MDCU_SYS_MBM_ALIVE_SEC (below) is recent. u32 slots are little-endian word order
 * (low word first), matching the other SYS u32 slots above. */
/* Status flags, u16 at SYS+7: bit0 = link connected, bit1 = master enabled */
#define MDCU_SYS_MBM_FLAGS        (MDCU_RNG_SYS_BASE + 7U)
#define MDCU_SYS_MBM_FLAG_CONNECTED  0x0001U
#define MDCU_SYS_MBM_FLAG_ENABLED    0x0002U
/* Cumulative failed reads, u32 at SYS+8..9 */
#define MDCU_SYS_MBM_ERRORS       (MDCU_RNG_SYS_BASE + 8U)
/* Cumulative successful reads, u32 at SYS+10..11 */
#define MDCU_SYS_MBM_SUCCESS      (MDCU_RNG_SYS_BASE + 10U)
/* Epoch seconds of the last successful poll, u32 at SYS+12..13 */
#define MDCU_SYS_MBM_LASTUPD_SEC  (MDCU_RNG_SYS_BASE + 12U)

/* ---- DLMS/COSEM master runtime status (writer: dlms-poller) ----
 * Same scheme as the Modbus master block above: the dlms-poller process
 * publishes its live counters here every poll so the firmware can
 * serve a status endpoint from the shared pool. u32 slots are little-endian
 * word order (low word first). */
/* Status flags, u16 at SYS+14: bit0 = link connected, bit1 = master enabled */
#define MDCU_SYS_DLM_FLAGS        (MDCU_RNG_SYS_BASE + 14U)
#define MDCU_SYS_DLM_FLAG_CONNECTED  0x0001U
#define MDCU_SYS_DLM_FLAG_ENABLED    0x0002U
/* Cumulative failed reads, u32 at SYS+16..17 */
#define MDCU_SYS_DLM_ERRORS       (MDCU_RNG_SYS_BASE + 16U)
/* Cumulative successful reads, u32 at SYS+18..19 */
#define MDCU_SYS_DLM_SUCCESS      (MDCU_RNG_SYS_BASE + 18U)
/* Epoch seconds of the last successful poll, u32 at SYS+20..21 */
#define MDCU_SYS_DLM_LASTUPD_SEC  (MDCU_RNG_SYS_BASE + 20U)
/* DLMS meter logical device name (ASCII), packed 2 chars/reg low byte first,
 * NUL-padded. SYS+22..37 (16 regs = 32 bytes). Writer: dlms-poller; the HMI
 * reads it so it can show the meter id without linking the (GPL) poller. */
#define MDCU_SYS_DLM_METERID      (MDCU_RNG_SYS_BASE + 22U)
#define MDCU_SYS_DLM_METERID_REGS 16U
/* Poller liveness, u32 at SYS+38..39: CLOCK_MONOTONIC seconds (same for every
 * process, not affected by clock steps), refreshed while the poller runs and 0
 * once it stops. The FLAGS above are only valid while this is recent: a crashed
 * poller cannot clear them itself. Readers: treat the link as down when the
 * value is 0 or older than MDCU_SYS_DLM_ALIVE_MAX_SEC. */
#define MDCU_SYS_DLM_ALIVE_SEC      (MDCU_RNG_SYS_BASE + 38U)
#define MDCU_SYS_DLM_ALIVE_MAX_SEC  10U

/* Modbus poller liveness, u32 at SYS+40..41: same rules as MDCU_SYS_DLM_ALIVE_SEC. */
#define MDCU_SYS_MBM_ALIVE_SEC      (MDCU_RNG_SYS_BASE + 40U)
#define MDCU_SYS_MBM_ALIVE_MAX_SEC  10U

/* ---- PLC status (writer: plc-runtime), published as tags plc.* ---- */
#define MDCU_SYS_PLC_STATE        (MDCU_RNG_SYS_BASE + 50U)   /* u16: 0 stop, 1 run, 2 fault */
#define MDCU_SYS_PLC_RUNNING      (MDCU_RNG_SYS_BASE + 51U)   /* bool */
#define MDCU_SYS_PLC_SCAN_US      (MDCU_RNG_SYS_BASE + 52U)   /* u32 */
#define MDCU_SYS_PLC_SCAN_MAX_US  (MDCU_RNG_SYS_BASE + 54U)   /* u32 */
#define MDCU_SYS_PLC_LATE_MAX_US  (MDCU_RNG_SYS_BASE + 56U)   /* u32 */
#define MDCU_SYS_PLC_MISSED       (MDCU_RNG_SYS_BASE + 58U)   /* u32 */
#define MDCU_SYS_PLC_MATH_ERRORS  (MDCU_RNG_SYS_BASE + 60U)   /* u32 */

/* ---- MQTT publisher status (writer: mqtt-publisher; design 03 §7.4) ----
 * Only valid while MDCU_SYS_MQT_ALIVE_SEC is recent (same rules as the DLMS one).
 * CONNECTED, SENT, BUFFERED and DROPPED are also the tags mqtt.connected,
 * mqtt.sent, mqtt.buffered and mqtt.dropped. */
#define MDCU_SYS_MQT_FLAGS        (MDCU_RNG_SYS_BASE + 62U)   /* u16, MDCU_SYS_MQT_FLAG_* */
#define MDCU_SYS_MQT_FLAG_ENABLED    0x0001U
#define MDCU_SYS_MQT_FLAG_CONNECTED  0x0002U
#define MDCU_SYS_MQT_FLAG_NO_CLOCK   0x0004U   /* clock not set: messages carry ts null */
#define MDCU_SYS_MQT_CONNECTED    (MDCU_RNG_SYS_BASE + 63U)   /* bool */
#define MDCU_SYS_MQT_LAST_ERR     (MDCU_RNG_SYS_BASE + 64U)   /* u16, MDCU_MQT_ERR_* */
#define MDCU_SYS_MQT_RULES        (MDCU_RNG_SYS_BASE + 65U)   /* u16, rules switched on */
#define MDCU_SYS_MQT_ALIVE_SEC    (MDCU_RNG_SYS_BASE + 66U)   /* u32, CLOCK_MONOTONIC s, 0 = stopped */
#define MDCU_SYS_MQT_ALIVE_MAX_SEC  10U
#define MDCU_SYS_MQT_SENT         (MDCU_RNG_SYS_BASE + 68U)   /* u32, acknowledged data messages */
#define MDCU_SYS_MQT_BUFFERED     (MDCU_RNG_SYS_BASE + 70U)   /* u16, waiting, of 1024 */
#define MDCU_SYS_MQT_DROPPED      (MDCU_RNG_SYS_BASE + 72U)   /* u32, lost because the buffer was full */
#define MDCU_SYS_MQT_LAST_OK_SEC  (MDCU_RNG_SYS_BASE + 74U)   /* u32, epoch of the last acknowledged message */
#define MDCU_SYS_MQT_LAST_FIRE_SEC (MDCU_RNG_SYS_BASE + 76U)  /* u32, epoch a rule last fired */
/* ---- Sparkplug B link of the MQTT publisher (design 04 §4) ----
 * Writer: the Sparkplug service (mqtt-publisher --sparkplug), a process of its own:
 * valid only while its stamp MDCU_SYS_SPB_ALIVE_SEC is recent (MDCU_SYS_MQT_ALIVE_MAX_SEC). CONNECTED, SENT, BUFFERED and DROPPED are also the tags
 * mqtt.spb_connected, mqtt.spb_sent, mqtt.spb_buffered and mqtt.spb_dropped. */
#define MDCU_SYS_SPB_FLAGS        (MDCU_RNG_SYS_BASE + 80U)   /* u16, MDCU_SYS_MQT_FLAG_* (ENABLED, CONNECTED) */
#define MDCU_SYS_SPB_CONNECTED    (MDCU_RNG_SYS_BASE + 81U)   /* bool */
#define MDCU_SYS_SPB_LAST_ERR     (MDCU_RNG_SYS_BASE + 82U)   /* u16, MDCU_MQT_ERR_* */
#define MDCU_SYS_SPB_METRICS      (MDCU_RNG_SYS_BASE + 83U)   /* u16, metrics in the births (node + devices) */
#define MDCU_SYS_SPB_DEVICES      (MDCU_RNG_SYS_BASE + 84U)   /* u16, Sparkplug devices */
#define MDCU_SYS_SPB_BDSEQ        (MDCU_RNG_SYS_BASE + 85U)   /* u16, bdSeq of the current session */
#define MDCU_SYS_SPB_SENT         (MDCU_RNG_SYS_BASE + 86U)   /* u32, DATA messages sent */
#define MDCU_SYS_SPB_BUFFERED     (MDCU_RNG_SYS_BASE + 88U)   /* u16, waiting, of 1024 */
#define MDCU_SYS_SPB_DROPPED      (MDCU_RNG_SYS_BASE + 90U)   /* u32 */
#define MDCU_SYS_SPB_LAST_OK_SEC  (MDCU_RNG_SYS_BASE + 92U)   /* u32, epoch of the last DATA sent */
#define MDCU_SYS_SPB_REBIRTHS     (MDCU_RNG_SYS_BASE + 94U)   /* u16, rebirth requests obeyed */
#define MDCU_SYS_SPB_ALIVE_SEC    (MDCU_RNG_SYS_BASE + 96U)   /* u32, CLOCK_MONOTONIC s, 0 = stopped */
/* MDCU_SYS_MQT_LAST_ERR: why the last connect failed or the link dropped */
#define MDCU_MQT_ERR_NONE      0U
#define MDCU_MQT_ERR_DNS       1U
#define MDCU_MQT_ERR_REFUSED   2U
#define MDCU_MQT_ERR_AUTH      3U
#define MDCU_MQT_ERR_TLS       4U
#define MDCU_MQT_ERR_TIMEOUT   5U
#define MDCU_MQT_ERR_LOST      6U
#define MDCU_MQT_ERR_PROTOCOL  7U
#define MDCU_MQT_ERR_OTHER     8U

/* ---- local digital I/O (writer: plc-runtime), published as tags io.* ---- */
#define MDCU_IO_DI                (MDCU_RNG_I_BASE + 0U)      /* 4 x bool, one register each */
#define MDCU_IO_DO                (MDCU_RNG_I_BASE + 10U)     /* 4 x bool, as driven */
/* Sensors on the board, written by sensor-reader (tags io.temp1, io.rh1) */
#define MDCU_IO_TEMP1             (MDCU_RNG_I_BASE + 100U)    /* i16, 0.1 °C (DHT11) */
#define MDCU_IO_RH1               (MDCU_RNG_I_BASE + 101U)    /* u16, 0.1 %RH (DHT11) */

/* ---- values of the PLC project's own tags (plc.*), 4 registers each ----
 * Reserved at the end of R; protocol settings may not use it. */
#define MDCU_PLC_TAG_BASE         48000U

#endif /* MDCU_REGMAP_H */
