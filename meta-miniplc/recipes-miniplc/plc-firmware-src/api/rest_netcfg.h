#ifndef REST_NETCFG_H
#define REST_NETCFG_H

struct mg_context;
/* /api/config/network: Ethernet, Wi-Fi (network or hotspot), device name; safe apply.
 * See rest_netcfg.c. */
void rest_netcfg_register(struct mg_context *ctx);

#endif
