/*
 * What a DLMS tag is read from. plc-firmware puts it in the tag's descriptor and
 * dlms-poller looks its tags up by it, so a poller still running on old settings
 * cannot write a value into a tag that now means another meter or quantity.
 */
#ifndef DLMS_ORIGIN_H
#define DLMS_ORIGIN_H

#include <mdcu_tag.h>

static inline uint32_t dlc_origin(const char *ip, unsigned port, unsigned client,
                                  unsigned server, const char *obis,
                                  unsigned attribute, int is_data)
{
    return mdcu_tag_origin("dlms|%s|%u|%u|%u|%s|%u|%d", ip, port, client, server,
                           obis, attribute, is_data ? 1 : 0);
}

#endif
