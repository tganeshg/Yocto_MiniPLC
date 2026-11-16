/**
 * @file dlms_gurux_bridge.h
 * Thin shim so dlms.c can use gurux.dlms.c without pulling its (very large,
 * very generically named) headers into the rest of the HMI.  Same idea as
 * libmodbus_bridge.h.  Everything Gurux-specific -- the socket, DLMS/TCP
 * WRAPPER framing, AARQ/AARE, GET requests, variant decoding -- lives in
 * dlms_gurux_bridge.c.
 *
 * Transport: DLMS over TCP ("WRAPPER", IEC 62056-47), logical-name
 * referencing, authentication NONE or LOW.  Ciphering / HLS are not supported.
 */

#ifndef DLMS_GURUX_BRIDGE_H
#define DLMS_GURUX_BRIDGE_H

#include <stdint.h>

typedef struct gxb_session gxb_session;

typedef enum {
    GXB_V_NONE = 0,
    GXB_V_UINT,     /* .u valid (also .f)        */
    GXB_V_INT,      /* .i valid (also .f)        */
    GXB_V_FLOAT,    /* .f valid                  */
    GXB_V_STR       /* .s valid (string / octets) */
} gxb_vkind_t;

typedef struct {
    gxb_vkind_t kind;
    uint64_t    u;
    int64_t     i;
    double      f;
    char        s[96];
} gxb_value_t;

/* COSEM interface classes we can read (value = attribute 2). */
#define GXB_OBJ_DATA      1
#define GXB_OBJ_REGISTER  3

/* Connect TCP, then open a DLMS association.  Returns NULL on failure with
 * *err set to a code for gxb_strerror().  `password` is only used when
 * low_auth != 0.  timeout_ms bounds connect and every reply. */
gxb_session *gxb_open(const char *ip, uint16_t port,
                      uint16_t client_address, uint32_t server_address,
                      int low_auth, const char *password,
                      int timeout_ms, int *err);

/* Release the association (best effort) and free everything. NULL-safe. */
void gxb_close(gxb_session *s);

/* Read one attribute (normally 2 = value) of the object with logical name
 * `obis` ("1.0.1.8.0.255").  Returns 0 or an error code. */
int gxb_read(gxb_session *s, int obj_type, const char *obis, int attribute,
             gxb_value_t *out);

/* Human-readable text for a code returned by the functions above. */
const char *gxb_strerror(int rc);

#endif /* DLMS_GURUX_BRIDGE_H */
