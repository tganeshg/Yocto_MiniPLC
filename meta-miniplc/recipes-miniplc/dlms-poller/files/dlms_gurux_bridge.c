/**
 * @file dlms_gurux_bridge.c
 * gurux.dlms.c <-> HMI shim.  See dlms_gurux_bridge.h.
 *
 * Flow per association (WRAPPER interface, so no SNRM/UA stage):
 *   TCP connect -> AARQ/AARE -> {GET value ...} -> RLRQ -> close
 */

#define _GNU_SOURCE
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "dlms_gurux_bridge.h"

/* gurux.dlms.c (pkg-config: gurux-dlms) */
#include "gxobjects.h"
#include "client.h"
#include "cosem.h"
#include "helpers.h"
#include "message.h"
#include "replydata.h"
#include "bytebuffer.h"
#include "dlmssettings.h"
#include "variant.h"
#include "errorcodes.h"
#include "enums.h"

#define RX_MIN_CAPACITY   2048

struct gxb_session {
    dlmsSettings settings;
    gxByteBuffer rx;
    int          sock;
    int          timeout_ms;
    int          associated;
};

/**********************
 *  ERROR TEXT
 **********************/
const char *gxb_strerror(int rc)
{
    if (rc & DLMS_ERROR_TYPE_COMMUNICATION_ERROR)
        return strerror(rc & 0xFFFF);
    return hlp_getErrorMessage(rc);
}

/**********************
 *  SOCKET I/O
 **********************/
static int sock_connect(const char *ip, uint16_t port, int timeout_ms, int *sock_out)
{
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port   = htons(port);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1)
        return DLMS_ERROR_TYPE_COMMUNICATION_ERROR | EINVAL;

    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
        return DLMS_ERROR_TYPE_COMMUNICATION_ERROR | (errno & 0xFFFF);

    struct timeval tv = { .tv_sec = timeout_ms / 1000,
                          .tv_usec = (timeout_ms % 1000) * 1000 };
    /* SO_SNDTIMEO bounds a blocking connect() on Linux; SO_RCVTIMEO bounds
     * every later recv(), so a dead meter can never hang the UI forever. */
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        int e = errno;
        close(s);
        return DLMS_ERROR_TYPE_COMMUNICATION_ERROR | (e & 0xFFFF);
    }
    *sock_out = s;
    return 0;
}

/* Send one request frame and read until the reply is complete. */
static int xchg(gxb_session *s, gxByteBuffer *tx, gxReplyData *reply)
{
    if (tx->size == 0)
        return 0;

    size_t off = 0;
    while (off < tx->size) {
        ssize_t n = send(s->sock, tx->data + off, tx->size - off, MSG_NOSIGNAL);
        if (n <= 0)
            return DLMS_ERROR_TYPE_COMMUNICATION_ERROR | (errno & 0xFFFF);
        off += (size_t)n;
    }

    reply->complete = 0;
    s->rx.size = 0;
    s->rx.position = 0;

    gxReplyData notify;
    reply_init(&notify);
    int ret = 0;
    do {
        uint32_t room = s->rx.capacity - s->rx.size;
        if (room < 1) { ret = DLMS_ERROR_CODE_OUTOFMEMORY; break; }
        ssize_t n = recv(s->sock, s->rx.data + s->rx.size, room, 0);
        if (n <= 0) {
            ret = DLMS_ERROR_TYPE_COMMUNICATION_ERROR |
                  ((n == 0 ? ECONNRESET : errno) & 0xFFFF);
            break;
        }
        s->rx.size += (uint32_t)n;

        unsigned char is_notify = 0;
        ret = cl_getData2(&s->settings, &s->rx, reply, &notify, &is_notify);
        if (ret != 0 && ret != DLMS_ERROR_CODE_FALSE)
            break;          /* real error; FALSE just means "need more data" */
        ret = 0;
    } while (reply->complete == 0);
    reply_clear(&notify);
    return ret;
}

/* Send every message of a request and collect block-transfer replies. */
static int xchg_all(gxb_session *s, message *msgs, gxReplyData *reply)
{
    int ret = 0;
    for (int i = 0; i < msgs->size; i++) {
        if ((ret = xchg(s, msgs->data[i], reply)) != 0)
            return ret;
        while (reply_isMoreData(reply)) {
            gxByteBuffer rr;
            bb_init(&rr);
            if ((ret = cl_receiverReady(&s->settings, reply->moreData, &rr)) != 0) {
                bb_clear(&rr);
                return ret;
            }
            ret = xchg(s, &rr, reply);
            bb_clear(&rr);
            if (ret != 0)
                return ret;
        }
    }
    return 0;
}

/**********************
 *  SESSION
 **********************/
void gxb_close(gxb_session *s)
{
    if (!s)
        return;
    if (s->sock >= 0) {
        if (s->associated) {
            message msg;
            gxReplyData reply;
            mes_init(&msg);
            reply_init(&reply);
            if (cl_releaseRequest(&s->settings, &msg) == 0)
                (void)xchg_all(s, &msg, &reply);   /* best effort */
            mes_clear(&msg);
            reply_clear(&reply);
        }
        close(s->sock);
    }
    cl_clear(&s->settings);
    bb_clear(&s->rx);
    free(s);
}

gxb_session *gxb_open(const char *ip, uint16_t port,
                      uint16_t client_address, uint32_t server_address,
                      int low_auth, const char *password,
                      int timeout_ms, int *err)
{
    int dummy;
    if (!err) err = &dummy;
    *err = 0;

    gxb_session *s = calloc(1, sizeof(*s));
    if (!s) { *err = DLMS_ERROR_CODE_OUTOFMEMORY; return NULL; }
    s->sock = -1;
    s->timeout_ms = timeout_ms > 0 ? timeout_ms : 3000;

    cl_init(&s->settings, 1 /* logical names */, client_address, server_address,
            low_auth ? DLMS_AUTHENTICATION_LOW : DLMS_AUTHENTICATION_NONE,
            low_auth ? password : NULL, DLMS_INTERFACE_TYPE_WRAPPER);
    bb_init(&s->rx);
    bb_capacity(&s->rx, RX_MIN_CAPACITY);

    int ret = sock_connect(ip, port, s->timeout_ms, &s->sock);
    if (ret != 0) {
        s->sock = -1;
        goto fail;
    }

    message msgs;
    gxReplyData reply;
    mes_init(&msgs);
    reply_init(&reply);
    if ((ret = cl_aarqRequest(&s->settings, &msgs)) != 0 ||
        (ret = xchg_all(s, &msgs, &reply)) != 0 ||
        (ret = cl_parseAAREResponse(&s->settings, &reply.data)) != 0) {
        mes_clear(&msgs);
        reply_clear(&reply);
        goto fail;
    }
    mes_clear(&msgs);
    reply_clear(&reply);
    s->associated = 1;

    /* Meters may negotiate a PDU bigger than our initial buffer. */
    uint32_t need = (uint32_t)s->settings.maxPduSize + 60;
    if (need > s->rx.capacity)
        bb_capacity(&s->rx, need);
    return s;

fail:
    *err = ret;
    gxb_close(s);
    return NULL;
}

/**********************
 *  READ
 **********************/
static void variant_to_value(dlmsVARIANT *v, gxb_value_t *out)
{
    memset(out, 0, sizeof(*out));
    switch (v->vt) {
    case DLMS_DATA_TYPE_BOOLEAN:
        out->kind = GXB_V_UINT; out->u = v->boolVal ? 1 : 0; out->f = (double)out->u; break;
    case DLMS_DATA_TYPE_UINT8:
    case DLMS_DATA_TYPE_ENUM:
        out->kind = GXB_V_UINT; out->u = v->bVal;   out->f = (double)out->u; break;
    case DLMS_DATA_TYPE_UINT16:
        out->kind = GXB_V_UINT; out->u = v->uiVal;  out->f = (double)out->u; break;
    case DLMS_DATA_TYPE_UINT32:
        out->kind = GXB_V_UINT; out->u = v->ulVal;  out->f = (double)out->u; break;
    case DLMS_DATA_TYPE_UINT64:
        out->kind = GXB_V_UINT; out->u = v->ullVal; out->f = (double)out->u; break;
    case DLMS_DATA_TYPE_INT8:
        out->kind = GXB_V_INT;  out->i = v->cVal;   out->f = (double)out->i; break;
    case DLMS_DATA_TYPE_INT16:
        out->kind = GXB_V_INT;  out->i = v->iVal;   out->f = (double)out->i; break;
    case DLMS_DATA_TYPE_INT32:
        out->kind = GXB_V_INT;  out->i = v->lVal;   out->f = (double)out->i; break;
    case DLMS_DATA_TYPE_INT64:
        out->kind = GXB_V_INT;  out->i = v->llVal;  out->f = (double)out->i; break;
    case DLMS_DATA_TYPE_FLOAT32:
        out->kind = GXB_V_FLOAT; out->f = v->fltVal; break;
    case DLMS_DATA_TYPE_FLOAT64:
        out->kind = GXB_V_FLOAT; out->f = v->dblVal; break;
    case DLMS_DATA_TYPE_STRING:
    case DLMS_DATA_TYPE_STRING_UTF8:
    case DLMS_DATA_TYPE_OCTET_STRING: {
        gxByteBuffer *bb = (v->vt == DLMS_DATA_TYPE_STRING_UTF8) ? v->strUtfVal
                         : (v->vt == DLMS_DATA_TYPE_STRING)      ? v->strVal
                                                                 : v->byteArr;
        out->kind = GXB_V_STR;
        if (bb && bb->size) {
            uint32_t n = bb->size < sizeof(out->s) - 1 ? bb->size : sizeof(out->s) - 1;
            memcpy(out->s, bb->data, n);
            out->s[n] = '\0';
            /* Replace non-printables (octet strings) so logs stay readable. */
            for (uint32_t k = 0; k < n; k++)
                if ((unsigned char)out->s[k] < 0x20 || (unsigned char)out->s[k] > 0x7E)
                    out->s[k] = '.';
        }
        break;
    }
    default:
        out->kind = GXB_V_NONE;
        break;
    }
}

int gxb_read(gxb_session *s, int obj_type, const char *obis, int attribute,
             gxb_value_t *out)
{
    if (!s || !s->associated || !obis || !out)
        return DLMS_ERROR_CODE_INVALID_PARAMETER;

    unsigned char ln[6];
    int ret = hlp_setLogicalName(ln, obis);
    if (ret != 0)
        return ret;

    gxData     d;
    gxRegister r;
    gxObject  *obj;
    dlmsVARIANT *value;
    if (obj_type == GXB_OBJ_REGISTER) {
        if ((ret = INIT_OBJECT(r, DLMS_OBJECT_TYPE_REGISTER, ln)) != 0)
            return ret;
        obj = BASE(r); value = &r.value;
    } else if (obj_type == GXB_OBJ_DATA) {
        if ((ret = INIT_OBJECT(d, DLMS_OBJECT_TYPE_DATA, ln)) != 0)
            return ret;
        obj = BASE(d); value = &d.value;
    } else {
        return DLMS_ERROR_CODE_INVALID_PARAMETER;
    }

    message msgs;
    gxReplyData reply;
    mes_init(&msgs);
    reply_init(&reply);
    if ((ret = cl_read(&s->settings, obj, (unsigned char)attribute, &msgs)) == 0 &&
        (ret = xchg_all(s, &msgs, &reply)) == 0 &&
        (ret = cl_updateValue(&s->settings, obj, (unsigned char)attribute,
                              &reply.dataValue)) == 0) {
        variant_to_value(value, out);
    }
    mes_clear(&msgs);
    reply_clear(&reply);
    obj_clear(obj);
    return ret;
}
